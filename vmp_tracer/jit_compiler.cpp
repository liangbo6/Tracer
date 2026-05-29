#include "jit_compiler.h"
#include "decoder.h"
#include "virtual_cpu.h"
#include <asmjit/core.h>
#include <asmjit/x86.h>
#include <cstddef>
#include <cstdio>

constexpr size_t kRipOffset   = offsetof(VirtualCPU, rip);
constexpr size_t kFlagsOffset = offsetof(VirtualCPU, flags);

using namespace asmjit;
using namespace asmjit::x86;

static Mem VReg(int idx) {
    return qword_ptr(rcx, static_cast<int>(idx * 8));
}

static void EmitMovRegReg(Assembler& a, int dst_idx, int src_idx) {
    a.mov(rax, VReg(src_idx));
    a.mov(VReg(dst_idx), rax);
}

static void EmitAddRegReg(Assembler& a, int dst_idx, int src_idx) {
    a.mov(rax, VReg(dst_idx));
    a.add(rax, VReg(src_idx));
    a.mov(VReg(dst_idx), rax);
    a.pushfq();
    a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitSubRegReg(Assembler& a, int dst_idx, int src_idx) {
    a.mov(rax, VReg(dst_idx));
    a.sub(rax, VReg(src_idx));
    a.mov(VReg(dst_idx), rax);
    a.pushfq();
    a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitXorRegReg(Assembler& a, int dst_idx, int src_idx) {
    a.mov(rax, VReg(dst_idx));
    a.xor_(rax, VReg(src_idx));
    a.mov(VReg(dst_idx), rax);
    a.pushfq();
    a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitAndRegReg(Assembler& a, int dst_idx, int src_idx) {
    a.mov(rax, VReg(dst_idx));
    a.and_(rax, VReg(src_idx));
    a.mov(VReg(dst_idx), rax);
    a.pushfq();
    a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitOrRegReg(Assembler& a, int dst_idx, int src_idx) {
    a.mov(rax, VReg(dst_idx));
    a.or_(rax, VReg(src_idx));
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
static void EmitAddRegImm(Assembler& a, int dst_reg, uint64_t imm) {
    a.mov(rax, VReg(dst_reg));
    a.add(rax, imm);
    a.mov(VReg(dst_reg), rax);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitSubRegImm(Assembler& a, int dst_reg, uint64_t imm) {
    a.mov(rax, VReg(dst_reg));
    a.sub(rax, imm);
    a.mov(VReg(dst_reg), rax);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitXorRegImm(Assembler& a, int dst_reg, uint64_t imm) {
    a.mov(rax, VReg(dst_reg));
    a.xor_(rax, imm);
    a.mov(VReg(dst_reg), rax);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitAndRegImm(Assembler& a, int dst_reg, uint64_t imm) {
    a.mov(rax, VReg(dst_reg));
    a.and_(rax, imm);
    a.mov(VReg(dst_reg), rax);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitOrRegImm(Assembler& a, int dst_reg, uint64_t imm) {
    a.mov(rax, VReg(dst_reg));
    a.or_(rax, imm);
    a.mov(VReg(dst_reg), rax);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitCmpRegImm(Assembler& a, int dst_reg, uint64_t imm) {
    a.mov(rax, VReg(dst_reg));
    a.sub(rax, imm);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitTestRegImm(Assembler& a, int dst_reg, uint64_t imm) {
    a.mov(rax, VReg(dst_reg));
    a.and_(rax, imm);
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

static void EmitIncReg(Assembler& a, int reg_idx) {
    a.mov(rdx, ptr(rcx, static_cast<int>(kFlagsOffset)));
    a.mov(rax, VReg(reg_idx));
    a.add(rax, 1);
    a.mov(VReg(reg_idx), rax);
    a.pushfq();
    a.pop(rax);
    a.and_(rdx, 1);
    a.and_(rax, int64_t(-2));
    a.or_(rax, rdx);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitDecReg(Assembler& a, int reg_idx) {
    a.mov(rdx, ptr(rcx, static_cast<int>(kFlagsOffset)));
    a.mov(rax, VReg(reg_idx));
    a.sub(rax, 1);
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

static void EmitCmpRegReg(Assembler& a, int dst_idx, int src_idx) {
    a.mov(rax, VReg(dst_idx));
    a.sub(rax, VReg(src_idx));
    a.pushfq();
    a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitTestRegReg(Assembler& a, int dst_idx, int src_idx) {
    a.mov(rax, VReg(dst_idx));
    a.and_(rax, VReg(src_idx));
    a.pushfq();
    a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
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

TraceletFunc JITCompiler::Compile(const std::vector<DecodedInstr>& block, uint64_t next_rip) {
    auto* rt = static_cast<JitRuntime*>(rt_);

    CodeHolder code;
    code.init(rt->environment());
    x86::Assembler a(&code);

    for (const auto& instr : block) {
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
                if (instr.op_types[0] == 1 && instr.op_types[1] == 1) {
                    EmitAddRegReg(a, instr.reg_ids[0], instr.reg_ids[1]);
                } else if (instr.op_types[0] == 1 && instr.op_types[1] == 4) {
                    EmitAddRegImm(a, instr.reg_ids[0], instr.immediates[1]);
                } else if (instr.op_types[0] == 1 && instr.op_types[1] == 2) {
                    EmitAddRegMem(a, instr.reg_ids[0], instr);
                } else if (instr.op_types[0] == 2 && instr.op_types[1] == 1) {
                    EmitAddMemReg(a, instr.reg_ids[1], instr);
                }
            }
        } else if (instr.mnemonic == "sub") {
            if (instr.op_count >= 2) {
                if (instr.op_types[0] == 1 && instr.op_types[1] == 1) {
                    EmitSubRegReg(a, instr.reg_ids[0], instr.reg_ids[1]);
                } else if (instr.op_types[0] == 1 && instr.op_types[1] == 4) {
                    EmitSubRegImm(a, instr.reg_ids[0], instr.immediates[1]);
                } else if (instr.op_types[0] == 1 && instr.op_types[1] == 2) {
                    EmitSubRegMem(a, instr.reg_ids[0], instr);
                } else if (instr.op_types[0] == 2 && instr.op_types[1] == 1) {
                    EmitSubMemReg(a, instr.reg_ids[1], instr);
                }
            }
        } else if (instr.mnemonic == "xor") {
            if (instr.op_count >= 2) {
                if (instr.op_types[0] == 1 && instr.op_types[1] == 1) {
                    EmitXorRegReg(a, instr.reg_ids[0], instr.reg_ids[1]);
                } else if (instr.op_types[0] == 1 && instr.op_types[1] == 4) {
                    EmitXorRegImm(a, instr.reg_ids[0], instr.immediates[1]);
                } else if (instr.op_types[0] == 1 && instr.op_types[1] == 2) {
                    EmitXorRegMem(a, instr.reg_ids[0], instr);
                } else if (instr.op_types[0] == 2 && instr.op_types[1] == 1) {
                    EmitXorMemReg(a, instr.reg_ids[1], instr);
                }
            }
        } else if (instr.mnemonic == "and") {
            if (instr.op_count >= 2) {
                if (instr.op_types[0] == 1 && instr.op_types[1] == 1) {
                    EmitAndRegReg(a, instr.reg_ids[0], instr.reg_ids[1]);
                } else if (instr.op_types[0] == 1 && instr.op_types[1] == 4) {
                    EmitAndRegImm(a, instr.reg_ids[0], instr.immediates[1]);
                } else if (instr.op_types[0] == 1 && instr.op_types[1] == 2) {
                    EmitAndRegMem(a, instr.reg_ids[0], instr);
                } else if (instr.op_types[0] == 2 && instr.op_types[1] == 1) {
                    EmitAndMemReg(a, instr.reg_ids[1], instr);
                }
            }
        } else if (instr.mnemonic == "or") {
            if (instr.op_count >= 2) {
                if (instr.op_types[0] == 1 && instr.op_types[1] == 1) {
                    EmitOrRegReg(a, instr.reg_ids[0], instr.reg_ids[1]);
                } else if (instr.op_types[0] == 1 && instr.op_types[1] == 4) {
                    EmitOrRegImm(a, instr.reg_ids[0], instr.immediates[1]);
                } else if (instr.op_types[0] == 1 && instr.op_types[1] == 2) {
                    EmitOrRegMem(a, instr.reg_ids[0], instr);
                } else if (instr.op_types[0] == 2 && instr.op_types[1] == 1) {
                    EmitOrMemReg(a, instr.reg_ids[1], instr);
                }
            }
        } else if (instr.mnemonic == "cmp") {
            if (instr.op_count >= 2) {
                if (instr.op_types[0] == 1 && instr.op_types[1] == 1) {
                    EmitCmpRegReg(a, instr.reg_ids[0], instr.reg_ids[1]);
                } else if (instr.op_types[0] == 1 && instr.op_types[1] == 4) {
                    EmitCmpRegImm(a, instr.reg_ids[0], instr.immediates[1]);
                } else if (instr.op_types[0] == 1 && instr.op_types[1] == 2) {
                    EmitCmpRegMem(a, instr.reg_ids[0], instr);
                } else if (instr.op_types[0] == 2 && instr.op_types[1] == 1) {
                    EmitCmpMemReg(a, instr.reg_ids[1], instr);
                }
            }
        } else if (instr.mnemonic == "test") {
            if (instr.op_count >= 2) {
                if (instr.op_types[0] == 1 && instr.op_types[1] == 1) {
                    EmitTestRegReg(a, instr.reg_ids[0], instr.reg_ids[1]);
                } else if (instr.op_types[0] == 1 && instr.op_types[1] == 4) {
                    EmitTestRegImm(a, instr.reg_ids[0], instr.immediates[1]);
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
                EmitIncReg(a, instr.reg_ids[0]);
            }
        } else if (instr.mnemonic == "dec") {
            if (instr.op_count >= 1 && instr.op_types[0] == 1) {
                EmitDecReg(a, instr.reg_ids[0]);
            }
        } else if (instr.mnemonic == "lea") {
            if (instr.op_count >= 2 && instr.op_types[1] == 2) {
                EmitLea(a, instr);
            }
        } else if (instr.mnemonic == "nop") {
            EmitNop(a);
        } else if (instr.mnemonic == "int3") {
            EmitNop(a);
        }
    }

    const auto& last = block.back();
    if (GetJccCondition(last.mnemonic) >= 0) {
        EmitJcc(a, last, next_rip);
    } else if (last.is_call) {
        if (last.branch_target != 0) {
            EmitCallDirect(a, last, next_rip);
        } else {
            EmitCallIndirect(a, last, next_rip);
        }
    } else if (last.is_ret) {
        EmitRet(a);
    } else if (last.mnemonic == "jmp") {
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
