#include "virtual_cpu.h"
#include <cstring>

void VirtualCPU_Init(VirtualCPU* cpu, uint64_t stack_size) {
    std::memset(cpu, 0, sizeof(*cpu));
    cpu->stack_size = stack_size;
    cpu->stack_base = new uint8_t[stack_size];
    cpu->regs[VCPU_RSP] = reinterpret_cast<uint64_t>(cpu->stack_base) + stack_size;
    cpu->regs[VCPU_RSP] -= 8;
    *reinterpret_cast<uint64_t*>(cpu->regs[VCPU_RSP]) = 0;
    cpu->rip = 0;
    cpu->flags = 0;
}

void VirtualCPU_Cleanup(VirtualCPU* cpu) {
    delete[] cpu->stack_base;
    cpu->stack_base = nullptr;
    cpu->stack_size = 0;
}
