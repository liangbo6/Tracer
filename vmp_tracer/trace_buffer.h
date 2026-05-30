#pragma once
#include <cstdint>
#include <cstddef>

struct VirtualCPU;

class TraceRingBuffer {
public:
    // capacity: number of trace slots (each slot is ~320 bytes)
    explicit TraceRingBuffer(size_t capacity = 1024 * 1024);
    ~TraceRingBuffer();

    // Called from JIT code — no allocation, no IO, just memcpy
    void Push(uint64_t rip, const char* instr_text, const VirtualCPU* cpu);

    // Dump after execution
    void DumpToStdout() const;
    void DumpToFile(const char* path) const;
    size_t Count() const;

private:
    struct Slot;
    Slot* slots_;
    size_t capacity_;
    volatile size_t write_pos_;
    size_t lost_count_;
};

// Global instance — set up before execution, read after
extern TraceRingBuffer* g_trace_buffer;

void InitTraceBuffer(size_t capacity = 1024 * 1024);
void DestroyTraceBuffer();
