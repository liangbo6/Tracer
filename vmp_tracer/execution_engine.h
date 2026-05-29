#pragma once
#include <cstdint>
#include <cstddef>
#include <unordered_map>
#include <vector>
#include <string>

struct VirtualCPU;
class VirtualMemory;
using TraceletFunc = void (*)(VirtualCPU*);

class JITCompiler;
class LoopSkipper;
class NativeBridge;

#include "decoder.h"

struct CachedBlock {
    TraceletFunc func;
    std::vector<uint8_t> code_bytes;
    std::vector<DecodedInstr> decoded_block;
    CachedBlock() : func(nullptr) {}
    CachedBlock(TraceletFunc f, std::vector<uint8_t> bytes, std::vector<DecodedInstr> block)
        : func(f), code_bytes(std::move(bytes)), decoded_block(std::move(block)) {}
};

class ExecutionEngine {
public:
    ExecutionEngine();
    ~ExecutionEngine();

    bool Execute(VirtualCPU* cpu, const uint8_t* code, size_t code_size, uint64_t base_addr);
    bool ExecutePE(VirtualCPU* cpu);

    void SetLoopThreshold(size_t t);
    size_t GetLoopSkippedCount() const;

    void SetTracing(bool enabled);
    bool IsTracing() const { return tracing_; }

    void SetCodeRange(uint64_t base, uint64_t end);

    size_t GetCacheSize() const { return cache_.size(); }
    size_t GetCompiledCount() const;

private:
    void InvalidateBlocksOnPage(uint64_t page_addr);
    void EmitBlockTraceLine(const VirtualCPU* cpu, const std::vector<DecodedInstr>& block) const;

    JITCompiler* jit_;
    LoopSkipper* skipper_;
    NativeBridge* bridge_;
    std::unordered_map<uint64_t, CachedBlock> cache_;
    bool tracing_;
    uint64_t code_base_;
    uint64_t code_end_;
};
