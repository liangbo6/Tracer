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

struct RipFixup {
    size_t   insn_offset;
    uint8_t  disp_offset;
    uint8_t  disp_size;
    uint64_t original_disp;
};

PatchedBlock CreatePatchedBlock(
    const std::vector<DecodedInstr>& block,
    uint64_t next_rip,
    VirtualCPU* cpu,
    bool tracing,
    const char* const* text_ptrs,
    const uint8_t* raw_code,
    asmjit::JitRuntime* rt);

std::vector<RipFixup> CollectRipFixups(
    const uint8_t* code, size_t size, uint64_t original_rip);

void ApplyRipFixups(uint8_t* copied_code, size_t size, uint64_t orig_base,
                    uint64_t new_base, const std::vector<RipFixup>& fixups);
