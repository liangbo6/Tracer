#pragma once
#include <cstdint>
#include <vector>

struct VirtualCPU;
struct DecodedInstr;

class JITCompiler {
public:
    JITCompiler();
    ~JITCompiler();

    void* Compile(const std::vector<DecodedInstr>& block, uint64_t next_rip,
                  VirtualCPU* cpu, const char* const* text_ptrs,
                  size_t code_bytes_len, bool tracing, const uint8_t* raw_code);

    void ReleaseBlock(void* exec_mem);

    size_t GetCompiledCount() const { return compiled_count_; }

private:
    void* rt_;
    size_t compiled_count_;
};
