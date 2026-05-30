#pragma once
#include <cstdint>
#include <vector>

struct VirtualCPU;
struct DecodedInstr;

using TraceletFunc = void (*)(VirtualCPU*);

class JITCompiler {
public:
    JITCompiler();
    ~JITCompiler();

    TraceletFunc Compile(const std::vector<DecodedInstr>& block, uint64_t next_rip,
                         const char* const* text_ptrs = nullptr, bool tracing = false);

    size_t GetCompiledCount() const { return compiled_count_; }

private:
    void* rt_; // asmjit::JitRuntime
    size_t compiled_count_;
};
