# AGENTS.md — VMTracer

## Build & Test

```bash
# First time: init submodules
git submodule update --init --recursive

# Build (MSVC, Windows x64)
cmake -B build
cmake --build build --config Release

# Run full test suite (no args = all tests)
build\test_x64\Release\test_x64.exe

# Trace a PE
build\test_x64\Release\test_x64.exe <pe_path> [entry_rva_hex]
```

## Architecture

- **Project type**: C++17 static library (`vmtracer.lib`) + CLI test harness (`test_x64.exe`)
- **Platform**: Windows x64 only (MSVC). No Linux/macOS support.
- **Dependencies**: Zydis (disasm), AsmJit (JIT codegen) — both git submodules under `third_party/`
- **Source layout**: `vmp_tracer/` = library; `test_x64/` = tests + sample PE binaries
- **IDA Pro**: Connected via MCP at `http://127.0.0.1:13337/sse` (see `opencode.json`)

## Key Design Rules

- **Crash, don't fake**. If a handler produces wrong results, let it crash. No shadow buffers, no VEH workarounds.
- **LoopSkipper is REMOVED**. Do not re-introduce loop-skipping/early-termination logic. Trace everything, analyze offline.
- **All control flow appears in trace**: call, ret, jmp, jcc are all recorded.

## Register Enum Order

The `VirtualCPURegister` enum uses a non-standard order (MS x64 calling convention priority):
```
RAX=0, RCX=1, RDX=2, RBX=3, RSP=4, RBP=5,
RSI=6, RDI=7, R8=8, R9=9, R10=10, R11=11,
R12=12, R13=13, R14=14, R15=15
```
Do not reorder — trace output format depends on this.

## Codebase Notes

- `CachedBlock` is **move-only** (copy deleted), owns heap-allocated `text_ptrs`. Use `std::move`.
- `JITCompiler::Compile()` takes `tracing` param — compile with tracing off for zero-overhead execution.
- PE tracing uses 16MB VirtualCPU stack (`16777216` bytes).
- Test PE files live in `test_x64/` — IDA database files there are gitignored but kept for analysis.
- `VirtualMemory` supports two SMC paths: `memcmp` (primary, used by `ExecutePE`) and page-dirty tracking (used by `Execute`).

## Docs

- Architecture details and implementation phases: `需求文档.md`
