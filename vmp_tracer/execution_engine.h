// execution_engine.h — Basic-block cache, SMC detection, and execution loop.
//
// Two execution paths:
//   Execute()  — byte-array code, SMC via memcmp against cached bytes
//   ExecutePE() — PE-mapped memory, SMC via memcmp, NativeBridge for external calls
//
// CachedBlock is MOVE-ONLY (copy deleted). Its text_ptrs are heap-allocated
// by _strdup() and freed in the destructor. Always use std::move().

#pragma once
#include <cstdint>
#include <cstddef>
#include <unordered_map>
#include <vector>
#include <string>
#include <windows.h>

struct VirtualCPU;
class VirtualMemory;
class JITCompiler;
class NativeBridge;

#include "decoder.h"

struct CachedBlock {
    void* exec_mem;                             // PatchedBlock executable memory
    std::vector<uint8_t> code_bytes;            // original bytes for SMC memcmp
    std::vector<DecodedInstr> decoded_block;
    std::vector<const char*> text_ptrs;         // heap copies, freed in ~CachedBlock
    CachedBlock() : exec_mem(nullptr) {}
    CachedBlock(void* mem, std::vector<uint8_t> bytes, std::vector<DecodedInstr> block,
                std::vector<const char*> texts)
        : exec_mem(mem), code_bytes(std::move(bytes)), decoded_block(std::move(block)),
          text_ptrs(std::move(texts)) {}
    CachedBlock(const CachedBlock&) = delete;
    CachedBlock& operator=(const CachedBlock&) = delete;
    CachedBlock(CachedBlock&&) = default;
    CachedBlock& operator=(CachedBlock&&) = default;
    ~CachedBlock() {
        for (auto p : text_ptrs) free(const_cast<char*>(p));
        // NOTE: exec_mem is NOT freed here — managed by JitRuntime or VirtualAlloc elsewhere
    }
};

class ExecutionEngine {
public:
    ExecutionEngine();
    ~ExecutionEngine();

    // Execute byte-array code at base_addr. Uses memcmp SMC detection.
    bool Execute(VirtualCPU* cpu, const uint8_t* code, size_t code_size, uint64_t base_addr);

    // Execute a PE-loaded binary. Uses memcmp SMC + NativeBridge for external calls.
    bool ExecutePE(VirtualCPU* cpu);

    // Enable/disable trace call emission in JIT-compiled code.
    void SetTracing(bool enabled);
    bool IsTracing() const { return tracing_; }

    // Set the code range [base, end) for ExecutePE. Code outside this goes to NativeBridge.
    void SetCodeRange(uint64_t base, uint64_t end);

    size_t GetCacheSize() const { return cache_.size(); }
    size_t GetCompiledCount() const;

private:
    JITCompiler* jit_;
    NativeBridge* bridge_;
    std::unordered_map<uint64_t, CachedBlock> cache_;
    bool tracing_;
    uint64_t code_base_;
    uint64_t code_end_;
};
