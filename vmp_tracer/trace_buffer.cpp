#include "trace_buffer.h"
#include "virtual_cpu.h"
#include <cstdio>
#include <cstring>
#include <new>

static const char* kRegNames[] = {
    "eflags", "rax", "rcx", "rdx", "r8", "r9",
    "rsp", "rbp", "rbx", "rsi", "rdi",
    "r10", "r11", "r12", "r13", "r14", "r15"
};
static const int kRegIndices[] = {
    0, 1, 2, 8, 9, 4, 5, 3, 6, 7, 10, 11, 12, 13, 14, 15
};

struct TraceRingBuffer::Slot {
    uint64_t rip;
    uint64_t flags;
    uint64_t regs[16];
    const char* instr_text;
};

TraceRingBuffer::TraceRingBuffer(size_t batch_size) {
    batch_size_ = batch_size;
    slots_ = new Slot[batch_size_];
    write_pos_ = 0;
}

TraceRingBuffer::~TraceRingBuffer() {
    delete[] slots_;
}

void TraceRingBuffer::Push(uint64_t rip, const char* instr_text, const VirtualCPU* cpu) {
    size_t pos = write_pos_;
    Slot& s = slots_[pos];
    s.rip = rip;
    s.flags = cpu->flags;
    s.instr_text = instr_text;
    for (int i = 0; i < 16; i++)
        s.regs[i] = cpu->regs[kRegIndices[i]];

    pos++;
    if (pos >= batch_size_) {
        FlushRange(pos);
        pos = 0;
    }
    write_pos_ = pos;
}

void TraceRingBuffer::FlushRange(size_t count) {
    char buf[2048];
    for (size_t i = 0; i < count; i++) {
        const Slot& s = slots_[i];
        int pos = std::snprintf(buf, sizeof(buf), "%016llX    %s  ;eflags=%016llX",
            (unsigned long long)s.rip,
            s.instr_text ? s.instr_text : "",
            (unsigned long long)s.flags);
        for (int r = 0; r < 16; r++) {
            pos += std::snprintf(buf + pos, sizeof(buf) - pos,
                ",%s=%016llX", kRegNames[r + 1],
                (unsigned long long)s.regs[r]);
        }
        std::printf("%s\n", buf);
    }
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

// Global
TraceRingBuffer* g_trace_buffer = nullptr;

void InitTraceBuffer(size_t batch_size) {
    DestroyTraceBuffer();
    g_trace_buffer = new TraceRingBuffer(batch_size);
}

void DestroyTraceBuffer() {
    delete g_trace_buffer;
    g_trace_buffer = nullptr;
}
