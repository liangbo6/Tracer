#include "virtual_cpu.h"
#include <cstring>
#include <cstdio>
#include <windows.h>

void VirtualCPU_Init(VirtualCPU* cpu, uint64_t stack_size) {
    std::memset(cpu, 0, sizeof(*cpu));
    cpu->stack_size = stack_size;
    cpu->stack_base = (uint8_t*)VirtualAlloc(nullptr, stack_size,
                       MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!cpu->stack_base) {
        printf("VirtualCPU_Init: VirtualAlloc failed for %llu bytes\n",
               (unsigned long long)stack_size);
        return;
    }
    // Set up RSP at top of stack, write sentinel 0 as return address.
    // Execution stops naturally when a RET pops this 0 into cpu->rip.
    cpu->regs[VCPU_RSP] = reinterpret_cast<uint64_t>(cpu->stack_base) + stack_size;
    cpu->regs[VCPU_RSP] -= 8;
    *reinterpret_cast<uint64_t*>(cpu->regs[VCPU_RSP]) = 0;
    cpu->rip = 0;
    cpu->flags = 0;
}

void VirtualCPU_Cleanup(VirtualCPU* cpu) {
    if (cpu->stack_base) VirtualFree(cpu->stack_base, 0, MEM_RELEASE);
    cpu->stack_base = nullptr;
    cpu->stack_size = 0;
}
