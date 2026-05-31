// jit_compiler.cpp 鈥?AsmJit-based JIT compiler: x64 machine code 鈫?tracelets.
//
// Architecture:
//   All JIT handlers share the VReg/PickReg/MemPtr utilities and the RCX invariant
//   defined in jit_common.h. Condition evaluation is in jit_cond.h.

#include "jit_compiler.h"
#include "jit_common.h"
#include "jit_cond.h"
#include "decoder.h"
#include "virtual_cpu.h"
#include "trace_callback.h"
#include <asmjit/core.h>
#include <asmjit/x86.h>
#include <cstddef>
#include <cstdio>

using namespace asmjit;
using namespace asmjit::x86;

// ============================================================================
// Register transfer handlers (mov, movsx, movzx, movsxd, xchg)
// ============================================================================

static void EmitMovRegReg(Assembler& a, int dst_idx, int src_idx, int size) {
    a.mov(rax, VReg(dst_idx));
    a.mov(rdx, VReg(src_idx));
    auto rd = PickReg(rax, size);
    auto rs = PickReg(rdx, size);
    a.mov(rd, rs);
    a.mov(VReg(dst_idx), rax);
}

// ============================================================================
// Binary arithmetic handlers (add, sub, xor, and, or) 鈥?reg/reg form.
// Flags are captured via pushfq/pop after the operation.
// ============================================================================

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

static void EmitMovImmToReg(Assembler& a, int reg_idx, uint64_t imm, int size) {
    if (size == 4) {
        a.mov(eax, static_cast<uint32_t>(imm));
        a.mov(VReg(reg_idx), rax);
        return;
    }
    if (size == 1 || size == 2) {
        a.mov(rax, VReg(reg_idx));
        auto r = PickReg(rax, size);
        a.mov(r, static_cast<uint32_t>(imm));
        a.mov(VReg(reg_idx), rax);
        return;
    }
    a.mov(rax, imm);
    a.mov(VReg(reg_idx), rax);
}

static void EmitMovRegMem(Assembler& a, int dst_reg, const DecodedInstr& instr) {
    EmitComputeAddress(a, instr);
    int size = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
    if (size < 4) {
        a.mov(rax, VReg(dst_reg));
    }
    auto rd = PickReg(rax, size);
    a.mov(rd, MemPtr(rdx, size, instr.segment));
    a.mov(VReg(dst_reg), rax);
}

static void EmitMovMemReg(Assembler& a, int src_reg, const DecodedInstr& instr) {
    EmitComputeAddress(a, instr);
    int size = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
    a.mov(rax, VReg(src_reg));
    a.mov(MemPtr(rdx, size, instr.segment), rax);
}

// Binary op: reg = reg op [mem]  (read memory, op with register, no write-back)
static void EmitAddRegMem(Assembler& a, int dst_reg, const DecodedInstr& instr, int size) {
    EmitComputeAddress(a, instr);
    a.mov(rax, VReg(dst_reg));
    a.add(rax, MemPtr(rdx, size, instr.segment));
    a.mov(VReg(dst_reg), rax);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitSubRegMem(Assembler& a, int dst_reg, const DecodedInstr& instr, int size) {
    EmitComputeAddress(a, instr);
    a.mov(rax, VReg(dst_reg));
    a.sub(rax, MemPtr(rdx, size, instr.segment));
    a.mov(VReg(dst_reg), rax);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitXorRegMem(Assembler& a, int dst_reg, const DecodedInstr& instr, int size) {
    EmitComputeAddress(a, instr);
    a.mov(rax, VReg(dst_reg));
    a.xor_(rax, MemPtr(rdx, size, instr.segment));
    a.mov(VReg(dst_reg), rax);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitAndRegMem(Assembler& a, int dst_reg, const DecodedInstr& instr, int size) {
    EmitComputeAddress(a, instr);
    a.mov(rax, VReg(dst_reg));
    a.and_(rax, MemPtr(rdx, size, instr.segment));
    a.mov(VReg(dst_reg), rax);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitOrRegMem(Assembler& a, int dst_reg, const DecodedInstr& instr, int size) {
    EmitComputeAddress(a, instr);
    a.mov(rax, VReg(dst_reg));
    a.or_(rax, MemPtr(rdx, size, instr.segment));
    a.mov(VReg(dst_reg), rax);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

// Binary op: [mem] = [mem] op reg  (read-modify-write)
// Flags must be saved before address recomputation
static void EmitAddMemReg(Assembler& a, int src_reg, const DecodedInstr& instr, int size) {
    EmitComputeAddress(a, instr);
    a.mov(rax, MemPtr(rdx, size, instr.segment));
    a.add(rax, VReg(src_reg));
    a.mov(r8, rax);
    a.pushfq(); a.pop(r9);
    EmitComputeAddress(a, instr);
    a.mov(MemPtr(rdx, size, instr.segment), r8);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), r9);
}

static void EmitSubMemReg(Assembler& a, int src_reg, const DecodedInstr& instr, int size) {
    EmitComputeAddress(a, instr);
    a.mov(rax, MemPtr(rdx, size, instr.segment));
    a.sub(rax, VReg(src_reg));
    a.mov(r8, rax);
    a.pushfq(); a.pop(r9);
    EmitComputeAddress(a, instr);
    a.mov(MemPtr(rdx, size, instr.segment), r8);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), r9);
}

static void EmitXorMemReg(Assembler& a, int src_reg, const DecodedInstr& instr, int size) {
    EmitComputeAddress(a, instr);
    a.mov(rax, MemPtr(rdx, size, instr.segment));
    a.xor_(rax, VReg(src_reg));
    a.mov(r8, rax);
    a.pushfq(); a.pop(r9);
    EmitComputeAddress(a, instr);
    a.mov(MemPtr(rdx, size, instr.segment), r8);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), r9);
}

static void EmitAndMemReg(Assembler& a, int src_reg, const DecodedInstr& instr, int size) {
    EmitComputeAddress(a, instr);
    a.mov(rax, MemPtr(rdx, size, instr.segment));
    a.and_(rax, VReg(src_reg));
    a.mov(r8, rax);
    a.pushfq(); a.pop(r9);
    EmitComputeAddress(a, instr);
    a.mov(MemPtr(rdx, size, instr.segment), r8);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), r9);
}

static void EmitOrMemReg(Assembler& a, int src_reg, const DecodedInstr& instr, int size) {
    EmitComputeAddress(a, instr);
    a.mov(rax, MemPtr(rdx, size, instr.segment));
    a.or_(rax, VReg(src_reg));
    a.mov(r8, rax);
    a.pushfq(); a.pop(r9);
    EmitComputeAddress(a, instr);
    a.mov(MemPtr(rdx, size, instr.segment), r8);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), r9);
}

// ============================================================================
// Compare and Test handlers 鈥?set flags without modifying destination register.
// ============================================================================

