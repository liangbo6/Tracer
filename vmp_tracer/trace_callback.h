#pragma once
#include "virtual_cpu.h"

// Called by JIT code after each instruction executes
extern "C" void TraceAfterInstr(VirtualCPU* cpu, uint64_t rip, const char* instr_text);

// Set custom output function (default: printf to stdout)
using TraceOutputFn = void (*)(const char* line);
void SetTraceOutput(TraceOutputFn fn);

// Enable/disable tracing at runtime
void SetTracingEnabled(bool enabled);
