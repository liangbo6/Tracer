// smc_handler.h — Self-Modifying Code support via VirtualMemory page-dirty tracking.
//
// Two SMC detection paths coexist:
//   1. memcmp (primary): used by Execute() and ExecutePE() — compares cached bytes
//      against current code memory. If they differ, invalidates and recompiles.
//   2. Page-dirty (secondary): used by VirtualMemory::Write() — marks 4KB pages
//      as dirty when a code page is written. Execute() checks dirty pages via
//      VirtualMemory::GetDirtyPages() and invalidates affected cache entries.
//
// Both paths are maintained; memcmp is the default for PE tracing.

#pragma once
#include <cstdint>
#include <cstddef>

struct VirtualCPU;
class VirtualMemory;

bool IsCodePageDirty(VirtualMemory* mem, uint64_t addr);
void MarkCodePageForSMC(VirtualMemory* mem, uint64_t addr);
