#include "trace_buffer.h"
#include "trace_formatter.h"
#include "virtual_cpu.h"
#include <cstdio>
#include <cstring>
#include <new>

// Maps trace display position (0-15) to VirtualCPURegister index in cpu->regs[].
// Display order: RAX,RCX,RDX,R8,R9,RSP,RBP,RBX,RSI,RDI,R10,R11,R12,R13,R14,R15
static const int kRegIndices[] = {
    0, 1, 2, 8, 9, 4, 5, 3, 6, 7, 10, 11, 12, 13, 14, 15
};

TraceRingBuffer::TraceRingBuffer(size_t batch_size)
    : batch_size_(batch_size), write_pos_(0), output_fn_(nullptr), output_file_(nullptr) {
    slots_ = new Slot[batch_size_];
}

TraceRingBuffer::~TraceRingBuffer() {
    delete[] slots_;
    if (output_file_ && output_file_ != stdout) fclose(output_file_);
}

// Push is called from JIT code (via TraceAfterInstr).
// IMPORTANT: Use stack-local buffer + memcpy instead of direct Slot member access.
// Direct access like "Slot& s = slots_[pos]; s.rip = ..." crashes when called from
// JIT-executed code (possibly due to heap segment access from executable memory).
// Stack-local access is always safe, and memcpy to heap works reliably.
void TraceRingBuffer::Push(const char* instr_text, const VirtualCPU* cpu) {
    Slot ls;
    ls.rip = cpu->rip;
    ls.flags = cpu->flags;
    ls.instr_text = instr_text;
    for (int i = 0; i < 16; i++)
        ls.regs[i] = cpu->regs[kRegIndices[i]];

    size_t pos = write_pos_;
    if (pos < batch_size_) {
        std::memcpy(&slots_[pos], &ls, sizeof(Slot));
        pos++;
        write_pos_ = pos;
    }
}

// TryFlush is called from HOST code (execution loop), NOT from JIT context.
// This is safe because printf/file I/O from JIT-executed code can crash
// (stack alignment, internal CRT state, etc.).
void TraceRingBuffer::TryFlush() {
    size_t count = write_pos_;
    if (count > 0) {
        FlushRange(count);
        write_pos_ = 0;
    }
}

void TraceRingBuffer::SetOutput(void (*fn)(const char* line)) {
    output_fn_ = fn;
}

void TraceRingBuffer::SetOutputFile(FILE* f) {
    output_file_ = f;
}

void TraceRingBuffer::FlushRange(size_t count) {
    FlushTraceSlots(reinterpret_cast<const TraceSlot*>(slots_), count, output_fn_, output_file_);
}

void TraceRingBuffer::FinalFlush() {
    size_t count = write_pos_;
    if (count > 0) {
        FlushRange(count);
        write_pos_ = 0;
    }
}

size_t TraceRingBuffer::Count() const {
    return write_pos_;
}

TraceRingBuffer* g_trace_buffer = nullptr;

void InitTraceBuffer(size_t batch_size, const char* filename) {
    DestroyTraceBuffer();
    g_trace_buffer = new TraceRingBuffer(batch_size);
    if (filename) {
        FILE* f = fopen(filename, "w");
        if (f) g_trace_buffer->SetOutputFile(f);
    }
}

void DestroyTraceBuffer() {
    delete g_trace_buffer;
    g_trace_buffer = nullptr;
}
