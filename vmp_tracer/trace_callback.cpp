#include "trace_callback.h"
#include "trace_writer.h"
#include <cstdio>

static bool g_tracing = false;
static TraceOutputFn g_output = [](const char* s) { printf("%s\n", s); };

void SetTraceOutput(TraceOutputFn fn) { g_output = fn; }
void SetTracingEnabled(bool enabled) { g_tracing = enabled; }

extern "C" void TraceAfterInstr(VirtualCPU* cpu, uint64_t rip, const char* instr_text) {
    if (!g_tracing || !g_output) return;
    std::string line = FormatTraceLine(rip, instr_text, cpu);
    g_output(line.c_str());
}
