#pragma once
#include <cstdint>
#include <unordered_map>

struct VirtualCPU;

class NativeBridge {
public:
    using NativeCallFunc = void (*)(VirtualCPU* cpu);

    NativeBridge();
    ~NativeBridge();

    bool HandleCall(VirtualCPU* cpu, uint64_t target_va);
    void SetCodeRange(uint64_t base, uint64_t end);
    bool IsInCodeRange(uint64_t va) const;

private:
    NativeCallFunc GetOrCreateTrampoline(uint64_t target);
    std::unordered_map<uint64_t, NativeCallFunc> trampolines_;
    void* rt_;
    uint64_t code_base_;
    uint64_t code_end_;
};
