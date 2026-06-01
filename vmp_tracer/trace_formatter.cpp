// trace_formatter.cpp — Format and flush trace slots to output.
//
// Register names in display order: eflags first, then MS x64 calling convention.
// kRegIndices maps display position (0-15) to VirtualCPURegister storage index.

#include "trace_formatter.h"
#include <cstdio>
#include <cstring>
#include <string>

static const char* kRegNames[] = {
    "eflags", "rax", "rcx", "rdx", "r8", "r9",
    "rsp", "rbp", "rbx", "rsi", "rdi",
    "r10", "r11", "r12", "r13", "r14", "r15"
};

int FormatTraceSlot(const TraceSlot& s, char* buf, size_t buf_size) {
    int pos = std::snprintf(buf, buf_size, "%016llX    %s  ;eflags=%016llX",
        (unsigned long long)s.rip,
        s.instr_text ? s.instr_text : "",
        (unsigned long long)s.flags);
    for (int r = 0; r < 16; r++) {
        pos += std::snprintf(buf + pos, buf_size - pos,
            ",%s=%016llX", kRegNames[r + 1],
            (unsigned long long)s.regs[r]);
    }
    return pos;
}

void FlushTraceSlots(const TraceSlot* slots, size_t count,
                     void (*output_fn)(const char* line), FILE* default_out) {
    char line[2048];

    if (output_fn) {
        for (size_t i = 0; i < count; i++) {
            FormatTraceSlot(slots[i], line, sizeof(line));
            output_fn(line);
        }
        return;
    }

    std::string batch;
    batch.reserve(count * 200);
    for (size_t i = 0; i < count; i++) {
        int len = FormatTraceSlot(slots[i], line, sizeof(line));
        batch.append(line, (size_t)len);
        batch.push_back('\n');
    }
    std::fwrite(batch.data(), 1, batch.size(), default_out);
}
