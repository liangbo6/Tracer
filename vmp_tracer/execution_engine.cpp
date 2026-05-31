// execution_engine.cpp — Block cache, SMC detection, and execution loop.
//
// Two execution paths (kept separate for performance — no virtual dispatch in hot loop):
//   Execute()   — byte-array code (test suite), memcmp SMC at code+offset
//   ExecutePE() — PE-mapped memory, memcmp SMC at reinterpret_cast<const uint8_t*>(rip)
//
// Both follow the same pattern per basic block:
//   1. Check rip range → delegate to NativeBridge if outside
//   2. Look up block cache
//   3. Cache miss → DecodeBasicBlock → JITCompiler::Compile → cache insert
//   4. Cache hit  → SMC: memcmp(cached, current) → erase & retry if mismatch
//   5. func(cpu)  → execute the JIT-compiled tracelet
//   6. TryFlush() → flush trace from host context (never inside JIT)
//
// The shared helpers for decode→compile→cache are small enough to inline
// directly rather than factoring out, keeping the hot path branch-free.

#include "execution_engine.h"
#include "jit_compiler.h"
#include "virtual_cpu.h"
#include "virtual_memory.h"
#include "native_bridge.h"
#include "trace_callback.h"
#include "trace_buffer.h"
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

// ---- Execute: byte-array code (test suite) ----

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
            auto* fn = jit_->Compile(decoded, next, texts.data(), tracing_);
            if (!fn) return false;

            size_t blen = decoded.back().addr + decoded.back().length - cpu->rip;
            cache_.emplace(cpu->rip,
                CachedBlock(fn, std::vector<uint8_t>(code + off, code + off + blen),
                            decoded, std::move(texts)));
            fn(cpu);
        } else {
            const auto& cb = it->second;
            if (off + cb.code_bytes.size() > code_size) { cache_.erase(it); continue; }
            if (std::memcmp(code + off, cb.code_bytes.data(), cb.code_bytes.size()) != 0) {
                cache_.erase(it); continue;
            }
            cb.func(cpu);
        }
        CheckTraceStart();
        if (g_trace_buffer) g_trace_buffer->TryFlush();
    }
    return true;
}

// ---- ExecutePE: PE-mapped memory (VMP tracing) ----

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
            auto* fn = jit_->Compile(decoded, next, texts.data(), tracing_);
            if (!fn) {
                if (cpu->rip == 0x1400011b4) printf("[DBG] Compile FAIL at 0x11b4, %zu instrs\n", decoded.size());
                return false;
            }

            size_t blen = decoded.back().addr + decoded.back().length - cpu->rip;
            cache_.emplace(cpu->rip,
                CachedBlock(fn, std::vector<uint8_t>(ptr, ptr + blen),
                            decoded, std::move(texts)));
            fn(cpu);
        } else {
            const auto& cb = it->second;
            if (cpu->rip + cb.code_bytes.size() > code_end_) { cache_.erase(it); continue; }
            if (std::memcmp(ptr, cb.code_bytes.data(), cb.code_bytes.size()) != 0) {
                cache_.erase(it); continue;
            }
            cb.func(cpu);
        }
        CheckTraceStart();
        if (g_trace_buffer) g_trace_buffer->TryFlush();
    }

    return true;
}