// Cmp with memory
static void EmitCmpRegMem(Assembler& a, int reg_idx, const DecodedInstr& instr, int size) {
    EmitComputeAddress(a, instr);
    a.mov(rax, VReg(reg_idx));
    a.sub(rax, MemPtr(rdx, size, instr.segment));
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitCmpMemReg(Assembler& a, int reg_idx, const DecodedInstr& instr, int size) {
    EmitComputeAddress(a, instr);
    a.mov(rax, MemPtr(rdx, size, instr.segment));
    a.sub(rax, VReg(reg_idx));
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

// Test with memory
static void EmitTestRegMem(Assembler& a, int reg_idx, const DecodedInstr& instr, int size) {
    EmitComputeAddress(a, instr);
    a.mov(rax, VReg(reg_idx));
    a.and_(rax, MemPtr(rdx, size, instr.segment));
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitTestMemReg(Assembler& a, int reg_idx, const DecodedInstr& instr, int size) {
    EmitComputeAddress(a, instr);
    a.mov(rax, MemPtr(rdx, size, instr.segment));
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
// ============================================================================
// Stack operations 鈥?manipulate simulated RSP and simulated stack memory.
// The simulated stack is the VirtualAlloc'd buffer at cpu->stack_base.
// ============================================================================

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

// ============================================================================
// Control flow handlers 鈥?update cpu->rip and return from the tracelet.
// EmitCallDirect: push return address to simulated stack, set rip=target.
// EmitCallIndirect: push return address, read target from reg/mem, set rip.
// EmitRet: pop return address from simulated stack, set rip.
// ============================================================================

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
        // call reg 鈥?read target from virtual register
        a.mov(rax, VReg(instr.reg_ids[0]));
    } else if (instr.op_types[0] == 2) {
        // call [mem] 鈥?compute effective address, then read pointer
        if (instr.mem_is_rip_relative && instr.mem_base < 0 && instr.mem_index < 0) {
            uint64_t ptr_addr = instr.addr + instr.length +
                                static_cast<uint64_t>(instr.mem_disp);
            a.mov(rax, qword_ptr(ptr_addr));
        } else {
            EmitComputeAddress(a, instr);
            a.mov(rax, qword_ptr(rdx));
        }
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

// ============================================================================
// Unary operations (inc, dec, neg, not, bswap)
// Inc/Dec preserve the Carry Flag (CF) as required by x86 semantics.
// ============================================================================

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
// EFLAGS manipulation and VMP obfuscation support handlers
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

static void EmitCwd(Assembler& a, int size) {
    a.mov(rax, VReg(VCPU_RAX));
    a.xor_(edx, edx);
    if (size == 8)
        a.cqo();
    else if (size == 4)
        a.cdq();
    else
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

// ============================================================================
// Shift/rotate operations 鈥?CL form uses push/pop rcx to preserve JIT invariant.
// ============================================================================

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

// ============================================================================
// Bit manipulation (bt, bts, btr, btc) 鈥?bit size depends on operand width.
// For 16-bit ops, bit index is also 16-bit; for wider ops, bit index is 64-bit.
// ============================================================================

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

static void EmitMul(Assembler& a, const DecodedInstr& instr) {
    int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
    a.mov(rax, VReg(VCPU_RAX));
    auto op = PickReg(rax, sz);
    if (instr.op_types[0] == 1) {
        a.mov(rdx, VReg(instr.reg_ids[0]));
        auto src = PickReg(rdx, sz);
        a.mul(src);
    } else if (instr.op_types[0] == 2) {
        // mul [mem] 鈥?compute address first, then read and multiply
        // Must save the address to a register before it gets clobbered
        a.push(r8);
        EmitComputeAddress(a, instr);
        a.mov(r8, rdx);
        a.mov(rdx, MemPtr(r8, sz, instr.segment));
        auto src = PickReg(rdx, sz);
        a.mul(src);
        a.pop(r8);
    }
    a.mov(VReg(VCPU_RAX), rax);
    a.mov(VReg(VCPU_RDX), rdx);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitDiv(Assembler& a, const DecodedInstr& instr) {
    int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
    a.mov(rax, VReg(VCPU_RAX));
    a.mov(rdx, VReg(VCPU_RDX));
    auto op = PickReg(rax, sz);
    if (instr.op_types[0] == 1) {
        a.mov(r8, VReg(instr.reg_ids[0]));
        auto src = PickReg(r8, sz);
        a.div(src);
    } else if (instr.op_types[0] == 2) {
        a.push(r8);
        EmitComputeAddress(a, instr);
        a.mov(r8, rdx);
        auto src = PickReg(r8, sz);
        a.mov(r8, MemPtr(r8, sz, instr.segment));
        a.div(src);
        a.pop(r8);
    }
    a.mov(VReg(VCPU_RAX), rax);
    a.mov(VReg(VCPU_RDX), rdx);
}

static void EmitIdiv(Assembler& a, const DecodedInstr& instr) {
    int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
    a.mov(rax, VReg(VCPU_RAX));
    a.mov(rdx, VReg(VCPU_RDX));
    auto op = PickReg(rax, sz);
    if (instr.op_types[0] == 1) {
        a.mov(r8, VReg(instr.reg_ids[0]));
        auto src = PickReg(r8, sz);
        a.idiv(src);
    } else if (instr.op_types[0] == 2) {
        a.push(r8);
        EmitComputeAddress(a, instr);
        a.mov(r8, rdx);
        auto src = PickReg(r8, sz);
        a.mov(r8, MemPtr(r8, sz, instr.segment));
        a.idiv(src);
        a.pop(r8);
    }
    a.mov(VReg(VCPU_RAX), rax);
    a.mov(VReg(VCPU_RDX), rdx);
}

static void EmitImulSingle(Assembler& a, const DecodedInstr& instr) {
    int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
    a.mov(rax, VReg(VCPU_RAX));
    auto op = PickReg(rax, sz);
    if (instr.op_types[0] == 1) {
        a.mov(rdx, VReg(instr.reg_ids[0]));
        auto src = PickReg(rdx, sz);
        a.imul(src);
    } else if (instr.op_types[0] == 2) {
        a.push(r8);
        EmitComputeAddress(a, instr);
        a.mov(r8, rdx);
        a.mov(rdx, MemPtr(r8, sz, instr.segment));
        auto src = PickReg(rdx, sz);
        a.imul(src);
        a.pop(r8);
    }
    a.mov(VReg(VCPU_RAX), rax);
    a.mov(VReg(VCPU_RDX), rdx);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitImulRegReg(Assembler& a, int dst_idx, int src_idx, int size) {
    a.mov(rax, VReg(dst_idx));
    auto rd = PickReg(rax, size);
    a.mov(rdx, VReg(src_idx));
    auto rs = PickReg(rdx, size);
    a.imul(rd, rs);
    a.mov(VReg(dst_idx), rax);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitImulRegMem(Assembler& a, int dst_idx, const DecodedInstr& instr) {
    int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
    a.mov(rax, VReg(dst_idx));
    auto rd = PickReg(rax, sz);
    EmitComputeAddress(a, instr);
    a.imul(rd, MemPtr(rdx, sz, instr.segment));
    a.mov(VReg(dst_idx), rax);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitImulRegImm(Assembler& a, int dst_idx, int src_idx, uint64_t imm, int size) {
    a.mov(rax, VReg(src_idx));
    auto rs = PickReg(rax, size);
    a.imul(rax, rs, static_cast<int32_t>(imm));
    a.mov(VReg(dst_idx), rax);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitImulRegMemImm(Assembler& a, int dst_idx, const DecodedInstr& instr) {
    int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
    EmitComputeAddress(a, instr);
    a.mov(rax, MemPtr(rdx, sz, instr.segment));
    auto rs = PickReg(rax, sz);
    a.imul(rax, rs, static_cast<int32_t>(instr.immediates[2]));
    a.mov(VReg(dst_idx), rax);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitCld(Assembler& a) {
    a.mov(rax, ptr(rcx, static_cast<int>(kFlagsOffset)));
    a.and_(rax, ~0x400ULL);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitStd(Assembler& a) {
    a.mov(rax, ptr(rcx, static_cast<int>(kFlagsOffset)));
    a.or_(rax, 0x400ULL);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

// ============================================================================
// String operations (movsb/movsw/movsd/movsq, stosb/stosw/stosd/stosq)
// Support DF-based direction and REP prefix for repeated execution.
// All string handlers use r9 as the REP counter (not RCX, because RCX is the
// VirtualCPU base pointer and must not be clobbered).
// ============================================================================

static void EmitRepMovsb(Assembler& a) {
    a.mov(rdx, VReg(VCPU_RSI));
    a.mov(r8, VReg(VCPU_RDI));
    a.mov(rax, ptr(rcx, static_cast<int>(kFlagsOffset)));
    a.test(rax, 0x400);              // test DF
    Label forward = a.new_label();
    Label done = a.new_label();
    a.jz(forward);
    a.sub(rdx, 1);
    a.sub(r8, 1);
    a.bind(forward);
    a.mov(al, byte_ptr(rdx));
    a.mov(byte_ptr(r8), al);
    a.add(rdx, 1);
    a.add(r8, 1);
    a.bind(done);
    a.mov(VReg(VCPU_RSI), rdx);
    a.mov(VReg(VCPU_RDI), r8);
    a.mov(VReg(VCPU_RAX), rax);
}

static void EmitRepMovsbN(Assembler& a) {
    Label loop_start = a.new_label();
    Label loop_end = a.new_label();
    a.mov(rdx, VReg(VCPU_RSI));
    a.mov(r8, VReg(VCPU_RDI));
    a.mov(r9, VReg(VCPU_RCX));
    a.mov(rax, ptr(rcx, static_cast<int>(kFlagsOffset)));
    a.test(r9, r9);
    a.jz(loop_end);
    a.test(rax, 0x400);
    Label forward = a.new_label();
    Label backward = a.new_label();
    a.jnz(backward);
    a.bind(forward);
    a.bind(loop_start);
    a.mov(al, byte_ptr(rdx));
    a.mov(byte_ptr(r8), al);
    a.add(rdx, 1);
    a.add(r8, 1);
    a.sub(r9, 1);
    a.jnz(loop_start);
    a.jmp(loop_end);
    a.bind(backward);
    a.bind(loop_start);
    a.sub(rdx, 1);
    a.sub(r8, 1);
    a.mov(al, byte_ptr(rdx));
    a.mov(byte_ptr(r8), al);
    a.sub(r9, 1);
    a.jnz(loop_start);
    a.bind(loop_end);
    a.mov(VReg(VCPU_RSI), rdx);
    a.mov(VReg(VCPU_RDI), r8);
    a.mov(VReg(VCPU_RCX), r9);
    a.mov(VReg(VCPU_RAX), rax);
}

static void EmitRepMovsw(Assembler& a) {
    Label loop_start = a.new_label();
    Label loop_end = a.new_label();
    a.mov(rdx, VReg(VCPU_RSI));
    a.mov(r8, VReg(VCPU_RDI));
    a.mov(r9, VReg(VCPU_RCX));
    a.mov(rax, ptr(rcx, static_cast<int>(kFlagsOffset)));
    a.test(r9, r9);
    a.jz(loop_end);
    a.test(rax, 0x400);
    Label forward = a.new_label();
    Label backward = a.new_label();
    a.jnz(backward);
    a.bind(forward);
    a.bind(loop_start);
    a.mov(ax, word_ptr(rdx));
    a.mov(word_ptr(r8), ax);
    a.add(rdx, 2);
    a.add(r8, 2);
    a.sub(r9, 1);
    a.jnz(loop_start);
    a.jmp(loop_end);
    a.bind(backward);
    a.bind(loop_start);
    a.sub(rdx, 2);
    a.sub(r8, 2);
    a.mov(ax, word_ptr(rdx));
    a.mov(word_ptr(r8), ax);
    a.sub(r9, 1);
    a.jnz(loop_start);
    a.bind(loop_end);
    a.mov(VReg(VCPU_RSI), rdx);
    a.mov(VReg(VCPU_RDI), r8);
    a.mov(VReg(VCPU_RCX), r9);
    a.mov(VReg(VCPU_RAX), rax);
}

static void EmitRepMovsd(Assembler& a) {
    Label loop_start = a.new_label();
    Label loop_end = a.new_label();
    a.mov(rdx, VReg(VCPU_RSI));
    a.mov(r8, VReg(VCPU_RDI));
    a.mov(r9, VReg(VCPU_RCX));
    a.mov(rax, ptr(rcx, static_cast<int>(kFlagsOffset)));
    a.test(r9, r9);
    a.jz(loop_end);
    a.test(rax, 0x400);
    Label forward = a.new_label();
    Label backward = a.new_label();
    a.jnz(backward);
    a.bind(forward);
    a.bind(loop_start);
    a.mov(eax, dword_ptr(rdx));
    a.mov(dword_ptr(r8), eax);
    a.add(rdx, 4);
    a.add(r8, 4);
    a.sub(r9, 1);
    a.jnz(loop_start);
    a.jmp(loop_end);
    a.bind(backward);
    a.bind(loop_start);
    a.sub(rdx, 4);
    a.sub(r8, 4);
    a.mov(eax, dword_ptr(rdx));
    a.mov(dword_ptr(r8), eax);
    a.sub(r9, 1);
    a.jnz(loop_start);
    a.bind(loop_end);
    a.mov(VReg(VCPU_RSI), rdx);
    a.mov(VReg(VCPU_RDI), r8);
    a.mov(VReg(VCPU_RCX), r9);
    a.mov(VReg(VCPU_RAX), rax);
}

static void EmitRepMovsq(Assembler& a) {
    Label loop_start = a.new_label();
    Label loop_end = a.new_label();
    a.mov(rdx, VReg(VCPU_RSI));
    a.mov(r8, VReg(VCPU_RDI));
    a.mov(r9, VReg(VCPU_RCX));
    a.mov(rax, ptr(rcx, static_cast<int>(kFlagsOffset)));
    a.test(r9, r9);
    a.jz(loop_end);
    a.test(rax, 0x400);
    Label forward = a.new_label();
    Label backward = a.new_label();
    a.jnz(backward);
    a.bind(forward);
    a.bind(loop_start);
    a.mov(rax, qword_ptr(rdx));
    a.mov(qword_ptr(r8), rax);
    a.add(rdx, 8);
    a.add(r8, 8);
    a.sub(r9, 1);
    a.jnz(loop_start);
    a.jmp(loop_end);
    a.bind(backward);
    a.bind(loop_start);
    a.sub(rdx, 8);
    a.sub(r8, 8);
    a.mov(rax, qword_ptr(rdx));
    a.mov(qword_ptr(r8), rax);
    a.sub(r9, 1);
    a.jnz(loop_start);
    a.bind(loop_end);
    a.mov(VReg(VCPU_RSI), rdx);
    a.mov(VReg(VCPU_RDI), r8);
    a.mov(VReg(VCPU_RCX), r9);
    a.mov(VReg(VCPU_RAX), rax);
}

// ============================================================================
// Conditional move (cmovcc) and conditional set (setcc) 鈥?all 16 conditions.
// Condition codes share the same logic as Jcc in EmitJcc.
// cmov evaluates the condition from virtual flags and conditionally moves src鈫抎st.
// set evaluates the condition and writes 0 or 1 to the destination register.
// ============================================================================

enum CcOp { kCcO, kCcNO, kCcB, kCcAE, kCcE, kCcNE, kCcBE, kCcA,
            kCcS, kCcNS, kCcP, kCcNP, kCcL, kCcGE, kCcLE, kCcG };

static int GetCcCondition(const std::string& mnemonic) {
    if (mnemonic == "cmovo" || mnemonic == "seto")     return kCcO;
    if (mnemonic == "cmovno" || mnemonic == "setno")   return kCcNO;
    if (mnemonic == "cmovb" || mnemonic == "cmovc" || mnemonic == "cmovnae") return kCcB;
    if (mnemonic == "setb" || mnemonic == "setc" || mnemonic == "setnae")    return kCcB;
    if (mnemonic == "cmovae" || mnemonic == "cmovnb" || mnemonic == "cmovnc") return kCcAE;
    if (mnemonic == "setae" || mnemonic == "setnb" || mnemonic == "setnc")    return kCcAE;
    if (mnemonic == "cmove" || mnemonic == "cmovz")   return kCcE;
    if (mnemonic == "sete" || mnemonic == "setz")     return kCcE;
    if (mnemonic == "cmovne" || mnemonic == "cmovnz") return kCcNE;
    if (mnemonic == "setne" || mnemonic == "setnz")   return kCcNE;
    if (mnemonic == "cmovbe" || mnemonic == "cmovna") return kCcBE;
    if (mnemonic == "setbe" || mnemonic == "setna")   return kCcBE;
    if (mnemonic == "cmova" || mnemonic == "cmovnbe") return kCcA;
    if (mnemonic == "seta" || mnemonic == "setnbe")   return kCcA;
    if (mnemonic == "cmovs")  return kCcS;
    if (mnemonic == "sets")   return kCcS;
    if (mnemonic == "cmovns") return kCcNS;
    if (mnemonic == "setns")  return kCcNS;
    if (mnemonic == "cmovp" || mnemonic == "cmovpe")  return kCcP;
    if (mnemonic == "setp" || mnemonic == "setpe")    return kCcP;
    if (mnemonic == "cmovnp" || mnemonic == "cmovpo") return kCcNP;
    if (mnemonic == "setnp" || mnemonic == "setpo")   return kCcNP;
    if (mnemonic == "cmovl" || mnemonic == "cmovnge") return kCcL;
    if (mnemonic == "setl" || mnemonic == "setnge")   return kCcL;
    if (mnemonic == "cmovge" || mnemonic == "cmovnl") return kCcGE;
    if (mnemonic == "setge" || mnemonic == "setnl")   return kCcGE;
    if (mnemonic == "cmovle" || mnemonic == "cmovng") return kCcLE;
    if (mnemonic == "setle" || mnemonic == "setng")   return kCcLE;
    if (mnemonic == "cmovg" || mnemonic == "cmovnle") return kCcG;
    if (mnemonic == "setg" || mnemonic == "setnle")   return kCcG;
    return -1;
}

static void EmitTestCc(Assembler& a, int cc, Label& dest) {
    // rdx contains flags value
    switch (cc) {
        case kCcO:  a.test(rdx, 0x800); a.jnz(dest); break;
        case kCcNO: a.test(rdx, 0x800); a.jz(dest);  break;
        case kCcB:  a.test(rdx, 0x001); a.jnz(dest); break;
        case kCcAE: a.test(rdx, 0x001); a.jz(dest);  break;
        case kCcE:  a.test(rdx, 0x040); a.jnz(dest); break;
        case kCcNE: a.test(rdx, 0x040); a.jz(dest);  break;
        case kCcBE: a.test(rdx, 0x041); a.jnz(dest); break;
        case kCcA:  a.test(rdx, 0x041); a.jz(dest);  break;
        case kCcS:  a.test(rdx, 0x080); a.jnz(dest); break;
        case kCcNS: a.test(rdx, 0x080); a.jz(dest);  break;
        case kCcP:  a.test(rdx, 0x004); a.jnz(dest); break;
        case kCcNP: a.test(rdx, 0x004); a.jz(dest);  break;
        case kCcL:
            a.mov(rax, rdx);
            a.shr(rdx, 4);
            a.xor_(rax, rdx);
            a.test(rax, 0x080);
            a.jnz(dest);
            break;
        case kCcGE:
            a.mov(rax, rdx);
            a.shr(rdx, 4);
            a.xor_(rax, rdx);
            a.test(rax, 0x080);
            a.jz(dest);
            break;
        case kCcLE:
            a.mov(rax, rdx);
            a.shr(rax, 4);
            a.xor_(rax, rdx);
            a.test(rax, 0x080);
            a.jnz(dest);
            a.test(rdx, 0x040);
            a.jnz(dest);
            break;
        case kCcG:
        {
            Label jg_not = a.new_label();
            a.mov(rax, rdx);
            a.shr(rax, 4);
            a.xor_(rax, rdx);
            a.test(rax, 0x080);
            a.jnz(jg_not);
            a.test(rdx, 0x040);
            a.jnz(jg_not);
            a.jmp(dest);
            a.bind(jg_not);
            break;
        }
    }
}

static void EmitCmova(Assembler& a, int cc, int dst_idx, int src_idx, int size) {
    a.mov(rax, VReg(dst_idx));
    auto rd = PickReg(rax, size);
    a.mov(r9, VReg(src_idx));
    auto rs = PickReg(r9, size);
    Label do_move = a.new_label();
    Label done = a.new_label();
    a.mov(r8, ptr(rcx, static_cast<int>(kFlagsOffset)));
    a.mov(rdx, r8);
    EmitTestCc(a, cc, do_move);
    a.jmp(done);
    a.bind(do_move);
    a.mov(rd, rs);
    a.bind(done);
    a.mov(VReg(dst_idx), rax);
}

static void EmitSetcc(Assembler& a, int cc, int dst_idx) {
    Label set_true = a.new_label();
    Label done = a.new_label();
    a.mov(rdx, ptr(rcx, static_cast<int>(kFlagsOffset)));
    EmitTestCc(a, cc, set_true);
    a.mov(rax, VReg(dst_idx));
    auto rd = PickReg(rax, 1);
    a.xor_(rd.r8(), rd.r8());
    a.mov(VReg(dst_idx), rax);
    a.jmp(done);
    a.bind(set_true);
    a.mov(rax, VReg(dst_idx));
    auto rd2 = PickReg(rax, 1);
    a.mov(rd2, 1);
    a.mov(VReg(dst_idx), rax);
    a.bind(done);
}

// ============================================================================
// Double-precision shift (shld/shrd) 鈥?each has imm8 and CL forms.
// Manual implementation using shl+shr+or (or shr+shl+or for shrd) to avoid
// AsmJit compatibility issues with the native shld/shrd for 16-bit operands.
// ============================================================================

static void EmitShldImm(Assembler& a, int dst_idx, int src_idx, uint8_t imm, int size) {
    int bits = size * 8;
    a.mov(rax, VReg(dst_idx));
    a.mov(rdx, VReg(src_idx));
    auto rd = PickReg(rax, size);
    auto rs = PickReg(rdx, size);
    if (imm >= bits) {
        a.xor_(rd.r8(), rd.r8());
        a.mov(VReg(dst_idx), rax);
    } else if (imm != 0) {
        a.push(rcx);
        a.mov(cl, imm);
        a.shl(rd, cl);
        a.mov(cl, static_cast<uint8_t>(bits - imm));
        a.shr(rs, cl);
        a.or_(rd, rs);
        a.pop(rcx);
    }
    a.pushfq(); a.pop(r9);
    a.mov(VReg(dst_idx), rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), r9);
}

static void EmitShldCl(Assembler& a, int dst_idx, int src_idx, int size) {
    int bits = size * 8;
    a.mov(rax, VReg(dst_idx));
    a.mov(rdx, VReg(src_idx));
    auto rd = PickReg(rax, size);
    auto rs = PickReg(rdx, size);
    a.push(rcx);
    a.mov(cl, byte_ptr(rcx, VCPU_RCX * 8));
    a.shl(rd, cl);
    a.mov(r8b, static_cast<uint8_t>(bits));
    a.sub(r8b, cl);
    a.mov(cl, r8b);
    a.shr(rs, cl);
    a.or_(rd, rs);
    a.pop(rcx);
    a.mov(VReg(dst_idx), rax);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitShrdImm(Assembler& a, int dst_idx, int src_idx, uint8_t imm, int size) {
    int bits = size * 8;
    a.mov(rax, VReg(dst_idx));
    a.mov(rdx, VReg(src_idx));
    auto rd = PickReg(rax, size);
    auto rs = PickReg(rdx, size);
    if (imm >= bits) {
        a.xor_(rd.r8(), rd.r8());
        a.mov(VReg(dst_idx), rax);
    } else if (imm != 0) {
        a.push(rcx);
        a.mov(cl, imm);
        a.shr(rd, cl);
        a.mov(cl, static_cast<uint8_t>(bits - imm));
        a.shl(rs, cl);
        a.or_(rd, rs);
        a.pop(rcx);
        a.mov(VReg(dst_idx), rax);
    }
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitShrdCl(Assembler& a, int dst_idx, int src_idx, int size) {
    int bits = size * 8;
    a.mov(rax, VReg(dst_idx));
    a.mov(rdx, VReg(src_idx));
    auto rd = PickReg(rax, size);
    auto rs = PickReg(rdx, size);
    a.push(rcx);
    a.mov(cl, byte_ptr(rcx, VCPU_RCX * 8));
    a.shr(rd, cl);
    a.mov(r8b, static_cast<uint8_t>(bits));
    a.sub(r8b, cl);
    a.mov(cl, r8b);
    a.shl(rs, cl);
    a.or_(rd, rs);
    a.pop(rcx);
    a.mov(VReg(dst_idx), rax);
    a.pushfq(); a.pop(rax);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

// ============================================================================
// Sign-extension: cbw (AL鈫扐X), cwde (AX鈫扙AX), cdqe (EAX鈫扲AX)
// These are split from the cqo/cdq/cwd family because they modify only RAX
// (no RDX involvement) and the result is in RAX.
// ============================================================================

static void EmitCbwCwdeCdqe(Assembler& a, int size) {
    a.mov(rax, VReg(VCPU_RAX));
    if (size == 2) {
        // cbw: sign-extend AL 鈫?AX
        a.cbw();
    } else if (size == 4) {
        // cwde: sign-extend AX 鈫?EAX
        a.cwde();
    } else {
        // cdqe: sign-extend EAX 鈫?RAX
        a.cdqe();
    }
    a.mov(VReg(VCPU_RAX), rax);
}

static void EmitLahf(Assembler& a) {
    a.mov(rdx, ptr(rcx, static_cast<int>(kFlagsOffset)));
    a.mov(rax, VReg(VCPU_RAX));
    a.and_(rax, ~0xFF00ULL);    // clear AH
    a.or_(rax, 0x0200);          // bit 9 (AH bit 1) always 1

    a.mov(r9, rdx); a.and_(r9, 0x01); a.shl(r9, 8); a.or_(rax, r9);  // CF 鈫?bit 8
    a.mov(r9, rdx); a.and_(r9, 0x04); a.shl(r9, 8); a.or_(rax, r9);  // PF 鈫?bit 10
    a.mov(r9, rdx); a.and_(r9, 0x10); a.shl(r9, 8); a.or_(rax, r9);  // AF 鈫?bit 12
    a.mov(r9, rdx); a.and_(r9, 0x40); a.shl(r9, 8); a.or_(rax, r9);  // ZF 鈫?bit 14
    a.mov(r9, rdx); a.and_(r9, 0x80); a.shl(r9, 8); a.or_(rax, r9);  // SF 鈫?bit 15

    a.mov(VReg(VCPU_RAX), rax);
}

// cpuid: query CPU features. Loads EAX/ECX from VirtualCPU, executes native
// CPUID on the host, and stores EAX/EBX/ECX/EDX results back to VirtualCPU.
// RCX (VirtualCPU*) is saved/restored because cpuid clobbers ecx (and rbx, rdx).
static void EmitCpuid(Assembler& a) {
    a.push(rcx);   // save VirtualCPU*
    a.mov(eax, dword_ptr(rcx, VCPU_RAX * 8));
    a.mov(ecx, dword_ptr(rcx, VCPU_RCX * 8));
    a.cpuid();     // clobbers eax, ebx, ecx, edx
    a.mov(r8d, ecx);   // save cpuid ecx result before popping rcx
    a.pop(rcx);         // restore VirtualCPU*
    a.mov(dword_ptr(rcx, VCPU_RAX * 8), eax);
    a.mov(dword_ptr(rcx, VCPU_RBX * 8), ebx);
    a.mov(dword_ptr(rcx, VCPU_RCX * 8), r8d);
    a.mov(dword_ptr(rcx, VCPU_RDX * 8), edx);
}

// xgetbv: read extended control register XCR[ECX] into EDX:EAX.
// Used by CRT to detect AVX support (reads XCR0).
static void EmitXgetbv(Assembler& a) {
    a.push(rcx);
    a.mov(ecx, dword_ptr(rcx, VCPU_RCX * 8));
    a.xgetbv();       // ECX = XCR index (unchanged by xgetbv)
    a.pop(rcx);
    a.mov(dword_ptr(rcx, VCPU_RAX * 8), eax);
    a.mov(dword_ptr(rcx, VCPU_RDX * 8), edx);
}


// cmpxchg reg, reg: compare RAX with dst; if equal -> dst=src ZF=1
// if not equal -> RAX=dst ZF=0
static void EmitCmpxchgRegReg(Assembler& a, int dst_idx, int src_idx, int size) {
    a.mov(rax, VReg(VCPU_RAX));
    a.mov(rdx, VReg(dst_idx));
    auto rd = PickReg(rdx, size);
    a.cmp(rax, rd);
    Label not_equal = a.new_label();
    Label done = a.new_label();
    a.jne(not_equal);
    a.mov(r9, VReg(src_idx));
    auto rs = PickReg(r9, size);
    a.mov(rd, rs);
    a.mov(VReg(dst_idx), rdx);
    a.pushfq(); a.pop(rax);
    a.jmp(done);
    a.bind(not_equal);
    a.mov(VReg(VCPU_RAX), rdx);
    a.pushfq(); a.pop(rax);
    a.bind(done);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

// cmpxchg [mem], reg: compare RAX with [mem]; if equal -> [mem]=reg ZF=1
// if not equal -> RAX=[mem] ZF=0
static void EmitCmpxchgMemReg(Assembler& a, const DecodedInstr& instr) {
    int src_idx = instr.reg_ids[1];
    int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
    a.mov(rax, VReg(VCPU_RAX));
    EmitComputeAddress(a, instr);
    auto rd = PickReg(rax, sz);
    a.cmp(rd, MemPtr(rdx, sz, instr.segment));
    Label not_equal = a.new_label();
    Label done = a.new_label();
    a.jne(not_equal);
    a.push(r8);
    a.mov(r8, VReg(src_idx));
    a.mov(MemPtr(rdx, sz, instr.segment), r8);
    a.pop(r8);
    a.pushfq(); a.pop(rax);
    a.jmp(done);
    a.bind(not_equal);
    a.mov(rax, MemPtr(rdx, sz, instr.segment));
    a.mov(VReg(VCPU_RAX), rax);
    a.pushfq(); a.pop(rax);
    a.bind(done);
    a.mov(ptr(rcx, static_cast<int>(kFlagsOffset)), rax);
}

static void EmitStosb(Assembler& a, int rep_prefix) {
    a.mov(rdx, VReg(VCPU_RDI));
    a.mov(r8, ptr(rcx, static_cast<int>(kFlagsOffset)));
    a.mov(al, byte_ptr(rcx, VCPU_RAX * 8));
    if (rep_prefix == 1) {
        a.mov(r9, VReg(VCPU_RCX));
        Label loop_start = a.new_label();
        Label loop_end = a.new_label();
        a.test(r9, r9);
        a.jz(loop_end);
        a.test(r8, 0x400);
        Label fwd = a.new_label();
        Label bwd = a.new_label();
        a.jnz(bwd);
        a.bind(fwd);
        a.bind(loop_start);
        a.mov(byte_ptr(rdx), al);
        a.add(rdx, 1);
        a.sub(r9, 1);
        a.jnz(loop_start);
        a.jmp(loop_end);
        a.bind(bwd);
        a.bind(loop_start);
        a.sub(rdx, 1);
        a.mov(byte_ptr(rdx), al);
        a.sub(r9, 1);
        a.jnz(loop_start);
        a.bind(loop_end);
        a.mov(VReg(VCPU_RDI), rdx);
        a.mov(VReg(VCPU_RCX), r9);
    } else {
        a.test(r8, 0x400);
        Label fwd = a.new_label();
        a.jz(fwd);
        a.sub(rdx, 1);
        a.mov(byte_ptr(rdx), al);
        a.jmp(a.new_label());
        a.bind(fwd);
        a.mov(byte_ptr(rdx), al);
        a.add(rdx, 1);
        a.bind(a.new_label());
        a.mov(VReg(VCPU_RDI), rdx);
    }
}

static void EmitStosw(Assembler& a, int rep_prefix) {
    a.mov(rdx, VReg(VCPU_RDI));
    a.mov(r8, ptr(rcx, static_cast<int>(kFlagsOffset)));
    a.mov(ax, word_ptr(rcx, VCPU_RAX * 8));
    if (rep_prefix == 1) {
        a.mov(r9, VReg(VCPU_RCX));
        Label loop_start = a.new_label();
        Label loop_end = a.new_label();
        a.test(r9, r9);
        a.jz(loop_end);
        a.test(r8, 0x400);
        Label fwd = a.new_label();
        Label bwd = a.new_label();
        a.jnz(bwd);
        a.bind(fwd);
        a.bind(loop_start);
        a.mov(word_ptr(rdx), ax);
        a.add(rdx, 2);
        a.sub(r9, 1);
        a.jnz(loop_start);
        a.jmp(loop_end);
        a.bind(bwd);
        a.bind(loop_start);
        a.sub(rdx, 2);
        a.mov(word_ptr(rdx), ax);
        a.sub(r9, 1);
        a.jnz(loop_start);
        a.bind(loop_end);
        a.mov(VReg(VCPU_RDI), rdx);
        a.mov(VReg(VCPU_RCX), r9);
    } else {
        a.test(r8, 0x400);
        Label fwd = a.new_label();
        a.jz(fwd);
        a.sub(rdx, 2);
        a.mov(word_ptr(rdx), ax);
        a.jmp(a.new_label());
        a.bind(fwd);
        a.mov(word_ptr(rdx), ax);
        a.add(rdx, 2);
        a.bind(a.new_label());
        a.mov(VReg(VCPU_RDI), rdx);
    }
}

static void EmitStosd(Assembler& a, int rep_prefix) {
    a.mov(rdx, VReg(VCPU_RDI));
    a.mov(r8, ptr(rcx, static_cast<int>(kFlagsOffset)));
    a.mov(eax, dword_ptr(rcx, VCPU_RAX * 8));
    if (rep_prefix == 1) {
        a.mov(r9, VReg(VCPU_RCX));
        Label loop_start = a.new_label();
        Label loop_end = a.new_label();
        a.test(r9, r9);
        a.jz(loop_end);
        a.test(r8, 0x400);
        Label fwd = a.new_label();
        Label bwd = a.new_label();
        a.jnz(bwd);
        a.bind(fwd);
        a.bind(loop_start);
        a.mov(dword_ptr(rdx), eax);
        a.add(rdx, 4);
        a.sub(r9, 1);
        a.jnz(loop_start);
        a.jmp(loop_end);
        a.bind(bwd);
        a.bind(loop_start);
        a.sub(rdx, 4);
        a.mov(dword_ptr(rdx), eax);
        a.sub(r9, 1);
        a.jnz(loop_start);
        a.bind(loop_end);
        a.mov(VReg(VCPU_RDI), rdx);
        a.mov(VReg(VCPU_RCX), r9);
    } else {
        a.test(r8, 0x400);
        Label fwd = a.new_label();
        a.jz(fwd);
        a.sub(rdx, 4);
        a.mov(dword_ptr(rdx), eax);
        a.jmp(a.new_label());
        a.bind(fwd);
        a.mov(dword_ptr(rdx), eax);
        a.add(rdx, 4);
        a.bind(a.new_label());
        a.mov(VReg(VCPU_RDI), rdx);
    }
}

static void EmitStosq(Assembler& a, int rep_prefix) {
    a.mov(rdx, VReg(VCPU_RDI));
    a.mov(rax, qword_ptr(rcx, VCPU_RAX * 8));
    a.mov(r8, ptr(rcx, static_cast<int>(kFlagsOffset)));
    if (rep_prefix == 1) {
        a.mov(r9, VReg(VCPU_RCX));
        Label loop_start = a.new_label();
        Label loop_end = a.new_label();
        a.test(r9, r9);
        a.jz(loop_end);
        a.test(r8, 0x400);
        Label fwd = a.new_label();
        Label bwd = a.new_label();
        a.jnz(bwd);
        a.bind(fwd);
        a.bind(loop_start);
        a.mov(qword_ptr(rdx), rax);
        a.add(rdx, 8);
        a.sub(r9, 1);
        a.jnz(loop_start);
        a.jmp(loop_end);
        a.bind(bwd);
        a.bind(loop_start);
        a.sub(rdx, 8);
        a.mov(qword_ptr(rdx), rax);
        a.sub(r9, 1);
        a.jnz(loop_start);
        a.bind(loop_end);
        a.mov(VReg(VCPU_RDI), rdx);
        a.mov(VReg(VCPU_RCX), r9);
    } else {
        a.test(r8, 0x400);
        Label fwd = a.new_label();
        a.jz(fwd);
        a.sub(rdx, 8);
        a.mov(qword_ptr(rdx), rax);
        a.jmp(a.new_label());
        a.bind(fwd);
        a.mov(qword_ptr(rdx), rax);
        a.add(rdx, 8);
        a.bind(a.new_label());
        a.mov(VReg(VCPU_RDI), rdx);
    }
    a.mov(VReg(VCPU_RAX), rax);
}

static void EmitRetf(Assembler& a) {
    a.mov(rdx, VReg(VCPU_RSP));
    a.mov(rax, qword_ptr(rdx));       // pop RIP
    a.add(rdx, 16);                    // skip CS (8 bytes)
    a.mov(VReg(VCPU_RSP), rdx);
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
            a.jnz(jg_not_taken);       // SF鈮燨F 鈫?not taken
            a.test(rdx, 0x040);
            a.jnz(jg_not_taken);       // ZF=1 鈫?not taken
            a.jmp(taken_label);        // SF=OF AND ZF=0 鈫?taken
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

// ============================================================================
// JIT constructors and the main Compile() dispatch loop.
// ============================================================================

JITCompiler::JITCompiler()
    : rt_(new JitRuntime()), compiled_count_(0) {}

JITCompiler::~JITCompiler() {
    delete static_cast<JitRuntime*>(rt_);
}

// Compile a basic block into a native tracelet function.
// tracing=true: each instruction is followed by an EmitTraceCall.
// tracing=false: no trace calls 鈥?zero-overhead execution.
// Returns the compiled function pointer, or nullptr on failure.
TraceletFunc JITCompiler::Compile(const std::vector<DecodedInstr>& block, uint64_t next_rip,
                                   const char* const* text_ptrs, bool tracing) {
    auto* rt = static_cast<JitRuntime*>(rt_);

    CodeHolder code;
    code.init(rt->environment());
    x86::Assembler a(&code);

    // Forward loop: emit handlers for all non-branch instructions.
    // Branch instructions at the end of the block are handled below.
    for (size_t i = 0; i < block.size(); i++) {
        const auto& instr = block[i];
        if (instr.is_branch || instr.is_call || instr.is_ret) {
            continue;
        }

        if (instr.mnemonic == "mov") {
            if (instr.op_count >= 2) {
                int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
                if (instr.op_types[1] == 4 && instr.op_types[0] == 1) {
                    EmitMovImmToReg(a, instr.reg_ids[0], instr.immediates[1], sz);
                } else if (instr.op_types[1] == 1 && instr.op_types[0] == 1) {
                    EmitMovRegReg(a, instr.reg_ids[0], instr.reg_ids[1], sz);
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
                    EmitAddRegMem(a, instr.reg_ids[0], instr, sz);
                } else if (instr.op_types[0] == 2 && instr.op_types[1] == 1) {
                    EmitAddMemReg(a, instr.reg_ids[1], instr, sz);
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
                    EmitSubRegMem(a, instr.reg_ids[0], instr, sz);
                } else if (instr.op_types[0] == 2 && instr.op_types[1] == 1) {
                    EmitSubMemReg(a, instr.reg_ids[1], instr, sz);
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
                    EmitXorRegMem(a, instr.reg_ids[0], instr, sz);
                } else if (instr.op_types[0] == 2 && instr.op_types[1] == 1) {
                    EmitXorMemReg(a, instr.reg_ids[1], instr, sz);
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
                    EmitAndRegMem(a, instr.reg_ids[0], instr, sz);
                } else if (instr.op_types[0] == 2 && instr.op_types[1] == 1) {
                    EmitAndMemReg(a, instr.reg_ids[1], instr, sz);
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
                    EmitOrRegMem(a, instr.reg_ids[0], instr, sz);
                } else if (instr.op_types[0] == 2 && instr.op_types[1] == 1) {
                    EmitOrMemReg(a, instr.reg_ids[1], instr, sz);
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
                    EmitCmpRegMem(a, instr.reg_ids[0], instr, sz);
                } else if (instr.op_types[0] == 2 && instr.op_types[1] == 1) {
                    EmitCmpMemReg(a, instr.reg_ids[1], instr, sz);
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
                    EmitTestRegMem(a, instr.reg_ids[0], instr, sz);
                } else if (instr.op_types[0] == 2 && instr.op_types[1] == 1) {
                    EmitTestMemReg(a, instr.reg_ids[1], instr, sz);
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
            int sz = 8;
            if (instr.mnemonic == "cdq") sz = 4;
            else if (instr.mnemonic == "cwd") sz = 2;
            EmitCwd(a, sz);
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
        } else if (instr.mnemonic == "shl" || instr.mnemonic == "sal") {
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
        } else if (instr.mnemonic == "cmpxchg") {
            if (instr.has_lock) a.lock();
            if (instr.op_count >= 2 && instr.op_types[0] == 1 && instr.op_types[1] == 1) {
                int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
                EmitCmpxchgRegReg(a, instr.reg_ids[0], instr.reg_ids[1], sz);
            } else if (instr.op_count >= 2 && instr.op_types[0] == 2 && instr.op_types[1] == 1) {
                EmitCmpxchgMemReg(a, instr);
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
        } else if (instr.mnemonic == "mul") {
            if (instr.op_count >= 1) {
                EmitMul(a, instr);
            }
        } else if (instr.mnemonic == "imul") {
            if (instr.op_count == 1) {
                EmitImulSingle(a, instr);
            } else if (instr.op_count == 2 && instr.op_types[0] == 1) {
                if (instr.op_types[1] == 1) {
                    int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
                    EmitImulRegReg(a, instr.reg_ids[0], instr.reg_ids[1], sz);
                } else if (instr.op_types[1] == 2) {
                    EmitImulRegMem(a, instr.reg_ids[0], instr);
                }
            } else if (instr.op_count == 3 && instr.op_types[0] == 1 &&
                       instr.op_types[2] == 4) {
                int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
                if (instr.op_types[1] == 1) {
                    EmitImulRegImm(a, instr.reg_ids[0], instr.reg_ids[1],
                                   instr.immediates[2], sz);
                } else if (instr.op_types[1] == 2) {
                    EmitImulRegMemImm(a, instr.reg_ids[0], instr);
                }
            }
        } else if (instr.mnemonic == "div") {
            if (instr.op_count >= 1) {
                EmitDiv(a, instr);
            }
        } else if (instr.mnemonic == "idiv") {
            if (instr.op_count >= 1) {
                EmitIdiv(a, instr);
            }
        } else if (instr.mnemonic == "cld") {
            EmitCld(a);
        } else if (instr.mnemonic == "std") {
            EmitStd(a);
        } else if (instr.mnemonic == "movsb") {
            if (instr.rep_prefix == 1) EmitRepMovsbN(a);
            else EmitRepMovsb(a);
        } else if (instr.mnemonic == "movsw") {
            if (instr.rep_prefix == 1) EmitRepMovsw(a);
        } else if (instr.mnemonic == "movsd") {
            if (instr.rep_prefix == 1) EmitRepMovsd(a);
        } else if (instr.mnemonic == "movsq") {
            if (instr.rep_prefix == 1) EmitRepMovsq(a);
        } else if (instr.mnemonic.compare(0, 4, "cmov") == 0) {
            int cc = GetCcCondition(instr.mnemonic);
            if (cc >= 0 && instr.op_count >= 2 && instr.op_types[0] == 1 && instr.op_types[1] == 1) {
                int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
                EmitCmova(a, cc, instr.reg_ids[0], instr.reg_ids[1], sz);
            }
        } else if (instr.mnemonic.compare(0, 3, "set") == 0) {
            int cc = GetCcCondition(instr.mnemonic);
            if (cc >= 0 && instr.op_count >= 1 && instr.op_types[0] == 1) {
                EmitSetcc(a, cc, instr.reg_ids[0]);
            }
        } else if (instr.mnemonic == "shld") {
            if (instr.op_count >= 3 && instr.op_types[0] == 1 && instr.op_types[1] == 1) {
                int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
                if (instr.op_types[2] == 4)
                    EmitShldImm(a, instr.reg_ids[0], instr.reg_ids[1],
                                static_cast<uint8_t>(instr.immediates[2]), sz);
                else if (instr.op_types[2] == 1)
                    EmitShldCl(a, instr.reg_ids[0], instr.reg_ids[1], sz);
            }
        } else if (instr.mnemonic == "shrd") {
            if (instr.op_count >= 3 && instr.op_types[0] == 1 && instr.op_types[1] == 1) {
                int sz = instr.op_sizes[0] ? instr.op_sizes[0] : 8;
                if (instr.op_types[2] == 4)
                    EmitShrdImm(a, instr.reg_ids[0], instr.reg_ids[1],
                                static_cast<uint8_t>(instr.immediates[2]), sz);
                else if (instr.op_types[2] == 1)
                    EmitShrdCl(a, instr.reg_ids[0], instr.reg_ids[1], sz);
            }
        } else if (instr.mnemonic == "cbw") {
            EmitCbwCwdeCdqe(a, 2);
        } else if (instr.mnemonic == "cwde") {
            EmitCbwCwdeCdqe(a, 4);
        } else if (instr.mnemonic == "cdqe") {
            EmitCbwCwdeCdqe(a, 8);
        } else if (instr.mnemonic == "lahf") {
            EmitLahf(a);
        } else if (instr.mnemonic == "cpuid") {
            EmitCpuid(a);
        } else if (instr.mnemonic == "xgetbv") {
            EmitXgetbv(a);
        } else if (instr.mnemonic == "stosb") {
            EmitStosb(a, instr.rep_prefix);
        } else if (instr.mnemonic == "stosw") {
            EmitStosw(a, instr.rep_prefix);
        } else if (instr.mnemonic == "stosd") {
            EmitStosd(a, instr.rep_prefix);
        } else if (instr.mnemonic == "stosq") {
            EmitStosq(a, instr.rep_prefix);
        }
        if (tracing) {
            EmitTraceCall(a, instr.addr, text_ptrs ? text_ptrs[i] : instr.text.c_str());
        }
    }

    // Block terminator: handle the last instruction of the basic block.
    // This instruction is a control transfer (jcc, call, ret, jmp).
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
        if (last.mnemonic == "retf")
            EmitRetf(a);
        else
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
