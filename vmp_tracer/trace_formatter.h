// trace_formatter.h — Trace output formatting for ring buffer flush.
//
// Formats trace slots into the standard output format:
//   RIP(016llX)    INSTR_TEXT  ;eflags=...,rax=...,...,r15=...
//
// Register order: MS x64 calling convention priority.
// Separated from trace_buffer.cpp to keep buffer management and
// output formatting as independent concerns.

#pragma once
#include <cstdint>
#include <cstddef>
#include <cstdio>

// Slot data layout matching TraceRingBuffer::Slot (without the class dependency).
struct TraceSlot {
    uint64_t rip;
    uint64_t flags;
    uint64_t regs[16];
    const char* instr_text;
};

// Format a single slot into buf, return number of chars written (excluding null).
// buf must be at least 2048 bytes. Calling Convention order format.
int FormatTraceSlot(const TraceSlot& s, char* buf, size_t buf_size);

// Flush a range of slots using the given output function.
// If output_fn is nullptr, uses default printf to stdout.
void FlushTraceSlots(const TraceSlot* slots, size_t count,
                     void (*output_fn)(const char* line),
                     FILE* default_out = stdout);
