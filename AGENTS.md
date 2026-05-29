# VMTracer

C++17 JIT-based execution tracer for VMProtect (x64 Windows).

## Current state

- **Phase 1-7 complete**: VirtualCPU + VirtualMemory + TraceWriter + Decoder + JIT Compiler + ExecutionEngine + SMC + loop_skipper + trace_writer
- **Phase 8 complete**: PE Loader + NativeBridge for external DLL calls
  - `pe_loader.h/cpp`: PE32+ parser, VirtualAlloc section mapping, import resolution (`LoadLibraryA` + `GetProcAddress`), `.reloc` fixups
  - `native_bridge.h/cpp`: AsmJit JIT trampoline loading virtual regs → real regs → calls native DLL → stores modified regs back → pops simulated return → sets `cpu->rip`
  - `EmitCallIndirect` in `jit_compiler.cpp`: `call [rip+offset]` reads function pointer via IAT at JIT-compile time; `call reg` reads target from virtual register
  - `ExecutePE()` in `execution_engine.cpp`: while-loop (cpu->rip != 0), external addresses → `NativeBridge::HandleCall()`, internal → JIT cache/decode/compile
  - **All 25 tests pass** (exit 0): existing 24 + Phase 8 PE trace of `hello_world_64.exe` from `main()` through both `puts()` calls via NativeBridge
- PE trace output confirms correct RIP-relative LEA after bugfix, both "hello world" and ">, 世界!" printed via CRT NativeBridge calls
- IDA Pro MCP available at `http://127.0.0.1:13337/sse` (configured in `opencode.json`)
- Git submodules: `third_party/zydis`, `third_party/asmjit`

## Dependencies

| Library | Purpose | URL |
|---------|---------|-----|
| Zydis | x64 instruction decoder | https://github.com/zyantific/zydis |
| AsmJit | JIT code generation | https://github.com/asmjit/asmjit |
| CMake | build system | — |

## Directory layout

- `vmp_tracer/` — library source (`virtual_cpu.h/cpp`, `decoder.h/cpp`, `jit_compiler.h/cpp`, `execution_engine.cpp`, etc.)
- `test_x64/` — test executables: native `hello_world_64.exe`, VMP-protected `hello_world_64.vmp.exe`, IDA DB `hello_world_64.vmp.exe.i64`

## Trace output format

```
RIP(016llX)    INSTR_TEXT  ;eflags=...,rax=...,rcx=...,rdx=...,r8=...,r9=...,rsp=...,rbp=...,rbx=...,rsi=...,rdi=...,r10=...,r11=...,r12=...,r13=...,r14=...,r15=...
```

Register output order (by calling-convention significance):

| Pos | Reg | Reason |
|-----|-----|--------|
| 1 | eflags | State, always first |
| 2-5 | rax, rcx, rdx, r8, r9 | Return (rax) + first 4 params (MS x64) |
| 6 | rsp | Stack pointer |
| 7 | rbp | Frame pointer |
| 8-10 | rbx, rsi, rdi | Callee-saved non-volatile |
| 11-17 | r10, r11, r12, r13, r14, r15 | Volatile (r10-r11) then callee-saved (r12-r15) |

Implemented in `trace_writer.h/cpp` via `FormatTraceLine(rip, instr_text, cpu)`.

## Architecture (compact)

1. **VirtualCPU** — heap struct with `regs[16]`, `rip`, `flags`, simulated stack
2. **Decoder** — Zydis-based, breaks code at control-transfer into basic blocks
3. **JIT** — AsmJit emits native code that operates on VirtualCPU fields directly; calls helpers for flags, memory access, tracing
4. **Cache** — `unordered_map<start_rip, TraceletFunc>`
5. **Scheduler** — loops: lookup → decode+compile if miss → execute block → check rip
6. **SMC** — track dirty code pages, invalidate affected blocks
7. **Loop skipper** — count back-jumps, skip after threshold
8. **Tracing** — emit per-block register dump via FormatTraceLine when tracing_ flag set

## Implementation phases

| Phase | Output | Depends on |
|-------|--------|------------|
| 1 | `virtual_cpu.h/cpp`, `virtual_memory.h/cpp` | — |
| 2 | `decoder.h/cpp` | Phase 1, Zydis |
| 3 | `jit_compiler.h/cpp` | Phase 2, AsmJit |
| 4 | `execution_engine.cpp` | Phase 3 |
| 5 | `smc_handler.cpp` | Phase 4 |
| 6 | `loop_skipper.cpp` | Phase 4 |
| 7 | `trace_writer.cpp` | Phase 4 |
| 8 | `pe_loader.h/cpp`, `native_bridge.h/cpp` | Phase 4, AsmJit |

## Key bugfixes

