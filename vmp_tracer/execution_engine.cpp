// execution_engine.cpp — Block cache, SMC detection, and execution loop.
//
// Two execution paths:
//   Execute()   — byte-array code (test suite), memcmp SMC at code+offset
//   ExecutePE() — PE-mapped memory, memcmp SMC, NativeBridge for external calls
//
// Each patched block is called as ((void(*)())exec_mem)() with no arguments.
// The LoadStub inside the block loads VirtualCPU state and switches to simulated RSP.
// The ExitTrampoline saves regs back and returns to the dispatch loop.

#include "execution_engine.h"
#include "jit_compiler.h"
#include "virtual_cpu.h"
#include "virtual_memory.h"
#include "native_bridge.h"
#include "trace_callback.h"
#include "trace_buffer.h"
#include "debug_counters.h"
#include <cstring>
#include <cstdio>
#include <vector>

ExecutionEngine::ExecutionEngine()
    : jit_(new JITCompiler()),
      bridge_(new NativeBridge()), tracing_(false),
      code_base_(0), code_end_(0) {}

ExecutionEngine::~ExecutionEngine() {
    delete jit_;
    delete bridge_;
}

void ExecutionEngine::SetCodeRange(uint64_t base, uint64_t end) {
    code_base_ = base;
    code_end_ = end;
    bridge_->SetCodeRange(base, end);
}

size_t ExecutionEngine::GetCompiledCount() const { return jit_->GetCompiledCount(); }
void ExecutionEngine::SetTracing(bool enabled) { tracing_ = enabled; }

bool ExecutionEngine::Execute(VirtualCPU* cpu, const uint8_t* code, size_t code_size, uint64_t base_addr) {
    uint64_t end = base_addr + code_size;
    code_base_ = base_addr;
    code_end_ = end;
    bridge_->SetCodeRange(base_addr, end);
    std::vector<DecodedInstr> decoded;
    std::vector<const char*> texts;

    while (cpu->rip != 0) {
        if (cpu->rip < base_addr || cpu->rip >= end) {
            if (cpu->rip != 0) bridge_->HandleCall(cpu, cpu->rip);
            continue;
        }

        size_t off = cpu->rip - base_addr;
        if (off >= code_size) return false;

        auto it = cache_.find(cpu->rip);

        if (it == cache_.end()) {
            if (!DecodeBasicBlock(code + off, code_size - off, cpu->rip, decoded)) return false;
            if (decoded.empty()) return false;

            texts.clear();
            texts.reserve(decoded.size());
            for (const auto& di : decoded) texts.push_back(_strdup(di.text.c_str()));

            uint64_t next = decoded.back().addr + decoded.back().length;
            size_t blen = next - cpu->rip;

            void* exec_mem = jit_->Compile(decoded, next, cpu, texts.data(), blen, tracing_, code + off);
            if (!exec_mem) return false;

            ((void(*)())exec_mem)();
            cache_.emplace(cpu->rip,
                CachedBlock(exec_mem, std::vector<uint8_t>(code + off, code + off + blen),
                            decoded, std::move(texts)));
            DBG_INC(blocks_compiled);
            DBG_MAX(peak_cache_size, cache_.size());
        } else {
            const auto& cb = it->second;
            if (off + cb.code_bytes.size() > code_size) { DBG_INC(blocks_evicted); jit_->ReleaseBlock(cb.exec_mem); cache_.erase(it); continue; }
            if (std::memcmp(code + off, cb.code_bytes.data(), cb.code_bytes.size()) != 0) {
                DBG_INC(blocks_evicted); jit_->ReleaseBlock(cb.exec_mem); cache_.erase(it); continue;
            }
            DBG_INC(cache_hits);
            ((void(*)())cb.exec_mem)();
        }
        CheckTraceStart();
        if (g_trace_buffer) g_trace_buffer->TryFlush();
    }
    return true;
}

bool ExecutionEngine::ExecutePE(VirtualCPU* cpu) {
    if (code_base_ == 0 && code_end_ == 0) return false;
    std::vector<DecodedInstr> decoded;
    std::vector<const char*> texts;

    while (cpu->rip != 0) {
        if (cpu->rip < code_base_ || cpu->rip >= code_end_) {
            if (!bridge_->HandleCall(cpu, cpu->rip)) break;
            continue;
        }

        const uint8_t* ptr = reinterpret_cast<const uint8_t*>(cpu->rip);
        size_t max_bytes = code_end_ - cpu->rip;
        if (max_bytes > 4096) max_bytes = 4096;

        auto it = cache_.find(cpu->rip);

        if (it == cache_.end()) {
            if (!DecodeBasicBlock(ptr, max_bytes, cpu->rip, decoded)) return false;
            if (decoded.empty()) return false;

            texts.clear();
            texts.reserve(decoded.size());
            for (const auto& di : decoded) texts.push_back(_strdup(di.text.c_str()));

            uint64_t next = decoded.back().addr + decoded.back().length;
            size_t blen = next - cpu->rip;

            void* exec_mem = jit_->Compile(decoded, next, cpu, texts.data(), blen, tracing_, ptr);
            if (!exec_mem) return false;

            ((void(*)())exec_mem)();  // execute BEFORE caching
            cache_.emplace(cpu->rip,
                CachedBlock(exec_mem, std::vector<uint8_t>(ptr, ptr + blen),
                            decoded, std::move(texts)));
            DBG_INC(blocks_compiled);
            DBG_MAX(peak_cache_size, cache_.size());
        } else {
            const auto& cb = it->second;
            if (cpu->rip + cb.code_bytes.size() > code_end_) { DBG_INC(blocks_evicted); jit_->ReleaseBlock(cb.exec_mem); cache_.erase(it); continue; }
            if (std::memcmp(ptr, cb.code_bytes.data(), cb.code_bytes.size()) != 0) {
                DBG_INC(blocks_evicted); jit_->ReleaseBlock(cb.exec_mem); cache_.erase(it); continue;
            }
            DBG_INC(cache_hits);
            ((void(*)())cb.exec_mem)();
        }
        CheckTraceStart();
        if (g_trace_buffer) g_trace_buffer->TryFlush();
    }

    return true;
}
