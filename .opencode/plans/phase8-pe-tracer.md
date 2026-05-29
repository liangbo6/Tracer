# Phase 8: PE Loader + NativeBridge + hello_world_64.exe Tracing

## 文件创建

### 1. `vmp_tracer/pe_loader.h`

```cpp
#pragma once
#include <cstdint>
#include <vector>
#include <string>

class PELoader {
public:
    PELoader();
    ~PELoader();
    bool Load(const char* path);
    bool LoadFromBuffer(const uint8_t* data, size_t size);
    uint64_t GetEntryPoint() const;
    uint64_t GetImageBase() const;
    uint64_t GetActualBase() const;
    bool IsInRange(uint64_t va) const;
    const uint8_t* GetPointer(uint64_t va) const;
    uint64_t ReadPointer(uint64_t va) const;
private:
    struct Range { uint64_t base, end; };
    struct Section { uint32_t vaddr, vsize, roff, rsize, characteristics; };
    bool ParseHeaders(const uint8_t* data, size_t size);
    bool MapSections(const uint8_t* data, size_t size);
    bool ResolveImports(const uint8_t* data, size_t size);
    bool ApplyRelocations(const uint8_t* data, size_t size);
    uint8_t* mapped_base_;
    size_t mapped_size_;
    uint64_t image_base_, actual_base_, entry_point_;
    std::vector<Range> code_ranges_, all_ranges_;
    std::vector<Section> sections_;
};
```

### 2. `vmp_tracer/pe_loader.cpp`

核心功能：
- `ParseHeaders`: DOS头 → e_lfanew → PE头 → 区段表（使用正确偏移: PE32+ 可选头大小240字节，数据目录从oh+112开始）
- `MapSections`: `VirtualAlloc` 在 `image_base` 分配 `SizeOfImage` 内存(`MEM_RESERVE|MEM_COMMIT`, `PAGE_EXECUTE_READWRITE`)，如占用则 `VirtualAlloc(NULL, ...)` 获取任意地址，保存 `actual_base_`；将每个区段从文件偏移 `roff` 复制到 `actual_base_ + vaddr`
- `ResolveImports`: 遍历导入表 → `LoadLibraryA` + `GetProcAddress` → 写入 IAT
- `ApplyRelocations`: 计算 `delta = actual_base_ - image_base_`，对 `.reloc` 中的每项 `IMAGE_REL_BASED_DIR64` 进行 `*(uint64_t*)(actual_base_ + addr) += delta`
- `IsInRange`: 检查 VA 是否在 `actual_base_ + section.vaddr` 到 `actual_base_ + section.vaddr + section.vsize` 范围内
- `GetPointer`: 返回 `(const uint8_t*)(actual_base_ + (va - image_base_))`

### 3. `vmp_tracer/native_bridge.h`

```cpp
#pragma once
#include <cstdint>
#include <unordered_map>

struct VirtualCPU;

class NativeBridge {
public:
    using NativeCallFunc = void (*)(VirtualCPU* cpu);
    NativeBridge();
    ~NativeBridge();
    bool HandleCall(VirtualCPU* cpu, uint64_t target_va);
    void SetCodeRange(uint64_t base, uint64_t end);
    bool IsInRange(uint64_t va) const;
private:
    NativeCallFunc GetOrCreateTrampoline(uint64_t target);
    std::unordered_map<uint64_t, NativeCallFunc> trampolines_;
    void* rt_; // asmjit::JitRuntime
    uint64_t code_base_, code_end_;
};
```

### 4. `vmp_tracer/native_bridge.cpp`

核心功能：
- `HandleCall`: 检查 `target_va` → 若在外部 DLL 地址范围 → 调用 trampoline
- Trampoline JIT 代码（使用 AsmJit）：

```asm
; rcx = VirtualCPU*
push r12, r13, r14, r15
mov r15, rcx              ; 保存 VirtualCPU*
mov r14, target_addr      ; 嵌入目标地址

; 从 VirtualCPU 加载寄存器
mov rcx,  [r15 + 1*8]    ; RCX = 第一参数
mov rdx,  [r15 + 2*8]    ; RDX = 第二参数
mov r8,   [r15 + 8*8]    ; R8  = 第三参数
mov r9,   [r15 + 9*8]    ; R9  = 第四参数
; (不加载 RSP — 使用真实栈)
sub rsp, 0x28             ; 影子空间 + 对齐
call r14                  ; 调用 DLL 函数
add rsp, 0x28

; 保存易失寄存器回 VirtualCPU
mov [r15 + 0*8],  rax    ; 返回值
mov [r15 + 1*8],  rcx
mov [r15 + 2*8],  rdx
mov [r15 + 8*8],  r8
mov [r15 + 9*8],  r9

; 弹出模拟返回地址，设 cpu->rip
mov rax, [r15 + 4*8]     ; rax = 模拟 RSP
mov rcx, [rax]            ; rcx = 返回地址
mov [r15 + 16*8], rcx    ; cpu->rip = 返回地址 (regs + 1*8 = rip offset)
add rax, 8
mov [r15 + 4*8], rax     ; 模拟 RSP += 8

pop r15, r14, r13, r12
ret
```

