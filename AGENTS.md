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

## CLI 使用（快速上手）

```
build\test_x64\Release\test_x64.exe <pe路径> [入口RVA(十六进制)]
```

**示例** — 追踪 `hello_world_64.exe` 从 `main()` 函数开始：
```
build\test_x64\Release\test_x64.exe test_x64/hello_world_64.exe 0x1070
```

输出到 stdout，每行一条基本块，格式见下方「Trace 输出格式」。

## 构建与测试

```bash
cmake -B build                          # 配置
cmake --build build --config Release    # 编译（Release）
build\test_x64\Release\test_x64.exe     # 运行全部 25 个测试
```

## Trace 输出格式

每行 = 一个基本块执行的 CPU 状态快照：

```
RIP(16位十六进制)    反汇编指令  ;eflags=...,rax=...,rcx=...,...r15=...
```

**寄存器顺序**（MS x64 调用约定优先级）：

| 顺序 | 寄存器 | 说明 |
|------|--------|------|
| 1 | eflags | CPU 标志位 |
| 2-5 | rax, rcx, rdx, r8, r9 | 返回值 + 前 4 个参数 |
| 6 | rsp | 栈指针 |
| 7 | rbp | 帧指针 |
| 8-10 | rbx, rsi, rdi | 被调用者保存（非易失） |
| 11-12 | r10, r11 | 调用者保存（易失） |
| 13-17 | r12, r13, r14, r15 | 被调用者保存 |

**注意**：
- 输出中包含 DLL 外部调用的副作用输出（如 `puts` 打印的文本会出现在 trace 中间）
- `call [rip+offset]` 表示通过 IAT 的间接调用，目标由 NativeBridge 在真实 CPU 上执行
- 当返回地址为 0（sentinel）时 trace 终止

## C++ API 参考

### 快速代码示例

```cpp
#include "pe_loader.h"
#include "execution_engine.h"
#include "virtual_cpu.h"

PELoader pe;
pe.Load("target.exe");

ExecutionEngine engine;
engine.SetTracing(true);                              // 启用 trace 输出
engine.SetCodeRange(pe.GetActualBase(), ...);          // 设定代码范围

VirtualCPU cpu;
VirtualCPU_Init(&cpu, 65536);                          // 64KB 模拟栈
cpu.rip = pe.GetActualBase() + 0x1070;                // 起始地址
cpu.regs[VCPU_RSP] = (uint64_t)cpu.stack_base + cpu.stack_size - 8;
*(uint64_t*)cpu.regs[VCPU_RSP] = 0;                   // sentinel 返回地址

engine.ExecutePE(&cpu);                                // 开始执行 + trace
VirtualCPU_Cleanup(&cpu);

printf("RAX = 0x%llx\n", (unsigned long long)cpu.regs[VCPU_RAX]);
```

### 关键类

| 类 | 头文件 | 用途 |
|------|----------|---------|
| `PELoader` | `pe_loader.h` | PE32+ 解析、VirtualAlloc 映射、导入解析、重定位修复 |
| `ExecutionEngine` | `execution_engine.h` | 主循环：JIT 缓存 / 解码 / 编译 / 执行 + NativeBridge 调度 |
| `JITCompiler` | `jit_compiler.h` | AsmJit 代码生成，编译基本块 → `TraceletFunc` |
| `NativeBridge` | `native_bridge.h` | 外部 DLL 调用的 JIT trampoline |
| `VirtualCPU` | `virtual_cpu.h` | 堆上的 CPU 状态：16 个通用寄存器、RIP、FLAGS、模拟栈 |
| `LoopSkipper` | `loop_skipper.h` | 检测后向跳转循环，超过阈值后跳过 |
| `VirtualMemory` | `virtual_memory.h` | 分页式虚拟内存（用于 SMC） |

### `ExecutionEngine` 关键方法

```cpp
// 追踪 PE（需先调用 SetCodeRange）
bool ExecutePE(VirtualCPU* cpu);

// 追踪原始字节码（内置代码缓冲区）
bool Execute(VirtualCPU* cpu, const uint8_t* code, size_t code_size, uint64_t base_addr);

// 设置/获取选项
void SetTracing(bool enabled);               // 启用 trace 输出到 stdout
void SetCodeRange(uint64_t base, uint64_t end); // 设定 PE 代码范围
void SetLoopThreshold(size_t t);             // 循环跳过阈值（默认 1000）

// 统计数据
size_t GetCacheSize() const;                 // 缓存的 JIT 基本块数
size_t GetCompiledCount() const;             // JIT 编译次数
size_t GetLoopSkippedCount() const;          // 跳过的循环次数
```

### 追踪 VMProtect 保护的程序

1. 用 `PELoader` 加载 `.vmp.exe`（与原生 PE 相同）
2. 将 `cpu->rip` 设置为 OEP（解包后的原始入口点）
3. `ExecutePE()` 自动处理内部 VM 代码（JIT）和外部 helper 调用（NativeBridge）
4. Trace 输出可用于离线分析 VM 的虚拟指令处理器和分发器循环

## 常见问题

| 问题 | 解决 |
|------|--------|
| 构建时 C4819 警告 | 添加 cmake 标志：`/p:CMAKE_CXX_FLAGS_DEBUG="/utf-8"` |
| CRT 堆损坏崩溃 | 在 `main()` 开头调用 `setvbuf(stdout, NULL, _IONBF, 0)` |
| 追踪提前终止 | 检查 `entry_rva` 是否正确；确认 PE 映射到了期望的基地址 |
| DLL 调用崩溃 | 确认导入表已正确解析；依赖的 DLL 必须可在系统 PATH 中找到 |
