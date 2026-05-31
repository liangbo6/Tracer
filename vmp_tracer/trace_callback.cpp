#include "trace_callback.h"
#include "trace_buffer.h"
#include <cstdio>

static bool g_tracing = false;
static uint64_t g_trace_skip  = 0;
static uint64_t g_instr_count = 0;
static bool g_trace_active    = true;  // false until skip threshold reached

void SetTraceOutput(TraceOutputFn fn) {
    if (g_trace_buffer) g_trace_buffer->SetOutput(fn);
}

void SetTracingEnabled(bool enabled) { g_tracing = enabled; }

void SetTraceStartAfter(uint64_t n) {
    g_trace_skip = n;
    g_trace_active = (n == 0);  // if n==0, trace immediately
}

// Called by execution engine from HOST context — safe to use printf/IO.
bool CheckTraceStart() {
    if (!g_trace_active && g_instr_count >= g_trace_skip) {
        g_trace_active = true;
        printf("\n[Tracer] skipped %llu instructions, starting trace output now...\n\n",
               (unsigned long long)g_trace_skip);
        return true;
    }
    return false;
}

extern "C" void TraceAfterInstr(VirtualCPU* cpu, uint64_t rip, const char* instr_text) {
    if (!g_tracing || !g_trace_buffer) return;
    ++g_instr_count;
    // No I/O in JIT context — just skip the Push until threshold reached.
    if (!g_trace_active) return;
    g_trace_buffer->Push(rip, instr_text, cpu);
}

extern "C" void TraceAfterBlock(VirtualCPU* cpu, uint64_t rip, const char* instr_text) {
    if (!g_tracing || !g_trace_buffer) return;
    ++g_instr_count;
    if (!g_trace_active) return;
    g_trace_buffer->Push(rip, instr_text, cpu);
}
