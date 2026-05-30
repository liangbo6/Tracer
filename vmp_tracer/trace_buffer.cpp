#include "trace_buffer.h"
#include "virtual_cpu.h"
#include <cstdio>
#include <cstring>
#include <new>

static constexpr size_t kRegNamesCount = 17;
static const char* kRegNames[] = {
    "eflags", "rax", "rcx", "rdx", "r8", "r9",
    "rsp", "rbp", "rbx", "rsi", "rdi",
    "r10", "r11", "r12", "r13", "r14", "r15"
};
static const int kRegIndices[] = {
    0, 1, 2, 8, 9, 4, 5, 3, 6, 7, 10, 11, 12, 13, 14, 15
};

struct TraceRingBuffer::Slot {
    // Stored compactly: rip (8) + flags (8) + 16 regs (128) + instr_text ptr (8)
    uint64_t rip;
    uint64_t flags;
    uint64_t regs[16];
    const char* instr_text;
};

TraceRingBuffer::TraceRingBuffer(size_t capacity) {
    capacity_ = capacity;
    slots_ = new Slot[capacity_];
    write_pos_ = 0;
    lost_count_ = 0;
}

TraceRingBuffer::~TraceRingBuffer() {
    delete[] slots_;
}

void TraceRingBuffer::Push(uint64_t rip, const char* instr_text, const VirtualCPU* cpu) {
    size_t pos = write_pos_;
    write_pos_ = pos + 1;
    if (pos >= capacity_) {
        lost_count_++;
        if (write_pos_ >= capacity_ * 2)
            write_pos_ = 0;
        return;
    }
    Slot& s = slots_[pos];
    s.rip = rip;
    s.flags = cpu->flags;
    s.instr_text = instr_text;
    for (int i = 0; i < 16; i++)
        s.regs[i] = cpu->regs[kRegIndices[i]];
}

size_t TraceRingBuffer::Count() const {
    size_t n = write_pos_;
    return n < capacity_ ? n : capacity_;
}

void TraceRingBuffer::DumpToStdout() const {
    size_t n = Count();
    char buf[2048];
    for (size_t i = 0; i < n; i++) {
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
    if (lost_count_)
        std::printf("(lost %zu trace entries)\n", lost_count_);
}

void TraceRingBuffer::DumpToFile(const char* path) const {
    FILE* f = std::fopen(path, "w");
    if (!f) return;
    size_t n = Count();
    char buf[2048];
    for (size_t i = 0; i < n; i++) {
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
        std::fprintf(f, "%s\n", buf);
    }
    std::fclose(f);
}

// Global
TraceRingBuffer* g_trace_buffer = nullptr;

void InitTraceBuffer(size_t capacity) {
    DestroyTraceBuffer();
    g_trace_buffer = new TraceRingBuffer(capacity);
}

void DestroyTraceBuffer() {
    delete g_trace_buffer;
    g_trace_buffer = nullptr;
}
