# Phase 3: Block Patcher — 基于原始指令插桩的零 Handler JIT 方案

## 目标

废弃 `jit_compiler.cpp` 中的 55 个 Emit* handler (~1800 行)，改用**复制原始指令 + 加载桩 + 镜像桩 + 出口跳板**方案，在真实 CPU 上直接执行原始 x64 代码，以基本块粒度记录状态。

## 核心架构

```
[调度循环]
  → call PatchedBlock.exec_mem (入口 = LoadStub)
    → [LoadStub]      VirtualCPU.regs → 真实寄存器, 切换 RSP 到模拟栈
    → [MirrorStub]    保存寄存器快照, 调用 TraceAfterBlock, 恢复寄存器
    → [Copied Code]   原始指令在真实 CPU 上执行 (含 RIP-reloc 修正)
    → [ExitTrampoline] 真实寄存器 → VirtualCPU.regs, 恢复真实 RSP, 设置 cpu->rip, ret
  ← 调度循环读 cpu->rip, 校验代码范围, 下一个基本块
```

## Phase 3.1: BlockPatcher 核心

新文件 `vmp_tracer/block_patcher.h/cpp`。核心结构和函数：

```cpp
struct PatchedBlock {
    void*  exec_mem;
    size_t total_size;
};

PatchedBlock CreatePatchedBlock(
    const std::vector<DecodedInstr>& block,
    uint64_t next_rip,
    VirtualCPU* cpu,
    bool tracing,
    uint64_t stub_start_addr  // block 在拷贝后的起始地址 (用于 RIP-reloc)
);

struct RipFixup {
    size_t   disp_offset;
    uint8_t  disp_size;
    uint64_t original_target;
};

std::vector<RipFixup> CollectRipFixups(
    const uint8_t* code, size_t size, uint64_t original_rip);

void ApplyRipFixups(uint8_t* copied_code, size_t size,
                    uint64_t new_base, const std::vector<RipFixup>& fixups);
```

## Phase 3.2: 加载桩 + 镜像桩 + 出口跳板

### LoadStub (AsmJit 生成)

- 保存真实 RSP 到模拟栈顶部
- 从 VirtualCPU 加载所有 16 个寄存器 + RFLAGS
- 切换 RSP 到模拟栈
- 保存 VirtualCPU* 到模拟栈 (供后续桩使用)

### MirrorStub (AsmJit 生成)

- 保存 volatile 寄存器到 VirtualCPU
- 调用 TraceAfterBlock (块级记录)
- 恢复寄存器
- 跳入拷贝代码

### ExitTrampoline (AsmJit 生成)

- 保存所有真实寄存器回 VirtualCPU (包括 flags)
- 恢复真实 RSP (从模拟栈顶读取)
- 根据最后一条指令类型设置 cpu->rip:
  - JMP → branch_target
  - JCC → taken/not_taken (读真实 flags 评估)
  - CALL → push return_addr 到模拟栈, rip = target
  - RET → pop 模拟栈, rip = popped
- ret 返回调度循环

## Phase 3.3: RIP-relative 重定位器

Zydis 解码拷贝块中每条指令，检测 `base == ZYDIS_REGISTER_RIP`:
- 计算 `original_target = orig_rip + insn_len + orig_disp`
- 计算 `new_disp = original_target - (new_rip + insn_len)`
- 将新 disp 写入拷贝代码

## Phase 3.4: 控制转移处理

出口跳板根据最后一条指令类型生成不同的 rip 设置逻辑:
- JMP: `mov [r15 + rip_off], target_imm; ret`
- JCC: 复制条件评估 (复用 jit_cond.h), 设置 taken/not_taken
- CALL direct: 模拟栈 push return_addr, `mov [r15 + rip_off], target_imm; ret`
- CALL indirect: 从 VirtualCPU reg/mem 读 target, 模拟栈 push return_addr
- RET: 模拟栈 pop → rip

## Phase 3.5: GS/FS Segment

先不做。标记为已知限制。VMP hello_world 可能不需要。

## Phase 3.6: 执行引擎集成

- CachedBlock 替换: `TraceletFunc func` → `void* exec_mem`
- 析构时 `VirtualFree(exec_mem, 0, MEM_RELEASE)`
- 调度循环: `((void(*)())exec_mem)()` 直接调用
- SMC 检测不变 (memcmp original bytes)

## Phase 3.7: Trace 模式

- 新增 `TraceAfterBlock(VirtualCPU* cpu, uint64_t rip, const char* text)`
- 在镜像桩中调用 (每个基本块一次)
- 不再逐条指令记录

## Phase 3.8: 清理旧代码

- jit_compiler.cpp: 删除所有 Emit* handler (~1800 行)
- jit_compiler.h: 保留 Compile 接口 (改为调用 CreatePatchedBlock)
- jit_common.cpp: 删除不再需要的辅助函数
- jit_cond.h: 保留 (出口跳板复用条件评估)

## Phase 3.9: 测试

- BlockPatcher 基础 (mov/add 简单块)
- RIP-relative 重定位
- 控制转移 (jmp/jcc/call/ret)
- 栈一致性 (跨块 push/pop)
- 回归: 所有 Phase 1 测试用例

## Phase 3.10: VMP hello_world 集成

```bash
build\test_x64\Release\test_x64.exe test_x64\hello_world_64.vmp.exe 0x17506D
```

期望: stdout 输出 "hello world", trace 包含完整基本块序列, 程序正常退出。

## 文件变更清单

| 文件 | 操作 |
|------|------|
| `vmp_tracer/block_patcher.h` | 新增 |
| `vmp_tracer/block_patcher.cpp` | 新增 |
| `vmp_tracer/jit_compiler.cpp` | 重写 (删除 ~1800 行 handler) |
| `vmp_tracer/jit_compiler.h` | 修改 |
| `vmp_tracer/execution_engine.h` | 修改 |
| `vmp_tracer/execution_engine.cpp` | 修改 |
| `vmp_tracer/jit_common.cpp` | 精简 |
| `vmp_tracer/trace_callback.h` | 修改 (新增 TraceAfterBlock) |
| `vmp_tracer/trace_callback.cpp` | 修改 |
| `vmp_tracer/CMakeLists.txt` | 修改 (添加 block_patcher.cpp) |
| `test_x64/main.cpp` | 重写测试 |
| `.opencode/plans/second-milestone.md` | 删除 |

## 风险

| 风险 | 缓解 |
|------|------|
| RIP-relative 重定位遗漏指令 | Zydis 枚举 memory operand + RIP base |
| GS segment 导致 VMP 退出 | 先标记限制，后续 wrgsbase |
| 出口跳板条件码错误 | 复用 jit_cond.h 的条件评估逻辑 |
| 寄存器恢复 bug | 每 phase 独立测试 |