### 5. `vmp_tracer/jit_compiler.cpp` 修改

在 `static void EmitCallDirect` 之后新增间接调用处理：

```cpp
static void EmitCallIndirect(Assembler& a, const DecodedInstr& instr, uint64_t next_rip) {
    // 压返回地址到模拟栈
    a.mov(rdx, VReg(VCPU_RSP));
    a.sub(rdx, 8);
    a.mov(VReg(VCPU_RSP), rdx);
    a.mov(rax, next_rip);
    a.mov(qword_ptr(rdx), rax);

    // 读取函数指针
    if (instr.op_types[0] == 1 && instr.reg_ids[0] >= 0) {
        // call reg — 从寄存器读取
        a.mov(rax, VReg(instr.reg_ids[0]));
    } else if (instr.op_types[0] == 2) {
        // call [mem] — 计算地址后本地解引用
        // RIP-relative: addr = instr.addr + instr.length + mem_disp
        uint64_t ptr_addr = instr.addr + instr.length + static_cast<uint64_t>(instr.mem_disp);
        a.mov(rax, qword_ptr(ptr_addr));
    } else {
        // 未知，默认设 rip=0（停止）
        a.xor_(eax, eax);
    }
    a.mov(ptr(rcx, static_cast<int>(kRipOffset)), rax);
    a.ret();
}
```

在 `Compile` 中修改调用逻辑：
```cpp
} else if (last.is_call) {
    if (last.branch_target != 0) {
        EmitCallDirect(a, last, next_rip);
    } else {
        EmitCallIndirect(a, last, next_rip);
    }
}
```

### 6. `vmp_tracer/execution_engine.h` 修改

添加 `NativeBridge` 成员和外部地址处理：
```cpp
class NativeBridge;
...
    void SetCodeRange(uint64_t base, uint64_t end);
    bool IsInCodeRange(uint64_t va) const;
private:
    ...
    NativeBridge* native_bridge_;
    uint64_t code_base_, code_end_;
```

### 7. `vmp_tracer/execution_engine.cpp` 修改

Execute 循环改为能处理外部地址：
```cpp
bool ExecutionEngine::Execute(VirtualCPU* cpu, ...) {
    while (true) {
        if (cpu->rip >= code_base_ && cpu->rip < code_end_) {
            // 原有 JIT 编译 + 执行逻辑
            // ...
            func(cpu);
        } else if (cpu->rip != 0) {
            // 外部地址（导入函数调用）
            if (!native_bridge_->HandleCall(cpu, cpu->rip)) break;
        } else {
            break; // rip=0 → 停止
        }
    }
    return true;
}
```

### 8. `test_x64/main.cpp` 添加 Phase 8 测试

```cpp
// Phase 8: PE Loader + Trace
{
    PELoader pe;
    if (!pe.Load("test_x64/hello_world_64.exe")) {
        printf("PE Load: FAIL\n");
        return 1;
    }
    printf("PE Load: PASS\n");
    printf("  EntryPoint: 0x%llx\n", pe.GetEntryPoint());
    printf("  ImageBase: 0x%llx\n", pe.GetImageBase());
    printf("  ActualBase: 0x%llx\n", pe.GetActualBase());

    ExecutionEngine trace_engine;
    trace_engine.SetCodeRange(pe.GetActualBase(), pe.GetActualBase() + 0x10000);
    trace_engine.SetTracing(true);

    VirtualCPU cpu;
    VirtualCPU_Init(&cpu, 8192);
    cpu.rip = pe.GetEntryPoint();

    trace_engine.Execute(&cpu, nullptr, 0, pe.GetActualBase());
    VirtualCPU_Cleanup(&cpu);
}
```

### 9. `vmp_tracer/CMakeLists.txt` 添加新文件

```cmake
add_library(vmtracer STATIC
    ...
    pe_loader.cpp
    native_bridge.cpp
)
```

### 10. `test_x64/CMakeLists.txt` 链接所需库

可能需要链接 `onecore.lib` 或 `onecoreuap.lib` 以支持 `LoadLibraryA`，或直接使用 `kernel32.lib`（默认已链接）。

## 实施顺序

1. 创建 `pe_loader.h` + `pe_loader.cpp`（PE解析 + 区段映射 + 导入解析）
2. 创建 `native_bridge.h` + `native_bridge.cpp`（JIT trampoline）
3. 修改 `jit_compiler.cpp`（添加 `EmitCallIndirect`）
4. 修改 `execution_engine.h` + `.cpp`（添加 NativeBridge 集成和代码范围检测）
5. 修改 `CMakeLists.txt`
6. 在 `test_x64/main.cpp` 添加 Phase 8 测试
7. Build + 测试 + 调试
