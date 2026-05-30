#pragma once
#include <cstdint>
#include <cstddef>

class VirtualMemory;

struct VirtualCPU {
    uint64_t regs[16];
    uint64_t rip;
    uint64_t flags;
    uint8_t* stack_base;
    uint64_t stack_size;
    VirtualMemory* mem;
    uint8_t* shadow_null;   // 64KB buffer for NULL-page remapping
};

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

void VirtualCPU_Init(VirtualCPU* cpu, uint64_t stack_size = 1024 * 1024);
void VirtualCPU_Cleanup(VirtualCPU* cpu);
