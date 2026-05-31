// jit_compiler.h — AsmJit-based JIT compiler: x64 basic block → native tracelet.
//
// TraceletFunc = void(*)(VirtualCPU* cpu)
// The compiled function receives the VirtualCPU pointer in RCX.
// Each tracelet emulates one basic block of x64 instructions by operating
// on the VirtualCPU's register array and simulated stack.
//
// Compile() takes a 'tracing' parameter:
//   tracing=true  → EmitTraceCall injected after each instruction (trace mode)
//   tracing=false → no trace calls (zero-overhead execution mode)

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

    // Compile a basic block into a native function.
    // text_ptrs: array of disassembly text pointers (indexed by instruction)
    // tracing: whether to emit trace calls after each instruction
    // Returns nullptr on compilation failure.
    TraceletFunc Compile(const std::vector<DecodedInstr>& block, uint64_t next_rip,
                         const char* const* text_ptrs = nullptr, bool tracing = false);

    size_t GetCompiledCount() const { return compiled_count_; }

private:
    void* rt_;                    // AsmJit::JitRuntime
    size_t compiled_count_;
};
