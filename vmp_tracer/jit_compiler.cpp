#include "jit_compiler.h"
#include "decoder.h"
#include "virtual_cpu.h"
#include "trace_callback.h"
#include <asmjit/core.h>
#include <asmjit/x86.h>
#include <cstddef>
#include <cstdio>

constexpr size_t kRipOffset   = offsetof(VirtualCPU, rip);
constexpr size_t kFlagsOffset = offsetof(VirtualCPU, flags);
constexpr size_t kShadowNull  = offsetof(VirtualCPU, shadow_null);

using namespace asmjit;
using namespace asmjit::x86;

static Mem VReg(int idx) {
    return qword_ptr(rcx, static_cast<int>(idx * 8));
}

static x86::Gp PickReg(const x86::Gp& reg, int bytes) {
    if (bytes <= 1) return reg.r8();
    if (bytes <= 2) return reg.r16();
    if (bytes <= 4) return reg.r32();
    return reg.r64();
}

static void EmitTraceCall(Assembler& a, uint64_t rip, const char* instr_text) {
    // Save rcx (VirtualCPU pointer) across the call
    a.push(rcx);
    // Set up args: rcx=cpu (still in rcx), rdx=rip, r8=instr_text
    a.mov(rdx, rip);
    a.mov(r8, reinterpret_cast<uint64_t>(instr_text));
    a.call(reinterpret_cast<uint64_t>(&TraceAfterInstr));
    // Restore rcx (VirtualCPU pointer) from stack
    a.pop(rcx);
}

static void EmitMovRegReg(Assembler& a, int dst_idx, int src_idx) {
    a.mov(rax, VReg(src_idx));
    a.mov(VReg(dst_idx), rax);
}

static void EmitAddRegReg(Assembler& a, int dst_idx, int src_idx, int size) {
    a.mov(rax, VReg(dst_idx));
    auto rd = PickReg(rax, size);
    a.mov(rdx, VReg(src_idx));
    auto rs = PickReg(rdx, size);
    a.add(rd, rs);
    a.mov(VReg(dst_idx), rax);
    a.pushfq();
    a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitSubRegReg(Assembler& a, int dst_idx, int src_idx, int size) {
    a.mov(rax, VReg(dst_idx));
    auto rd = PickReg(rax, size);
    a.mov(rdx, VReg(src_idx));
    auto rs = PickReg(rdx, size);
    a.sub(rd, rs);
    a.mov(VReg(dst_idx), rax);
    a.pushfq();
    a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitXorRegReg(Assembler& a, int dst_idx, int src_idx, int size) {
    a.mov(rax, VReg(dst_idx));
    auto rd = PickReg(rax, size);
    a.mov(rdx, VReg(src_idx));
    auto rs = PickReg(rdx, size);
    a.xor_(rd, rs);
    a.mov(VReg(dst_idx), rax);
    a.pushfq();
    a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitAndRegReg(Assembler& a, int dst_idx, int src_idx, int size) {
    a.mov(rax, VReg(dst_idx));
    auto rd = PickReg(rax, size);
    a.mov(rdx, VReg(src_idx));
    auto rs = PickReg(rdx, size);
    a.and_(rd, rs);
    a.mov(VReg(dst_idx), rax);
    a.pushfq();
    a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitOrRegReg(Assembler& a, int dst_idx, int src_idx, int size) {
    a.mov(rax, VReg(dst_idx));
    auto rd = PickReg(rax, size);
    a.mov(rdx, VReg(src_idx));
    auto rs = PickReg(rdx, size);
    a.or_(rd, rs);
    a.mov(VReg(dst_idx), rax);
    a.pushfq();
    a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitMovImmToReg(Assembler& a, int reg_idx, uint64_t imm) {
    a.mov(rax, imm);
    a.mov(VReg(reg_idx), rax);
}

static void EmitComputeAddress(Assembler& a, const DecodedInstr& instr) {
    a.xor_(edx, edx);
    if (instr.mem_is_rip_relative) {
        uint64_t rip_after = instr.addr + instr.length;
        a.mov(rdx, rip_after);
        if (instr.mem_disp != 0) {
            a.add(rdx, static_cast<uint64_t>(instr.mem_disp));
        }
    } else {
        if (instr.mem_base >= 0) {
            a.add(rdx, VReg(instr.mem_base));
        }
        if (instr.mem_index >= 0) {
            a.mov(rax, VReg(instr.mem_index));
            switch (instr.mem_scale) {
                case 2: a.add(rax, rax); break;
                case 4: a.shl(rax, 2);   break;
                case 8: a.shl(rax, 3);   break;
            }
            a.add(rdx, rax);
        }
        if (instr.mem_disp != 0) {
            a.add(rdx, static_cast<uint64_t>(instr.mem_disp));
        }
    }
    // Remap NULL-page addresses (0-64KB) to shadow buffer
    Label done = a.new_label();
    a.cmp(rdx, 0x10000);
    a.jae(done);
    a.mov(rax, ptr(rcx, static_cast<int>(kShadowNull)));
    a.add(rax, rdx);
    a.mov(rdx, rax);
    a.bind(done);
}

static void EmitMovRegMem(Assembler& a, int dst_reg, const DecodedInstr& instr) {
    EmitComputeAddress(a, instr);
    a.mov(rax, qword_ptr(rdx));
    a.mov(VReg(dst_reg), rax);
}

static void EmitMovMemReg(Assembler& a, int src_reg, const DecodedInstr& instr) {
    EmitComputeAddress(a, instr);
    a.mov(rax, VReg(src_reg));
    a.mov(qword_ptr(rdx), rax);
}

// Binary op: reg = reg op [mem]  (read memory, op with register, no write-back)
static void EmitAddRegMem(Assembler& a, int dst_reg, const DecodedInstr& instr) {
    EmitComputeAddress(a, instr);
    a.mov(rax, VReg(dst_reg));
    a.add(rax, qword_ptr(rdx));
    a.mov(VReg(dst_reg), rax);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitSubRegMem(Assembler& a, int dst_reg, const DecodedInstr& instr) {
    EmitComputeAddress(a, instr);
    a.mov(rax, VReg(dst_reg));
    a.sub(rax, qword_ptr(rdx));
    a.mov(VReg(dst_reg), rax);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitXorRegMem(Assembler& a, int dst_reg, const DecodedInstr& instr) {
    EmitComputeAddress(a, instr);
    a.mov(rax, VReg(dst_reg));
    a.xor_(rax, qword_ptr(rdx));
    a.mov(VReg(dst_reg), rax);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitAndRegMem(Assembler& a, int dst_reg, const DecodedInstr& instr) {
    EmitComputeAddress(a, instr);
    a.mov(rax, VReg(dst_reg));
    a.and_(rax, qword_ptr(rdx));
    a.mov(VReg(dst_reg), rax);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitOrRegMem(Assembler& a, int dst_reg, const DecodedInstr& instr) {
    EmitComputeAddress(a, instr);
    a.mov(rax, VReg(dst_reg));
    a.or_(rax, qword_ptr(rdx));
    a.mov(VReg(dst_reg), rax);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

// Binary op: [mem] = [mem] op reg  (read-modify-write)
// Flags must be saved before address recomputation
static void EmitAddMemReg(Assembler& a, int src_reg, const DecodedInstr& instr) {
    EmitComputeAddress(a, instr);
    a.mov(rax, qword_ptr(rdx));
    a.add(rax, VReg(src_reg));
    a.mov(r8, rax);
    a.pushfq(); a.pop(r9);
    EmitComputeAddress(a, instr);
    a.mov(qword_ptr(rdx), r8);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), r9);
}

static void EmitSubMemReg(Assembler& a, int src_reg, const DecodedInstr& instr) {
    EmitComputeAddress(a, instr);
    a.mov(rax, qword_ptr(rdx));
    a.sub(rax, VReg(src_reg));
    a.mov(r8, rax);
    a.pushfq(); a.pop(r9);
    EmitComputeAddress(a, instr);
    a.mov(qword_ptr(rdx), r8);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), r9);
}

static void EmitXorMemReg(Assembler& a, int src_reg, const DecodedInstr& instr) {
    EmitComputeAddress(a, instr);
    a.mov(rax, qword_ptr(rdx));
    a.xor_(rax, VReg(src_reg));
    a.mov(r8, rax);
    a.pushfq(); a.pop(r9);
    EmitComputeAddress(a, instr);
    a.mov(qword_ptr(rdx), r8);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), r9);
}

static void EmitAndMemReg(Assembler& a, int src_reg, const DecodedInstr& instr) {
    EmitComputeAddress(a, instr);
    a.mov(rax, qword_ptr(rdx));
    a.and_(rax, VReg(src_reg));
    a.mov(r8, rax);
    a.pushfq(); a.pop(r9);
    EmitComputeAddress(a, instr);
    a.mov(qword_ptr(rdx), r8);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), r9);
}

static void EmitOrMemReg(Assembler& a, int src_reg, const DecodedInstr& instr) {
    EmitComputeAddress(a, instr);
    a.mov(rax, qword_ptr(rdx));
    a.or_(rax, VReg(src_reg));
    a.mov(r8, rax);
    a.pushfq(); a.pop(r9);
    EmitComputeAddress(a, instr);
    a.mov(qword_ptr(rdx), r8);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), r9);
}

