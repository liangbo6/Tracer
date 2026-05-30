#include "execution_engine.h"
#include "jit_compiler.h"
#include "virtual_cpu.h"
#include "virtual_memory.h"
#include "loop_skipper.h"
#include "native_bridge.h"
#include "trace_callback.h"
#include <cstring>
#include <cstdio>
#include <vector>
#include <windows.h>

// === VEH handler for VMP obfuscated memory addresses ===
// VMP dispatcher writes to scrambled addresses that don't exist
// in real memory. We VirtualAlloc on-demand to avoid crashes.
static uint64_t g_veh_base = 0;
static uint64_t g_veh_end  = 0;

static LONG WINAPI VMPMemHandler(PEXCEPTION_POINTERS ex) {
    if (ex->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION)
        return EXCEPTION_CONTINUE_SEARCH;
    uint64_t addr = ex->ExceptionRecord->ExceptionInformation[1];
    // Use 64KB granularity (allocation granularity, not page size)
    uint64_t base = addr & ~0xFFFFULL;
    LPVOID p = VirtualAlloc((LPVOID)base, 65536,
                 MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!p && addr >= g_veh_base && addr < g_veh_end) {
        DWORD old;
        VirtualProtect((LPVOID)base, 65536, PAGE_READWRITE, &old);
        p = (LPVOID)base;
    }
    if (p)
        return EXCEPTION_CONTINUE_EXECUTION;
    return EXCEPTION_CONTINUE_SEARCH;
}

struct VEHGuard {
    PVOID h;
    VEHGuard(PVOID handler) : h(handler) {}
    ~VEHGuard() { if (h) RemoveVectoredExceptionHandler(h); }
    VEHGuard(const VEHGuard&) = delete;
    VEHGuard& operator=(const VEHGuard&) = delete;
};


ExecutionEngine::ExecutionEngine()
    : jit_(new JITCompiler()), skipper_(new LoopSkipper()),
      bridge_(new NativeBridge()), tracing_(false),
      code_base_(0), code_end_(0) {}

ExecutionEngine::~ExecutionEngine() {
    delete jit_;
    delete skipper_;
    delete bridge_;
}

void ExecutionEngine::SetCodeRange(uint64_t base, uint64_t end) {
    code_base_ = base;
    code_end_ = end;
    bridge_->SetCodeRange(base, end);
}

size_t ExecutionEngine::GetCompiledCount() const {
    return jit_->GetCompiledCount();
}

void ExecutionEngine::SetLoopThreshold(size_t t) {
    delete skipper_;
    skipper_ = new LoopSkipper(t);
}

size_t ExecutionEngine::GetLoopSkippedCount() const {
    return skipper_->GetSkippedCount();
}

void ExecutionEngine::SetTracing(bool enabled) {
    tracing_ = enabled;
}

void ExecutionEngine::InvalidateBlocksOnPage(uint64_t page_addr) {
    uint64_t page_start = page_addr << 12;
    uint64_t page_end = page_start + 4096;
    auto it = cache_.begin();
    while (it != cache_.end()) {
        if (it->first >= page_start && it->first < page_end) {
            it = cache_.erase(it);
        } else {
            ++it;
        }
    }
}

bool ExecutionEngine::Execute(VirtualCPU* cpu, const uint8_t* code, size_t code_size, uint64_t base_addr) {
    uint64_t range_end = base_addr + code_size;
    code_base_ = base_addr;
    code_end_ = range_end;
    bridge_->SetCodeRange(base_addr, range_end);

    while (cpu->rip != 0) {
        if (cpu->rip < base_addr || cpu->rip >= range_end) {
            if (cpu->rip != 0) {
                bridge_->HandleCall(cpu, cpu->rip);
            }
            continue;
        }

        auto it = cache_.find(cpu->rip);
        TraceletFunc func;
        std::vector<DecodedInstr> block;

        if (it == cache_.end()) {
            size_t offset = cpu->rip - base_addr;
            if (offset >= code_size) return false;

            if (!DecodeBasicBlock(code + offset, code_size - offset, cpu->rip, block)) {
                return false;
            }

            if (block.empty()) return false;

            uint64_t next_rip = block.back().addr + block.back().length;
            std::vector<const char*> text_ptrs;
            text_ptrs.reserve(block.size());
            for (const auto& instr : block) {
                text_ptrs.push_back(_strdup(instr.text.c_str()));
            }
            func = jit_->Compile(block, next_rip, text_ptrs.data(), tracing_);
            if (!func) return false;

            size_t block_len = block.back().addr + block.back().length - cpu->rip;
            cache_.emplace(cpu->rip,
                CachedBlock(func,
                    std::vector<uint8_t>(code + offset, code + offset + block_len),
                    block, std::move(text_ptrs)));
        } else {
            size_t offset = cpu->rip - base_addr;
            const auto& stored = it->second.code_bytes;
            if (offset + stored.size() > code_size) {
                cache_.erase(it);
                continue;
            }
            if (std::memcmp(code + offset, stored.data(), stored.size()) != 0) {
                cache_.erase(it);
                continue;
            }
            func = it->second.func;
            block = it->second.decoded_block;
        }

        if (!skipper_->Check(cpu, cpu->rip)) {
            break;
        }

        func(cpu);
    }

    return true;
}

bool ExecutionEngine::ExecutePE(VirtualCPU* cpu) {
    if (code_base_ == 0 && code_end_ == 0) return false;
    g_veh_base = code_base_;
    g_veh_end = code_end_;
    VEHGuard veh(AddVectoredExceptionHandler(1, VMPMemHandler));

    while (cpu->rip != 0) {
        if (cpu->rip < code_base_ || cpu->rip >= code_end_) {
            if (!bridge_->HandleCall(cpu, cpu->rip)) break;
            continue;
        }

        auto it = cache_.find(cpu->rip);
        TraceletFunc func;
        std::vector<DecodedInstr> block;

        if (it == cache_.end()) {
            const uint8_t* code_ptr = reinterpret_cast<const uint8_t*>(cpu->rip);
            size_t max_size = code_end_ - cpu->rip;
            if (max_size > 4096) max_size = 4096;

            if (!DecodeBasicBlock(code_ptr, max_size, cpu->rip, block)) {
                return false;
            }

            if (block.empty()) return false;

            uint64_t next_rip = block.back().addr + block.back().length;
            std::vector<const char*> text_ptrs;
            text_ptrs.reserve(block.size());
            for (const auto& instr : block) {
                text_ptrs.push_back(_strdup(instr.text.c_str()));
            }
            func = jit_->Compile(block, next_rip, text_ptrs.data(), tracing_);
            if (!func) return false;

            size_t block_len = block.back().addr + block.back().length - cpu->rip;
            cache_.emplace(cpu->rip,
                CachedBlock(func,
                    std::vector<uint8_t>(code_ptr, code_ptr + block_len),
                    block, std::move(text_ptrs)));
        } else {
            // SMC check: compare cached code bytes with current memory
            const auto& stored = it->second.code_bytes;
            const uint8_t* code_ptr = reinterpret_cast<const uint8_t*>(cpu->rip);
            if (cpu->rip + stored.size() > code_end_) {
                cache_.erase(it);
                continue;
            }
            if (std::memcmp(code_ptr, stored.data(), stored.size()) != 0) {
                cache_.erase(it);
                continue;
            }
            func = it->second.func;
            block = it->second.decoded_block;
        }

        if (!skipper_->Check(cpu, cpu->rip)) {
            break;
        }

        func(cpu);
    }

    return true;
}
