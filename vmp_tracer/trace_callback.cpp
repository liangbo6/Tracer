#include "trace_callback.h"
#include "trace_buffer.h"
#include <cstdio>

static bool g_tracing = false;

void SetTraceOutput(TraceOutputFn fn) {
    if (g_trace_buffer) g_trace_buffer->SetOutput(fn);
}

void SetTracingEnabled(bool enabled) { g_tracing = enabled; }

extern "C" void TraceAfterInstr(VirtualCPU* cpu, uint64_t rip, const char* instr_text) {
    if (!g_tracing || !g_trace_buffer) return;
    g_trace_buffer->Push(rip, instr_text, cpu);
}