- `MapRegion` in `virtual_memory.cpp` had a buffer over-read: `data_end` was computed as an absolute address instead of an offset from the data base, causing `memcpy` to read ~143KB from an 8-byte stack array → access violation
- Build with `/p:CMAKE_CXX_FLAGS_DEBUG="/utf-8"` if CJK source files cause C4819 warnings
- `setvbuf(stdout, NULL, _IONBF, 0)` needed to prevent CRT heap corruption crash when JIT vector allocations interleave with printf's internal buffering
- `ZydisRegToVirtualReg` in `decoder.cpp` was missing 32-bit (and 16/8-bit) register mappings. Instructions like `dec ecx` (encoded without REX prefix) returned `reg_ids[0] = -1`, causing `VReg(-1)` = `qword_ptr(rcx, -8)` to write 8 bytes before the VirtualCPU struct — corrupting the CRT heap header. Fixed by adding all 32/16/8-bit register aliases.
- `jg` condition in `EmitJcc` (`jit_compiler.cpp`) had inverted logic: condition-false jumped to `done` (skipping both taken/not-taken → **no RET** → stack corruption crash), and condition-true fell through to `not_taken`. Fixed by properly branching to `not_taken` and `taken_label`.
- `EmitLea` in `jit_compiler.cpp` didn't handle RIP-relative addressing. `lea rcx, [rip+0x11D5]` had `mem_base=-1` (ZYDIS_REGISTER_RIP unmapped) and only added `mem_disp` (0x11D5), missing `addr+length`. Added `mem_is_rip_relative` flag in decoder, and `EmitLea`/`EmitComputeAddress` now add `addr+length+disp` for RIP-relative.
- PE loader import descriptor parsing used `Read64` for IMAGE_IMPORT_DESCRIPTOR fields which are DWORD (32-bit) even in PE32+. Fixed to use `Read32`.
- IAT address calculation used `actual_base_ + (ft_rva - image_base_)` but `ft_rva` is already an RVA (offset from image_base_). Fixed to `actual_base_ + ft_rva`.

## Key conventions

- `TraceletFunc` signature: `void tracelet(VirtualCPU* cpu)` — func ptr from AsmJit runtime
- VirtualCPU pointer passed in `rcx`/`rdi` (Microsoft x64 calling convention)
- Block cache keyed by start RIP; execution updates `cpu->rip`
- Implement phases sequentially; each phase needs a test before moving on
- First milestone: trace a simple non-VMProtect x64 function and verify register state

## Commands

- Build: `cmake -B build` then `cmake --build build --config Release`
- Test (all 25): `build\test_x64\Release\test_x64.exe`
- IDA Pro: connected via MCP, available for static analysis of VMP samples

## Usage

### Quick start — trace a PE from its `main()` function

```cpp
PELoader pe;
pe.Load("target.exe");

ExecutionEngine engine;
engine.SetTracing(true);
engine.SetCodeRange(pe.GetActualBase(), pe.GetActualBase() + 0x10000);

VirtualCPU cpu;
VirtualCPU_Init(&cpu, 8192);
cpu.rip = pe.GetActualBase() + 0x1070;  // main() RVA
cpu.regs[VCPU_RSP] = (uint64_t)cpu.stack_base + cpu.stack_size - 8;
*(uint64_t*)cpu.regs[VCPU_RSP] = 0;     // sentinel return

engine.ExecutePE(&cpu);
```

### Step by step

1. **Build** — `cmake -B build && cmake --build build --config Release`
2. **Run tests** — `build\test_x64\Release\test_x64.exe`
3. **Trace an x64 PE binary** — use `PELoader` + `ExecutionEngine::ExecutePE()` (see above)
4. **Output** — per-basic-block trace lines to stdout:
   ```
   RIP(016llX)    INSTR_TEXT  ;eflags=...,rax=...,rcx=...,rdx=...,r8=...,r9=...,rsp=...,rbp=...,rbx=...,rsi=...,rdi=...,r10=...,r11=...,r12=...,r13=...,r14=...,r15=...
   ```
5. **External calls** (DLL imports) are routed through `NativeBridge`, which JIT-compiles a trampoline that:
   - Loads VirtualCPU's registers onto the real CPU
   - Calls the real DLL function
   - Writes modified registers and flags back
   - Pops the simulated return address from the virtual stack

### Tracing a VMProtect-protected binary

1. Load the .vmp.exe with `PELoader` (same as native PE)
2. Set `cpu->rip` to the OEP (original entry point, unpacked)
3. `ExecutionEngine::ExecutePE()` handles internal VM code via JIT + external helpers via NativeBridge
4. The trace output allows offline analysis of the VM's virtual instruction handlers and dispatcher loop
