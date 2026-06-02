#include "jit_compiler.h"
#include "block_patcher.h"
#include "decoder.h"
#include "virtual_cpu.h"
#include "debug_counters.h"
#include <asmjit/core.h>

JITCompiler::JITCompiler()
    : rt_(new asmjit::JitRuntime()), compiled_count_(0) {}

JITCompiler::~JITCompiler() {
    delete static_cast<asmjit::JitRuntime*>(rt_);
}

void* JITCompiler::Compile(const std::vector<DecodedInstr>& block, uint64_t next_rip,
                            VirtualCPU* cpu, const char* const* text_ptrs,
                            size_t code_bytes_len, bool tracing, const uint8_t* raw_code) {
    (void)code_bytes_len;
    auto* jrt = static_cast<asmjit::JitRuntime*>(rt_);
    PatchedBlock pb = CreatePatchedBlock(block, next_rip, cpu, tracing, text_ptrs, raw_code, jrt);
    if (!pb.exec_mem) return nullptr;
    compiled_count_++;
    DBG_MAX(peak_jit_compiled, compiled_count_);
    return pb.exec_mem;
}

void JITCompiler::ReleaseBlock(void* exec_mem) {
    auto* jrt = static_cast<asmjit::JitRuntime*>(rt_);
    jrt->release(exec_mem);
}