// Cmp with memory
static void EmitCmpRegMem(Assembler& a, int reg_idx, const DecodedInstr& instr) {
    EmitComputeAddress(a, instr);
    a.mov(rax, VReg(reg_idx));
    a.sub(rax, qword_ptr(rdx));
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitCmpMemReg(Assembler& a, int reg_idx, const DecodedInstr& instr) {
    EmitComputeAddress(a, instr);
    a.mov(rax, qword_ptr(rdx));
    a.sub(rax, VReg(reg_idx));
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

// Test with memory
static void EmitTestRegMem(Assembler& a, int reg_idx, const DecodedInstr& instr) {
    EmitComputeAddress(a, instr);
    a.mov(rax, VReg(reg_idx));
    a.and_(rax, qword_ptr(rdx));
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitTestMemReg(Assembler& a, int reg_idx, const DecodedInstr& instr) {
    EmitComputeAddress(a, instr);
    a.mov(rax, qword_ptr(rdx));
    a.and_(rax, VReg(reg_idx));
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

// Binary ops with immediate
static void EmitAddRegImm(Assembler& a, int dst_reg, uint64_t imm, int size) {
    a.mov(rax, VReg(dst_reg));
    auto rd = PickReg(rax, size);
    a.add(rd, imm);
    a.mov(VReg(dst_reg), rax);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitSubRegImm(Assembler& a, int dst_reg, uint64_t imm, int size) {
    a.mov(rax, VReg(dst_reg));
    auto rd = PickReg(rax, size);
    a.sub(rd, imm);
    a.mov(VReg(dst_reg), rax);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitXorRegImm(Assembler& a, int dst_reg, uint64_t imm, int size) {
    a.mov(rax, VReg(dst_reg));
    auto rd = PickReg(rax, size);
    a.xor_(rd, imm);
    a.mov(VReg(dst_reg), rax);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitAndRegImm(Assembler& a, int dst_reg, uint64_t imm, int size) {
    a.mov(rax, VReg(dst_reg));
    auto rd = PickReg(rax, size);
    a.and_(rd, imm);
    a.mov(VReg(dst_reg), rax);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitOrRegImm(Assembler& a, int dst_reg, uint64_t imm, int size) {
    a.mov(rax, VReg(dst_reg));
    auto rd = PickReg(rax, size);
    a.or_(rd, imm);
    a.mov(VReg(dst_reg), rax);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitCmpRegImm(Assembler& a, int dst_reg, uint64_t imm, int size) {
    a.mov(rax, VReg(dst_reg));
    auto rd = PickReg(rax, size);
    a.sub(rd, imm);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitTestRegImm(Assembler& a, int dst_reg, uint64_t imm, int size) {
    a.mov(rax, VReg(dst_reg));
    auto rd = PickReg(rax, size);
    a.and_(rd, imm);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

// Stack operations
static void EmitPushReg(Assembler& a, int reg_idx) {
    a.mov(rdx, VReg(VCPU_RSP));
    a.sub(rdx, 8);
    a.mov(VReg(VCPU_RSP), rdx);
    a.mov(rax, VReg(reg_idx));
    a.mov(qword_ptr(rdx), rax);
}

static void EmitPushImm(Assembler& a, uint64_t imm) {
    a.mov(rdx, VReg(VCPU_RSP));
    a.sub(rdx, 8);
    a.mov(VReg(VCPU_RSP), rdx);
    a.mov(rax, imm);
    a.mov(qword_ptr(rdx), rax);
}

static void EmitPopReg(Assembler& a, int reg_idx) {
    a.mov(rdx, VReg(VCPU_RSP));
    a.mov(rax, qword_ptr(rdx));
    a.mov(VReg(reg_idx), rax);
    a.add(rdx, 8);
    a.mov(VReg(VCPU_RSP), rdx);
}

static void EmitCallDirect(Assembler& a, const DecodedInstr& instr, uint64_t next_rip) {
    a.mov(rdx, VReg(VCPU_RSP));
    a.sub(rdx, 8);
    a.mov(VReg(VCPU_RSP), rdx);
    a.mov(rax, next_rip);
    a.mov(qword_ptr(rdx), rax);
    a.mov(rax, instr.branch_target);
    a.mov(ptr(rcx, static_cast<int>(kRipOffset)), rax);
    a.ret();
}

static void EmitCallIndirect(Assembler& a, const DecodedInstr& instr, uint64_t next_rip) {
    // Push return address to simulated stack
    a.mov(rdx, VReg(VCPU_RSP));
    a.sub(rdx, 8);
    a.mov(VReg(VCPU_RSP), rdx);
    a.mov(rax, next_rip);
    a.mov(qword_ptr(rdx), rax);

    // Read function pointer target
    if (instr.op_types[0] == 1 && instr.reg_ids[0] >= 0) {
        // call reg — read target from virtual register
        a.mov(rax, VReg(instr.reg_ids[0]));
    } else if (instr.op_types[0] == 2) {
        // call [mem] — compute address from RIP-relative or register-based
        // For RIP-relative: addr = instr.addr + instr.length + disp
        uint64_t ptr_addr = instr.addr + instr.length +
                            static_cast<uint64_t>(instr.mem_disp);
        // read function pointer directly (PE mapped via VirtualAlloc)
        a.mov(rax, qword_ptr(ptr_addr));
    } else {
        a.xor_(eax, eax);
    }

    a.mov(ptr(rcx, static_cast<int>(kRipOffset)), rax);
    a.ret();
}

static void EmitRet(Assembler& a) {
    a.mov(rdx, VReg(VCPU_RSP));
    a.mov(rax, qword_ptr(rdx));
    a.add(rdx, 8);
    a.mov(VReg(VCPU_RSP), rdx);
    a.mov(ptr(rcx, static_cast<int>(kRipOffset)), rax);
    a.ret();
}

static void EmitIncReg(Assembler& a, int reg_idx, int size) {
    a.mov(rdx, ptr(rcx, static_cast<int>(kFlagsOffset)));
    a.mov(rax, VReg(reg_idx));
    
    if (size == 1) {
        a.add(al, 1);
    } else if (size == 2) {
        a.add(ax, 1);
    } else if (size == 4) {
        a.add(eax, 1);
    } else {
        a.add(rax, 1);
    }
    
    a.mov(VReg(reg_idx), rax);
    a.pushfq();
    a.pop(rax);
    a.and_(rdx, 1);
    a.and_(rax, int64_t(-2));
    a.or_(rax, rdx);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitDecReg(Assembler& a, int reg_idx, int size) {
    a.mov(rdx, ptr(rcx, static_cast<int>(kFlagsOffset)));
    a.mov(rax, VReg(reg_idx));
    
    if (size == 1) {
        a.sub(al, 1);
    } else if (size == 2) {
        a.sub(ax, 1);
    } else if (size == 4) {
        a.sub(eax, 1);
    } else {
        a.sub(rax, 1);
    }
    
    a.mov(VReg(reg_idx), rax);
    a.pushfq();
    a.pop(rax);
    a.and_(rdx, 1);
    a.and_(rax, int64_t(-2));
    a.or_(rax, rdx);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitLea(Assembler& a, const DecodedInstr& instr) {
    int dst_idx = instr.reg_ids[0];
    a.xor_(eax, eax);
    if (instr.mem_is_rip_relative) {
        uint64_t rip_after = instr.addr + instr.length;
        a.mov(rax, rip_after);
        if (instr.mem_disp != 0) {
            a.add(rax, static_cast<uint64_t>(instr.mem_disp));
        }
    } else {
        if (instr.mem_base >= 0) {
            a.add(rax, VReg(instr.mem_base));
        }
        if (instr.mem_index >= 0) {
            a.mov(rdx, VReg(instr.mem_index));
            switch (instr.mem_scale) {
                case 2: a.add(rdx, rdx); break;
                case 4: a.shl(rdx, 2);   break;
                case 8: a.shl(rdx, 3);   break;
            }
            a.add(rax, rdx);
        }
        if (instr.mem_disp != 0) {
            a.add(rax, static_cast<uint64_t>(instr.mem_disp));
        }
    }
    a.mov(VReg(dst_idx), rax);
}

static void EmitNop(Assembler& a) {
    a.nop();
}

static void EmitCmpRegReg(Assembler& a, int dst_idx, int src_idx, int size) {
    a.mov(rax, VReg(dst_idx));
    auto rd = PickReg(rax, size);
    a.mov(rdx, VReg(src_idx));
    auto rs = PickReg(rdx, size);
    a.sub(rd, rs);
    a.pushfq();
    a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitTestRegReg(Assembler& a, int dst_idx, int src_idx, int size) {
    a.mov(rax, VReg(dst_idx));
    auto rd = PickReg(rax, size);
    a.mov(rdx, VReg(src_idx));
    auto rs = PickReg(rdx, size);
    a.and_(rd, rs);
    a.pushfq();
    a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

// ============================================================================
// VMP instruction handlers (obfuscation support)
// ============================================================================

static void EmitPushfq(Assembler& a) {
    a.mov(rdx, VReg(VCPU_RSP));
    a.sub(rdx, 8);
    a.mov(VReg(VCPU_RSP), rdx);
    a.mov(rax, ptr(rcx, static_cast<int>(kFlagsOffset)));
    a.mov(qword_ptr(rdx), rax);
}

static void EmitPopfq(Assembler& a) {
    a.mov(rdx, VReg(VCPU_RSP));
    a.mov(rax, qword_ptr(rdx));
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
    a.add(rdx, 8);
    a.mov(VReg(VCPU_RSP), rdx);
}

static void EmitStc(Assembler& a) {
    a.mov(rax, ptr(rcx, static_cast<int>(kFlagsOffset)));
    a.or_(rax, 1);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitClc(Assembler& a) {
    a.mov(rax, ptr(rcx, static_cast<int>(kFlagsOffset)));
    a.and_(rax, ~1ULL);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitCmc(Assembler& a) {
    a.mov(rax, ptr(rcx, static_cast<int>(kFlagsOffset)));
    a.xor_(rax, 1);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitNegReg(Assembler& a, int reg_idx, int size) {
    a.mov(rax, VReg(reg_idx));
    auto r = PickReg(rax, size);
    a.neg(r);
    a.mov(VReg(reg_idx), rax);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitNotReg(Assembler& a, int reg_idx, int size) {
    a.mov(rax, VReg(reg_idx));
    auto r = PickReg(rax, size);
    a.not_(r);
    a.mov(VReg(reg_idx), rax);
}

static void EmitBswapReg(Assembler& a, int reg_idx, int size) {
    a.mov(rax, VReg(reg_idx));
    if (size == 4) {
        a.bswap(eax);
    } else {
        a.bswap(rax);
    }
    a.mov(VReg(reg_idx), rax);
}

static void EmitCwd(Assembler& a) {
    a.mov(rax, VReg(VCPU_RAX));
    a.xor_(edx, edx);
    a.cwd();
    a.mov(VReg(VCPU_RDX), rdx);
}

static void EmitMovsxdRegReg(Assembler& a, int dst_idx, int src_idx) {
    a.movsxd(rax, dword_ptr(rcx, src_idx * 8));
    a.mov(VReg(dst_idx), rax);
}

static void EmitMovsxRegReg(Assembler& a, int dst_idx, int src_idx, int src_size) {
    a.mov(rax, VReg(src_idx));
    auto r = PickReg(rax, src_size);
    a.movsx(rax, r);
    a.mov(VReg(dst_idx), rax);
}

static void EmitMovzxRegReg(Assembler& a, int dst_idx, int src_idx, int src_size) {
    a.mov(rax, VReg(src_idx));
    auto r = PickReg(rax, src_size);
    a.movzx(rax, r);
    a.mov(VReg(dst_idx), rax);
}

static void EmitMovsxRegMem(Assembler& a, int dst_idx, const DecodedInstr& instr, int src_size) {
    EmitComputeAddress(a, instr);
    if (src_size <= 1)
        a.movsx(rax, byte_ptr(rdx));
    else if (src_size <= 2)
        a.movsx(rax, word_ptr(rdx));
    else
        a.movsxd(rax, dword_ptr(rdx));
    a.mov(VReg(dst_idx), rax);
}

static void EmitMovzxRegMem(Assembler& a, int dst_idx, const DecodedInstr& instr, int src_size) {
    EmitComputeAddress(a, instr);
    if (src_size <= 1)
        a.movzx(rax, byte_ptr(rdx));
    else if (src_size <= 2)
        a.movzx(rax, word_ptr(rdx));
    else
        a.mov(rax, dword_ptr(rdx));
    a.mov(VReg(dst_idx), rax);
}

enum ShiftOp { kShl, kShr, kSar, kRor, kRol, kRcr };

static void EmitShiftCl(Assembler& a, ShiftOp op, int reg_idx, int size) {
    // Load destination BEFORE modifying cl (which corrupts rcx lower byte)
    a.mov(rax, VReg(reg_idx));
    auto r = PickReg(rax, size);
    // Save rcx, load virtual CL
    a.push(rcx);
    a.mov(cl, byte_ptr(rcx, VCPU_RCX * 8));
    switch (op) {
        case kShl: a.shl(r, cl); break;
        case kShr: a.shr(r, cl); break;
        case kSar: a.sar(r, cl); break;
        case kRor: a.ror(r, cl); break;
        case kRol: a.rol(r, cl); break;
        case kRcr: a.rcr(r, cl); break;
    }
    // Restore rcx BEFORE storing result (VReg uses rcx as base)
    a.pop(rcx);
    a.mov(VReg(reg_idx), rax);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitShiftImm(Assembler& a, ShiftOp op, int reg_idx, uint64_t imm, int size) {
    a.mov(rax, VReg(reg_idx));
    auto r = PickReg(rax, size);
    uint32_t shift = static_cast<uint32_t>(imm & 0x1F);
    switch (op) {
        case kShl: a.shl(r, shift); break;
        case kShr: a.shr(r, shift); break;
        case kSar: a.sar(r, shift); break;
        case kRor: a.ror(r, shift); break;
        case kRol: a.rol(r, shift); break;
        case kRcr: a.rcr(r, shift); break;
    }
    a.mov(VReg(reg_idx), rax);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitSbbRegReg(Assembler& a, int dst_idx, int src_idx) {
    a.mov(rax, ptr(rcx, static_cast<int>(kFlagsOffset)));
    a.push(rax);
    a.popfq();
    a.mov(rax, VReg(dst_idx));
    a.sbb(rax, VReg(src_idx));
    a.mov(VReg(dst_idx), rax);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitAdcRegReg(Assembler& a, int dst_idx, int src_idx) {
    a.mov(rax, ptr(rcx, static_cast<int>(kFlagsOffset)));
    a.push(rax);
    a.popfq();
    a.mov(rax, VReg(dst_idx));
    a.adc(rax, VReg(src_idx));
    a.mov(VReg(dst_idx), rax);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitSbbRegImm(Assembler& a, int dst_idx, uint64_t imm) {
    a.mov(rax, ptr(rcx, static_cast<int>(kFlagsOffset)));
    a.push(rax);
    a.popfq();
    a.mov(rax, VReg(dst_idx));
    a.sbb(rax, imm);
    a.mov(VReg(dst_idx), rax);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitAdcRegImm(Assembler& a, int dst_idx, uint64_t imm) {
    a.mov(rax, ptr(rcx, static_cast<int>(kFlagsOffset)));
    a.push(rax);
    a.popfq();
    a.mov(rax, VReg(dst_idx));
    a.adc(rax, imm);
    a.mov(VReg(dst_idx), rax);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

enum BitOp { kBt, kBts, kBtr, kBtc };

static void EmitBitOpRegReg(Assembler& a, BitOp op, int dst_idx, int bit_idx, int dst_size) {
    a.mov(rax, VReg(dst_idx));
    auto rd = PickReg(rax, dst_size);
    a.mov(rdx, VReg(bit_idx));
    int bit_size = (dst_size <= 2) ? dst_size : 8;
    auto rb = PickReg(rdx, bit_size);
    switch (op) {
        case kBt:  a.bt(rd, rb); break;
        case kBts: a.bts(rd, rb); break;
        case kBtr: a.btr(rd, rb); break;
        case kBtc: a.btc(rd, rb); break;
    }
    if (op != kBt) a.mov(VReg(dst_idx), rax);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitBitOpRegImm(Assembler& a, BitOp op, int dst_idx, uint64_t imm, int dst_size) {
    a.mov(rax, VReg(dst_idx));
    auto rd = PickReg(rax, dst_size);
    uint32_t bit = static_cast<uint32_t>(imm);
    switch (op) {
        case kBt:  a.bt(rd, bit); break;
        case kBts: a.bts(rd, bit); break;
        case kBtr: a.btr(rd, bit); break;
        case kBtc: a.btc(rd, bit); break;
    }
    if (op != kBt) a.mov(VReg(dst_idx), rax);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitXaddRegReg(Assembler& a, int dst_idx, int src_idx, int size) {
    a.mov(rax, VReg(dst_idx));
    auto rd = PickReg(rax, size);
    a.mov(rdx, VReg(src_idx));
    auto rs = PickReg(rdx, size);
    a.xadd(rd, rs);
    // After xadd: rax = original src, rdx = original dst + original src
    if (dst_idx == src_idx) {
        a.mov(VReg(dst_idx), rdx);
    } else {
        a.mov(VReg(dst_idx), rax);
        a.mov(VReg(src_idx), rdx);
    }
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitBsfRegReg(Assembler& a, int dst_idx, int src_idx, int size) {
    a.mov(rax, VReg(dst_idx));       // Save old destination
    a.mov(rdx, VReg(src_idx));        // Load source
    auto rs = PickReg(rdx, size);
    a.bsf(rdx, rs);                   // rdx = bit index (unchanged if source=0)
    a.cmovz(rdx, rax);               // If ZF=1 (source was 0), keep old dst value
    a.mov(VReg(dst_idx), rdx);        // Store result
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitBsrRegReg(Assembler& a, int dst_idx, int src_idx, int size) {
    a.mov(rax, VReg(dst_idx));       // Save old destination
    a.mov(rdx, VReg(src_idx));        // Load source
    auto rs = PickReg(rdx, size);
    a.bsr(rdx, rs);                   // rdx = bit index (unchanged if source=0)
    a.cmovz(rdx, rax);               // If ZF=1 (source was 0), keep old dst value
    a.mov(VReg(dst_idx), rdx);        // Store result
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitXchgRegReg(Assembler& a, int dst_idx, int src_idx, int size) {
    a.mov(rax, VReg(dst_idx));
    a.mov(rdx, VReg(src_idx));
    auto rd = PickReg(rax, size);
    auto rs = PickReg(rdx, size);
    a.xchg(rd, rs);
    a.mov(VReg(dst_idx), rax);
    a.mov(VReg(src_idx), rdx);
}

static void EmitEndBlock(Assembler& a, uint64_t next_rip) {
    a.mov(rax, next_rip);
    a.mov(ptr(rcx, static_cast<int>(kRipOffset)), rax);
    a.ret();
}

static int GetJccCondition(const std::string& mnemonic) {
    if (mnemonic == "jo")   return 0;
    if (mnemonic == "jno")  return 1;
    if (mnemonic == "jb" || mnemonic == "jc" || mnemonic == "jnae") return 2;
    if (mnemonic == "jae" || mnemonic == "jnb" || mnemonic == "jnc") return 3;
    if (mnemonic == "je" || mnemonic == "jz") return 4;
    if (mnemonic == "jne" || mnemonic == "jnz") return 5;
    if (mnemonic == "jbe" || mnemonic == "jna") return 6;
    if (mnemonic == "ja" || mnemonic == "jnbe") return 7;
    if (mnemonic == "js")   return 8;
    if (mnemonic == "jns")  return 9;
    if (mnemonic == "jp" || mnemonic == "jpe") return 10;
    if (mnemonic == "jnp" || mnemonic == "jpo") return 11;
    if (mnemonic == "jl" || mnemonic == "jnge") return 12;
    if (mnemonic == "jge" || mnemonic == "jnl") return 13;
    if (mnemonic == "jle" || mnemonic == "jng") return 14;
    if (mnemonic == "jg" || mnemonic == "jnle") return 15;
    return -1;
}

static void EmitJcc(Assembler& a, const DecodedInstr& instr, uint64_t next_rip) {
    int cc = GetJccCondition(instr.mnemonic);
    if (cc < 0) {
        EmitEndBlock(a, next_rip);
        return;
    }

    uint64_t taken = instr.branch_target;
    uint64_t not_taken = next_rip;
    Label taken_label = a.new_label();
    Label done = a.new_label();

    a.mov(rdx, ptr(rcx, static_cast<int>(kFlagsOffset)));

    switch (cc) {
        case 0:  a.test(rdx, 0x800); a.jnz(taken_label); break;
        case 1:  a.test(rdx, 0x800); a.jz(taken_label);  break;
        case 2:  a.test(rdx, 0x001); a.jnz(taken_label); break;
        case 3:  a.test(rdx, 0x001); a.jz(taken_label);  break;
        case 4:  a.test(rdx, 0x040); a.jnz(taken_label); break;
        case 5:  a.test(rdx, 0x040); a.jz(taken_label);  break;
        case 6:  a.test(rdx, 0x041); a.jnz(taken_label); break;
        case 7:  a.test(rdx, 0x041); a.jz(taken_label);  break;
        case 8:  a.test(rdx, 0x080); a.jnz(taken_label); break;
        case 9:  a.test(rdx, 0x080); a.jz(taken_label);  break;
        case 10: a.test(rdx, 0x004); a.jnz(taken_label); break;
        case 11: a.test(rdx, 0x004); a.jz(taken_label);  break;
        case 12:
            a.mov(rax, rdx);
            a.shr(rdx, 4);
            a.xor_(rax, rdx);
            a.test(rax, 0x080);
            a.jnz(taken_label);
            break;
        case 13:
            a.mov(rax, rdx);
            a.shr(rdx, 4);
            a.xor_(rax, rdx);
            a.test(rax, 0x080);
            a.jz(taken_label);
            break;
        case 14:
            a.mov(rax, rdx);
            a.shr(rax, 4);
            a.xor_(rax, rdx);
            a.test(rax, 0x080);
            a.jnz(taken_label);
            a.test(rdx, 0x040);
            a.jnz(taken_label);
            break;
        case 15:
        {
            Label jg_not_taken = a.new_label();
            a.mov(rax, rdx);
            a.shr(rax, 4);
            a.xor_(rax, rdx);
            a.test(rax, 0x080);
            a.jnz(jg_not_taken);       // SF≠OF → not taken
            a.test(rdx, 0x040);
            a.jnz(jg_not_taken);       // ZF=1 → not taken
            a.jmp(taken_label);        // SF=OF AND ZF=0 → taken
            a.bind(jg_not_taken);
            break;
        }
    }

    EmitEndBlock(a, not_taken);
    a.jmp(done);
    a.bind(taken_label);
    EmitEndBlock(a, taken);
    a.bind(done);
}

JITCompiler::JITCompiler()
    : rt_(new JitRuntime()), compiled_count_(0) {}

JITCompiler::~JITCompiler() {
    delete static_cast<JitRuntime*>(rt_);
}

TraceletFunc JITCompiler::Compile(const std::vector<DecodedInstr>& block, uint64_t next_rip,
                                   const char* const* text_ptrs, bool tracing) {
    auto* rt = static_cast<JitRuntime*>(rt_);

    CodeHolder code;
    code.init(rt->environment());
    x86::Assembler a(&code);

    for (size_t i = 0; i < block.size(); i++) {
        const auto& instr = block[i];
        if (instr.is_branch || instr.is_call || instr.is_ret) {
            continue;
        }

        if (instr.mnemonic == "mov") {
            if (instr.op_count >= 2) {
                if (instr.op_types[1] == 4 && instr.op_types[0] == 1) {
                    EmitMovImmToReg(a, instr.reg_ids[0], instr.immediates[1]);
                } else if (instr.op_types[1] == 1 && instr.op_types[0] == 1) {
                    EmitMovRegReg(a, instr.reg_ids[0], instr.reg_ids[1]);
                } else if (instr.op_types[1] == 2 && instr.op_types[0] == 1) {
                    EmitMovRegMem(a, instr.reg_ids[0], instr);
                } else if (instr.op_types[0] == 2 && instr.op_types[1] == 1) {
                    EmitMovMemReg(a, instr.reg_ids[1], instr);
                }
            }
        } else if (instr.mnemonic == "add") {
            if (instr.op_count >= 2) {
                int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
                if (instr.op_types[0] == 1 && instr.op_types[1] == 1) {
                    EmitAddRegReg(a, instr.reg_ids[0], instr.reg_ids[1], sz);
                } else if (instr.op_types[0] == 1 && instr.op_types[1] == 4) {
                    EmitAddRegImm(a, instr.reg_ids[0], instr.immediates[1], sz);
                } else if (instr.op_types[0] == 1 && instr.op_types[1] == 2) {
                    EmitAddRegMem(a, instr.reg_ids[0], instr);
                } else if (instr.op_types[0] == 2 && instr.op_types[1] == 1) {
                    EmitAddMemReg(a, instr.reg_ids[1], instr);
                }
            }
        } else if (instr.mnemonic == "sub") {
            if (instr.op_count >= 2) {
                int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
                if (instr.op_types[0] == 1 && instr.op_types[1] == 1) {
                    EmitSubRegReg(a, instr.reg_ids[0], instr.reg_ids[1], sz);
                } else if (instr.op_types[0] == 1 && instr.op_types[1] == 4) {
                    EmitSubRegImm(a, instr.reg_ids[0], instr.immediates[1], sz);
                } else if (instr.op_types[0] == 1 && instr.op_types[1] == 2) {
                    EmitSubRegMem(a, instr.reg_ids[0], instr);
                } else if (instr.op_types[0] == 2 && instr.op_types[1] == 1) {
                    EmitSubMemReg(a, instr.reg_ids[1], instr);
                }
            }
        } else if (instr.mnemonic == "xor") {
            if (instr.op_count >= 2) {
                int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
                if (instr.op_types[0] == 1 && instr.op_types[1] == 1) {
                    EmitXorRegReg(a, instr.reg_ids[0], instr.reg_ids[1], sz);
                } else if (instr.op_types[0] == 1 && instr.op_types[1] == 4) {
                    EmitXorRegImm(a, instr.reg_ids[0], instr.immediates[1], sz);
                } else if (instr.op_types[0] == 1 && instr.op_types[1] == 2) {
                    EmitXorRegMem(a, instr.reg_ids[0], instr);
                } else if (instr.op_types[0] == 2 && instr.op_types[1] == 1) {
                    EmitXorMemReg(a, instr.reg_ids[1], instr);
                }
            }
        } else if (instr.mnemonic == "and") {
            if (instr.op_count >= 2) {
                int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
                if (instr.op_types[0] == 1 && instr.op_types[1] == 1) {
                    EmitAndRegReg(a, instr.reg_ids[0], instr.reg_ids[1], sz);
                } else if (instr.op_types[0] == 1 && instr.op_types[1] == 4) {
                    EmitAndRegImm(a, instr.reg_ids[0], instr.immediates[1], sz);
                } else if (instr.op_types[0] == 1 && instr.op_types[1] == 2) {
                    EmitAndRegMem(a, instr.reg_ids[0], instr);
                } else if (instr.op_types[0] == 2 && instr.op_types[1] == 1) {
                    EmitAndMemReg(a, instr.reg_ids[1], instr);
                }
            }
        } else if (instr.mnemonic == "or") {
            if (instr.op_count >= 2) {
                int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
                if (instr.op_types[0] == 1 && instr.op_types[1] == 1) {
                    EmitOrRegReg(a, instr.reg_ids[0], instr.reg_ids[1], sz);
                } else if (instr.op_types[0] == 1 && instr.op_types[1] == 4) {
                    EmitOrRegImm(a, instr.reg_ids[0], instr.immediates[1], sz);
                } else if (instr.op_types[0] == 1 && instr.op_types[1] == 2) {
                    EmitOrRegMem(a, instr.reg_ids[0], instr);
                } else if (instr.op_types[0] == 2 && instr.op_types[1] == 1) {
                    EmitOrMemReg(a, instr.reg_ids[1], instr);
                }
            }
        } else if (instr.mnemonic == "cmp") {
            if (instr.op_count >= 2) {
                int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
                if (instr.op_types[0] == 1 && instr.op_types[1] == 1) {
                    EmitCmpRegReg(a, instr.reg_ids[0], instr.reg_ids[1], sz);
                } else if (instr.op_types[0] == 1 && instr.op_types[1] == 4) {
                    EmitCmpRegImm(a, instr.reg_ids[0], instr.immediates[1], sz);
                } else if (instr.op_types[0] == 1 && instr.op_types[1] == 2) {
                    EmitCmpRegMem(a, instr.reg_ids[0], instr);
                } else if (instr.op_types[0] == 2 && instr.op_types[1] == 1) {
                    EmitCmpMemReg(a, instr.reg_ids[1], instr);
                }
            }
        } else if (instr.mnemonic == "test") {
            if (instr.op_count >= 2) {
                int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
                if (instr.op_types[0] == 1 && instr.op_types[1] == 1) {
                    EmitTestRegReg(a, instr.reg_ids[0], instr.reg_ids[1], sz);
                } else if (instr.op_types[0] == 1 && instr.op_types[1] == 4) {
                    EmitTestRegImm(a, instr.reg_ids[0], instr.immediates[1], sz);
                } else if (instr.op_types[0] == 1 && instr.op_types[1] == 2) {
                    EmitTestRegMem(a, instr.reg_ids[0], instr);
                } else if (instr.op_types[0] == 2 && instr.op_types[1] == 1) {
                    EmitTestMemReg(a, instr.reg_ids[1], instr);
                }
            }
        } else if (instr.mnemonic == "push") {
            if (instr.op_count >= 1 && instr.op_types[0] == 1) {
                EmitPushReg(a, instr.reg_ids[0]);
            } else if (instr.op_count >= 1 && instr.op_types[0] == 4) {
                EmitPushImm(a, instr.immediates[0]);
            }
        } else if (instr.mnemonic == "pop") {
            if (instr.op_count >= 1 && instr.op_types[0] == 1) {
                EmitPopReg(a, instr.reg_ids[0]);
            }
        } else if (instr.mnemonic == "inc") {
            if (instr.op_count >= 1 && instr.op_types[0] == 1) {
                int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
                EmitIncReg(a, instr.reg_ids[0], sz);
            }
        } else if (instr.mnemonic == "dec") {
            if (instr.op_count >= 1 && instr.op_types[0] == 1) {
                int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
                EmitDecReg(a, instr.reg_ids[0], sz);
            }
        } else if (instr.mnemonic == "lea") {
            if (instr.op_count >= 2 && instr.op_types[1] == 2) {
                EmitLea(a, instr);
            }
        } else if (instr.mnemonic == "nop") {
            EmitNop(a);
        } else if (instr.mnemonic == "int3") {
            EmitNop(a);
        } else if (instr.mnemonic == "pushfq") {
            EmitPushfq(a);
        } else if (instr.mnemonic == "popfq") {
            EmitPopfq(a);
        } else if (instr.mnemonic == "stc") {
            EmitStc(a);
        } else if (instr.mnemonic == "clc") {
            EmitClc(a);
        } else if (instr.mnemonic == "cmc") {
            EmitCmc(a);
        } else if (instr.mnemonic == "neg") {
            if (instr.op_count >= 1 && instr.op_types[0] == 1) {
                int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
                EmitNegReg(a, instr.reg_ids[0], sz);
            }
        } else if (instr.mnemonic == "not") {
            if (instr.op_count >= 1 && instr.op_types[0] == 1) {
                int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
                EmitNotReg(a, instr.reg_ids[0], sz);
            }
        } else if (instr.mnemonic == "bswap") {
            if (instr.op_count >= 1 && instr.op_types[0] == 1) {
                int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
                EmitBswapReg(a, instr.reg_ids[0], sz);
            }
        } else if (instr.mnemonic == "cqo" || instr.mnemonic == "cdq" || instr.mnemonic == "cwd") {
            EmitCwd(a);
        } else if (instr.mnemonic == "movsxd") {
            if (instr.op_types[1] == 1)
                EmitMovsxdRegReg(a, instr.reg_ids[0], instr.reg_ids[1]);
            else if (instr.op_types[1] == 2)
                EmitMovsxRegMem(a, instr.reg_ids[0], instr, std::max<int>(instr.op_sizes[1], 4));
        } else if (instr.mnemonic == "movsx") {
            if (instr.op_types[1] == 1)
                EmitMovsxRegReg(a, instr.reg_ids[0], instr.reg_ids[1], instr.op_sizes[1]);
            else if (instr.op_types[1] == 2)
                EmitMovsxRegMem(a, instr.reg_ids[0], instr, instr.op_sizes[1]);
        } else if (instr.mnemonic == "movzx") {
            if (instr.op_types[1] == 1)
                EmitMovzxRegReg(a, instr.reg_ids[0], instr.reg_ids[1], instr.op_sizes[1]);
            else if (instr.op_types[1] == 2)
                EmitMovzxRegMem(a, instr.reg_ids[0], instr, instr.op_sizes[1]);
        } else if (instr.mnemonic == "shl") {
            if (instr.op_count >= 2 && instr.op_types[0] == 1) {
                int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
                if (instr.op_types[1] == 4)
                    EmitShiftImm(a, kShl, instr.reg_ids[0], instr.immediates[1], sz);
                else if (instr.op_types[1] == 1)
                    EmitShiftCl(a, kShl, instr.reg_ids[0], sz);
            }
        } else if (instr.mnemonic == "shr") {
            if (instr.op_count >= 2 && instr.op_types[0] == 1) {
                int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
                if (instr.op_types[1] == 4)
                    EmitShiftImm(a, kShr, instr.reg_ids[0], instr.immediates[1], sz);
                else if (instr.op_types[1] == 1)
                    EmitShiftCl(a, kShr, instr.reg_ids[0], sz);
            }
        } else if (instr.mnemonic == "sar") {
            if (instr.op_count >= 2 && instr.op_types[0] == 1) {
                int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
                if (instr.op_types[1] == 4)
                    EmitShiftImm(a, kSar, instr.reg_ids[0], instr.immediates[1], sz);
                else if (instr.op_types[1] == 1)
                    EmitShiftCl(a, kSar, instr.reg_ids[0], sz);
            }
        } else if (instr.mnemonic == "ror") {
            if (instr.op_count >= 2 && instr.op_types[0] == 1) {
                int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
                if (instr.op_types[1] == 4)
                    EmitShiftImm(a, kRor, instr.reg_ids[0], instr.immediates[1], sz);
                else if (instr.op_types[1] == 1)
                    EmitShiftCl(a, kRor, instr.reg_ids[0], sz);
            }
        } else if (instr.mnemonic == "rol") {
            if (instr.op_count >= 2 && instr.op_types[0] == 1) {
                int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
                if (instr.op_types[1] == 4)
                    EmitShiftImm(a, kRol, instr.reg_ids[0], instr.immediates[1], sz);
                else if (instr.op_types[1] == 1)
                    EmitShiftCl(a, kRol, instr.reg_ids[0], sz);
            }
        } else if (instr.mnemonic == "rcr") {
            if (instr.op_count >= 2 && instr.op_types[0] == 1) {
                int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
                if (instr.op_types[1] == 4)
                    EmitShiftImm(a, kRcr, instr.reg_ids[0], instr.immediates[1], sz);
                else if (instr.op_types[1] == 1)
                    EmitShiftCl(a, kRcr, instr.reg_ids[0], sz);
            }
        } else if (instr.mnemonic == "sbb") {
            if (instr.op_count >= 2 && instr.op_types[0] == 1) {
                if (instr.op_types[1] == 1)
                    EmitSbbRegReg(a, instr.reg_ids[0], instr.reg_ids[1]);
                else if (instr.op_types[1] == 4)
                    EmitSbbRegImm(a, instr.reg_ids[0], instr.immediates[1]);
            }
        } else if (instr.mnemonic == "adc") {
            if (instr.op_count >= 2 && instr.op_types[0] == 1) {
                if (instr.op_types[1] == 1)
                    EmitAdcRegReg(a, instr.reg_ids[0], instr.reg_ids[1]);
                else if (instr.op_types[1] == 4)
                    EmitAdcRegImm(a, instr.reg_ids[0], instr.immediates[1]);
            }
        } else if (instr.mnemonic == "bt") {
            if (instr.op_count >= 2 && instr.op_types[0] == 1) {
                int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
                if (instr.op_types[1] == 1)
                    EmitBitOpRegReg(a, kBt, instr.reg_ids[0], instr.reg_ids[1], sz);
                else if (instr.op_types[1] == 4)
                    EmitBitOpRegImm(a, kBt, instr.reg_ids[0], instr.immediates[1], sz);
            }
        } else if (instr.mnemonic == "bts") {
            if (instr.op_count >= 2 && instr.op_types[0] == 1) {
                int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
                if (instr.op_types[1] == 1)
                    EmitBitOpRegReg(a, kBts, instr.reg_ids[0], instr.reg_ids[1], sz);
                else if (instr.op_types[1] == 4)
                    EmitBitOpRegImm(a, kBts, instr.reg_ids[0], instr.immediates[1], sz);
            }
        } else if (instr.mnemonic == "btr") {
            if (instr.op_count >= 2 && instr.op_types[0] == 1) {
                int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
                if (instr.op_types[1] == 1)
                    EmitBitOpRegReg(a, kBtr, instr.reg_ids[0], instr.reg_ids[1], sz);
                else if (instr.op_types[1] == 4)
                    EmitBitOpRegImm(a, kBtr, instr.reg_ids[0], instr.immediates[1], sz);
            }
        } else if (instr.mnemonic == "btc") {
            if (instr.op_count >= 2 && instr.op_types[0] == 1) {
                int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
                if (instr.op_types[1] == 1)
                    EmitBitOpRegReg(a, kBtc, instr.reg_ids[0], instr.reg_ids[1], sz);
                else if (instr.op_types[1] == 4)
                    EmitBitOpRegImm(a, kBtc, instr.reg_ids[0], instr.immediates[1], sz);
            }
        } else if (instr.mnemonic == "xadd") {
            if (instr.op_count >= 2 && instr.op_types[0] == 1 && instr.op_types[1] == 1) {
                int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
                EmitXaddRegReg(a, instr.reg_ids[0], instr.reg_ids[1], sz);
            }
        } else if (instr.mnemonic == "bsf") {
            if (instr.op_count >= 2 && instr.op_types[0] == 1 && instr.op_types[1] == 1) {
                int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
                EmitBsfRegReg(a, instr.reg_ids[0], instr.reg_ids[1], sz);
            }
        } else if (instr.mnemonic == "bsr") {
            if (instr.op_count >= 2 && instr.op_types[0] == 1 && instr.op_types[1] == 1) {
                int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
                EmitBsrRegReg(a, instr.reg_ids[0], instr.reg_ids[1], sz);
            }
        } else if (instr.mnemonic == "xchg") {
            if (instr.op_count >= 2 && instr.op_types[0] == 1 && instr.op_types[1] == 1) {
                int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
                EmitXchgRegReg(a, instr.reg_ids[0], instr.reg_ids[1], sz);
            }
        }
        if (tracing) {
            EmitTraceCall(a, instr.addr, text_ptrs ? text_ptrs[i] : instr.text.c_str());
        }
    }

    const auto& last = block.back();
    const char* last_text = text_ptrs ? text_ptrs[block.size() - 1] : last.text.c_str();
    if (GetJccCondition(last.mnemonic) >= 0) {
        if (tracing) EmitTraceCall(a, last.addr, last_text);
        EmitJcc(a, last, next_rip);
    } else if (last.is_call) {
        if (tracing) EmitTraceCall(a, last.addr, last_text);
        if (last.branch_target != 0) {
            EmitCallDirect(a, last, next_rip);
        } else {
            EmitCallIndirect(a, last, next_rip);
        }
    } else if (last.is_ret) {
        if (tracing) EmitTraceCall(a, last.addr, last_text);
        EmitRet(a);
    } else if (last.mnemonic == "jmp") {
        if (tracing) EmitTraceCall(a, last.addr, last_text);
        EmitEndBlock(a, last.branch_target);
    } else {
        EmitEndBlock(a, next_rip);
    }

    TraceletFunc func;
    asmjit::Error err = rt->add(&func, &code);
    if (static_cast<uint32_t>(err) != 0) {
        return nullptr;
    }

    compiled_count_++;
    return func;
}
