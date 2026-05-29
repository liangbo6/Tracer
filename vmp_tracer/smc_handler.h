#pragma once
#include <cstdint>
#include <cstddef>

struct VirtualCPU;
class VirtualMemory;

bool IsCodePageDirty(VirtualMemory* mem, uint64_t addr);
void MarkCodePageForSMC(VirtualMemory* mem, uint64_t addr);
