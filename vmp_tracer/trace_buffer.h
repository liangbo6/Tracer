// trace_buffer.h — Ring buffer for per-instruction register snapshots.
//
// TraceRingBuffer stores 152-byte slots (rip + flags + 16 regs + instr_text ptr).
// Push() is called from JIT context via TraceAfterInstr — must perform NO I/O,
// NO heap allocation, and avoid direct slot member access from JIT context
// (uses stack-local + memcpy pattern to work around a JIT-context heap access crash).
//
// TryFlush() is called from HOST context (execution loop) after each basic block
// to safely flush accumulated slots to stdout via the output callback.

#pragma once
#include <cstdint>
#include <cstddef>
#include <cstdio>

struct VirtualCPU;

class TraceRingBuffer {
public:
    // batch_size: number of slots before buffer-full (further Push calls are skipped).
    explicit TraceRingBuffer(size_t batch_size = 10000);
    ~TraceRingBuffer();

    // Called from JIT code — no allocation, no IO.
    // Copies register snapshot from cpu into the ring buffer. rip is taken from cpu->rip.
    void Push(const char* instr_text, const VirtualCPU* cpu);

    // Called from HOST code after each basic block execution.
    // Safely flushes accumulated slots using the output callback.
    void TryFlush();

    // Flush remaining slots at end of execution. Uses output callback.
    void FinalFlush();

    // Set custom output function (nullptr = default printf to stdout).
    void SetOutput(void (*fn)(const char* line));

    // Set output file (nullptr = stdout).
    void SetOutputFile(FILE* f);

    size_t Count() const;

private:
    struct Slot {
        uint64_t rip;            // instruction address
        uint64_t flags;          // virtual RFLAGS
        uint64_t regs[16];       // register values in kRegIndices order
        const char* instr_text;  // pointer to disassembly text (JIT-embedded)
    };
    Slot* slots_;
    size_t batch_size_;
    volatile size_t write_pos_;

    void (*output_fn_)(const char* line);
    FILE* output_file_;

    void FlushRange(size_t count);
};

// Global instance — InitTraceBuffer/DestroyTraceBuffer manage lifecycle.
extern TraceRingBuffer* g_trace_buffer;

void InitTraceBuffer(size_t batch_size = 10000, const char* filename = nullptr);
void DestroyTraceBuffer();
