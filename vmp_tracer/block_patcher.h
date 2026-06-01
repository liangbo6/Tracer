#pragma once
#include <cstdint>
#include <vector>

struct DecodedInstr;
struct VirtualCPU;
#include <asmjit/core.h>

struct PatchedBlock {
    void*  exec_mem;
    size_t total_size;
};

PatchedBlock CreatePatchedBlock(
    const std::vector<DecodedInstr>& block,
    uint64_t next_rip,
    VirtualCPU* cpu,
    bool tracing,
    const char* const* text_ptrs,
    const uint8_t* raw_code,
    asmjit::JitRuntime* rt);
