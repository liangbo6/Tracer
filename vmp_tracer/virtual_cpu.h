// virtual_cpu.h — Heap-based virtual CPU for JIT-executed x64 instruction simulation.
//
// VirtualCPU is passed in RCX to every JIT-compiled tracelet function.
// The VReg(idx) helper (in jit_compiler.cpp) accesses regs[idx] via
//    qword_ptr(rcx, idx * 8)
// This is the JIT invariant: RCX always points to the live VirtualCPU.
//
// Register enum order follows MS x64 calling convention priority,
// NOT the standard Intel order. Trace output format depends on this order.
// DO NOT reorder the enum values.

#pragma once
#include <cstdint>
#include <cstddef>

class VirtualMemory;

struct VirtualCPU {
    uint64_t regs[16];       // Virtual general-purpose registers (see enum below)
    uint64_t rip;            // Virtual instruction pointer
    uint64_t flags;          // Virtual RFLAGS (native flags read via pushfq)
    uint8_t* stack_base;     // Virtual stack base (VirtualAlloc'd, 1MB default / 16MB for VMP)
    uint64_t stack_size;
    VirtualMemory* mem;      // Optional VirtualMemory for SMC page-dirty tracking
    uint64_t saved_real_rsp; // Saved real RSP before switch to simulated stack (BlockPatcher)
    uint64_t trace_temp_rsp; // Temp for per-insn trace stub's sim RSP save
    uint64_t xmm[6][2];      // XMM0-XMM5 (volatile), 128-bit each stored as two uint64
};

// Register indices in regs[] — MS x64 calling convention order:
//   Returns + first 4 params: RAX, RCX, RDX, R8, R9
//   Stack pointer / frame:    RSP, RBP
//   Callee-saved:             RBX, RSI, RDI
//   Caller-saved:             R10, R11
//   Callee-saved:             R12, R13, R14, R15
enum VirtualCPURegister {
    VCPU_RAX = 0,
    VCPU_RCX = 1,
    VCPU_RDX = 2,
    VCPU_RBX = 3,
    VCPU_RSP = 4,
    VCPU_RBP = 5,
    VCPU_RSI = 6,
    VCPU_RDI = 7,
    VCPU_R8  = 8,
    VCPU_R9  = 9,
    VCPU_R10 = 10,
    VCPU_R11 = 11,
    VCPU_R12 = 12,
    VCPU_R13 = 13,
    VCPU_R14 = 14,
    VCPU_R15 = 15,
};

// Initialize a VirtualCPU with a heap-allocated simulated stack.
// Writes 0 at RSP-8 as a sentinel return address — execution stops when RIP=0.
// Default stack: 1MB. VMP PE tracing: 16MB (16777216 bytes).
void VirtualCPU_Init(VirtualCPU* cpu, uint64_t stack_size = 1024 * 1024);
void VirtualCPU_Cleanup(VirtualCPU* cpu);
