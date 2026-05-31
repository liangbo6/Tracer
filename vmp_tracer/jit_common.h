// jit_common.h — Shared JIT compiler utilities (inline helpers for code generation).
//
// All JIT handlers operate under the invariant: RCX = VirtualCPU* (never clobbered).
// Register access: VReg(idx) = qword_ptr(rcx, idx * 8)
// Sub-register: PickReg(reg, bytes)  —  ≤1→r8(), ≤2→r16(), ≤4→r32(), else→r64()
// Memory operands: MemPtr(base, bytes) — byte/word/dword/qword_ptr

#pragma once
#include "virtual_cpu.h"
#include "decoder.h"
#include <asmjit/core.h>
#include <asmjit/x86.h>
#include <cstdint>
#include <cstddef>

using namespace asmjit;
using namespace asmjit::x86;

// Offsets into VirtualCPU for rip and flags fields
constexpr size_t kRipOffset   = offsetof(VirtualCPU, rip);
constexpr size_t kFlagsOffset = offsetof(VirtualCPU, flags);

// Access a VirtualCPU register as qword_ptr(rcx, idx * 8).
inline Mem VReg(int idx) {
    return qword_ptr(rcx, static_cast<int>(idx * 8));
}

// Select the correct sub-register width for 8/16/32/64-bit ops.
inline x86::Gp PickReg(const x86::Gp& reg, int bytes) {
    if (bytes <= 1) return reg.r8();
    if (bytes <= 2) return reg.r16();
    if (bytes <= 4) return reg.r32();
    return reg.r64();
}

// Select the correct memory operand size for load/store instructions.
inline Mem MemPtr(const x86::Gp& base, int bytes) {
    if (bytes == 1) return byte_ptr(base);
    if (bytes == 2) return word_ptr(base);
    if (bytes == 4) return dword_ptr(base);
    return qword_ptr(base);
}

// Inject a trace call after each instruction (saves/restores RCX).
void EmitTraceCall(Assembler& a, uint64_t rip, const char* instr_text);

// Compute effective address into RDX: RIP-relative or base + index*scale + disp.
void EmitComputeAddress(Assembler& a, const DecodedInstr& instr);

// Set cpu->rip and return from the tracelet (non-branch block end).
void EmitEndBlock(Assembler& a, uint64_t next_rip);

// No-op placeholder for int3 and unsupported instructions.
void EmitNop(Assembler& a);
