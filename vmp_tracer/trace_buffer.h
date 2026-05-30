#pragma once
#include <cstdint>
#include <cstddef>

struct VirtualCPU;

class TraceRingBuffer {
public:
    // batch_size: number of trace slots before auto-flush to stdout
    explicit TraceRingBuffer(size_t batch_size = 10000);
    ~TraceRingBuffer();

    // Called from JIT code — no allocation, no IO, just memcpy
    // Auto-flushes when batch_size reached
    void Push(uint64_t rip, const char* instr_text, const VirtualCPU* cpu);

    // Flush remaining slots and reset
    void FinalFlush();
    size_t Count() const;

private:
    struct Slot;
    Slot* slots_;
    size_t batch_size_;
    volatile size_t write_pos_;

    void FlushRange(size_t count);
};

// Global instance
extern TraceRingBuffer* g_trace_buffer;

void InitTraceBuffer(size_t batch_size = 10000);
void DestroyTraceBuffer();
