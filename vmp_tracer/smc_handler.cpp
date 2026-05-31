// smc_handler.cpp — Thin wrappers around VirtualMemory's SMC tracking API.

#include "smc_handler.h"
#include "virtual_memory.h"

bool IsCodePageDirty(VirtualMemory* mem, uint64_t addr) {
    if (!mem) return false;
    return mem->IsPageDirty(addr);
}

void MarkCodePageForSMC(VirtualMemory* mem, uint64_t addr) {
    if (!mem) return;
    mem->MarkCodePage(addr);
}
