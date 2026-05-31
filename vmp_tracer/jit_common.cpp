// jit_common.cpp — Shared JIT compiler utility implementations.

#include "jit_common.h"
#include "decoder.h"
#include "trace_callback.h"

void EmitTraceCall(Assembler& a, uint64_t rip, const char* instr_text) {
    a.push(rcx);           // save VirtualCPU* (rcx not modified by push)
    a.mov(rdx, rip);       // arg2 = instruction address
    a.mov(r8, reinterpret_cast<uint64_t>(instr_text));  // arg3 = disassembly text
    a.call(reinterpret_cast<uint64_t>(&TraceAfterInstr)); // arg1 = rcx = VirtualCPU*
    a.pop(rcx);            // restore VirtualCPU*
}

void EmitComputeAddress(Assembler& a, const DecodedInstr& instr) {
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

void EmitEndBlock(Assembler& a, uint64_t next_rip) {
    a.mov(rax, next_rip);
    a.mov(ptr(rcx, static_cast<int>(kRipOffset)), rax);
    a.ret();
}

void EmitNop(Assembler& a) {
    a.nop();
}
