// trace_callback.h — Trace hook called from JIT-compiled code after each instruction.
//
// Two-level tracing control:
//   1. Compile-time: JITCompiler::Compile(tracing) controls whether EmitTraceCall
//      is embedded in the generated code (zero overhead when tracing=false).
//   2. Runtime: SetTracingEnabled(bool) controls whether TraceAfterInstr actually
//      pushes data to the ring buffer (JIT code still emits the call, but it returns
//      immediately when disabled).
//
// TraceAfterInstr is extern "C" so it can be called directly from AsmJit-generated
// code via a raw function pointer without name mangling.

#pragma once
#include "virtual_cpu.h"

// Called by JIT code after each instruction executes.
// rcx=cpu, rdx=instr_rip, r8=instr_text
extern "C" void TraceAfterInstr(VirtualCPU* cpu, uint64_t rip, const char* instr_text);

// Called by JIT code after each basic block executes (BlockPatcher mode).
// rcx=cpu, rdx=block_rip, r8=instr_text
extern "C" void TraceAfterBlock(VirtualCPU* cpu, uint64_t rip, const char* instr_text);

// Set custom output callback (replaces default fprintf to stdout).
// Pass nullptr to use default. Called from TryFlush/FinalFlush for each trace line.
using TraceOutputFn = void (*)(const char* line);
void SetTraceOutput(TraceOutputFn fn);

// Enable/disable tracing at runtime. When disabled, TraceAfterInstr returns immediately.
void SetTracingEnabled(bool enabled);

// Skip the first N instructions — no trace output until instruction count > N.
// Used to skip VMP dispatcher setup and only trace the target program's execution.
void SetTraceStartAfter(uint64_t n);

// Called from HOST code (execution loop) to check if trace just became active.
// Prints the status message and returns true when the skip threshold is reached.
// Must NOT be called from JIT context (uses printf).
bool CheckTraceStart();
