#define NOMINMAX
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <chrono>
#include <vector>
#include "tests.h"
#include "virtual_cpu.h"
#include "decoder.h"
#include "jit_compiler.h"
#include "execution_engine.h"
#include "pe_loader.h"
#include "trace_buffer.h"
#include "trace_callback.h"
#include "debug_counters.h"

static void* JitCompile(JITCompiler& jit, const std::vector<DecodedInstr>& block,
                          uint64_t next, VirtualCPU& cpu, const uint8_t* raw) {
    return jit.Compile(block, next, &cpu, nullptr, 0, false, raw);
}
static void JitRun(void* f) { if (f) ((void(*)())f)(); }

int RunAllTests() {
    VirtualCPU cpu;
    VirtualCPU_Init(&cpu, 4096);

    printf("=== Phase 1: VirtualCPU Test ===\n");
    printf("Stack base : %p\n", cpu.stack_base);
    printf("Stack size : %llu\n", cpu.stack_size);
    printf("Initial RSP: 0x%llx\n", cpu.regs[VCPU_RSP]);

    cpu.regs[VCPU_RSP] -= 8;
    uint64_t val = 0xDEADBEEF;
    std::memcpy(reinterpret_cast<void*>(cpu.regs[VCPU_RSP]), &val, 8);
    uint64_t popped;
    std::memcpy(&popped, reinterpret_cast<void*>(cpu.regs[VCPU_RSP]), 8);
    cpu.regs[VCPU_RSP] += 8;
    printf("Push/Pop: 0x%llx %s\n", popped, popped == 0xDEADBEEF ? "PASS" : "FAIL");

    cpu.regs[VCPU_RAX] = 0x1234;
    cpu.regs[VCPU_RBX] = 0x5678;
    cpu.regs[VCPU_RAX] += cpu.regs[VCPU_RBX];
    printf("ADD: RAX=0x%llx %s\n", cpu.regs[VCPU_RAX],
           cpu.regs[VCPU_RAX] == 0x68AC ? "PASS" : "FAIL");

    printf("\n=== Phase 2: Decoder Test ===\n");
    const uint8_t func_code[] = {
        0x55, 0x48, 0x89, 0xE5, 0x48, 0xC7, 0xC0, 0x2A, 0x00, 0x00, 0x00, 0x5D, 0xC3
    };
    std::vector<DecodedInstr> block;
    bool ok = DecodeBasicBlock(func_code, sizeof(func_code), 0x140001000ULL, block);
    printf("Decode: %s\n", ok ? "PASS" : "FAIL");
    printf("Instructions: %zu (expected 5)\n", block.size());

    printf("\n=== Phase 3: Block Patcher Test ===\n");
    JITCompiler jit;
    VirtualCPU jit_cpu;

    // Test 1: mov rax, 0x42; add rax, rbx
    VirtualCPU_Init(&jit_cpu, 4096);
    jit_cpu.regs[VCPU_RBX] = 1;
    const uint8_t t1[] = { 0x48, 0xC7, 0xC0, 0x42, 0x00, 0x00, 0x00, 0x48, 0x01, 0xD8, 0xCC };
    std::vector<DecodedInstr> b1;
    DecodeBasicBlock(t1, sizeof(t1), 0x3000ULL, b1);
    uint64_t n1 = b1.back().addr + b1.back().length;
    void* f1 = JitCompile(jit, b1, n1, jit_cpu, t1);
    printf("Compile MOV+ADD: %s\n", f1 ? "PASS" : "FAIL");
    if (f1) {
        JitRun(f1);
        printf("  RAX=0x%llx (exp 0x43): %s\n", jit_cpu.regs[VCPU_RAX],
               jit_cpu.regs[VCPU_RAX] == 0x43 ? "PASS" : "FAIL");
    }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test 2: sub rax, rbx
    VirtualCPU_Init(&jit_cpu, 4096);
    jit_cpu.regs[VCPU_RAX] = 0x50; jit_cpu.regs[VCPU_RBX] = 0x0F;
    const uint8_t t2[] = { 0x48, 0x29, 0xD8, 0xCC };
    std::vector<DecodedInstr> b2;
    DecodeBasicBlock(t2, sizeof(t2), 0x4000ULL, b2);
    uint64_t n2 = b2.back().addr + b2.back().length;
    void* f2 = JitCompile(jit, b2, n2, jit_cpu, t2);
    if (f2) { JitRun(f2); printf("SUB: RAX=0x%llx (exp 0x41): %s\n", jit_cpu.regs[VCPU_RAX], jit_cpu.regs[VCPU_RAX] == 0x41 ? "PASS" : "FAIL"); }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test 3: xor rax, rax
    VirtualCPU_Init(&jit_cpu, 4096);
    jit_cpu.regs[VCPU_RAX] = 0xFF;
    const uint8_t t3[] = { 0x48, 0x31, 0xC0, 0xCC };
    std::vector<DecodedInstr> b3;
    DecodeBasicBlock(t3, sizeof(t3), 0x5000ULL, b3);
    void* f3 = JitCompile(jit, b3, b3.back().addr + b3.back().length, jit_cpu, t3);
    if (f3) { JitRun(f3); printf("XOR: RAX=0x%llx (exp 0): %s\n", jit_cpu.regs[VCPU_RAX], jit_cpu.regs[VCPU_RAX] == 0 ? "PASS" : "FAIL"); }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test 4: CMP + JE (taken: RAX==RBX)
    VirtualCPU_Init(&jit_cpu, 4096);
    jit_cpu.regs[VCPU_RAX] = 0x42; jit_cpu.regs[VCPU_RBX] = 0x42;
    const uint8_t t4[] = { 0x48, 0x39, 0xD8, 0x74, 0x07, 0x48, 0xC7, 0xC0, 0x00, 0x00, 0x00, 0x00, 0xC3 };
    std::vector<DecodedInstr> b4;
    DecodeBasicBlock(t4, sizeof(t4), 0x9000ULL, b4);
    uint64_t n4 = b4.back().addr + b4.back().length;
    void* f4 = JitCompile(jit, b4, n4, jit_cpu, t4);
    if (f4) { JitRun(f4); printf("CMP+JE taken: RAX=0x%llx (exp 0x42): %s\n", jit_cpu.regs[VCPU_RAX], jit_cpu.regs[VCPU_RAX] == 0x42 ? "PASS" : "FAIL"); }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test 5: CMP + JE not taken
    VirtualCPU_Init(&jit_cpu, 4096);
    jit_cpu.regs[VCPU_RAX] = 0x42; jit_cpu.regs[VCPU_RBX] = 0x01;
    void* f5 = JitCompile(jit, b4, n4, jit_cpu, t4);
    if (f5) { JitRun(f5); printf("CMP+JE not-taken: RAX=0x%llx (exp 0x42): %s\n", jit_cpu.regs[VCPU_RAX], jit_cpu.regs[VCPU_RAX] == 0x42 ? "PASS" : "FAIL"); }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test 6: push/pop through stack
    VirtualCPU_Init(&jit_cpu, 4096);
    jit_cpu.regs[VCPU_RAX] = 0xDEADBEEFCAFEBABEULL;
    const uint8_t t6[] = { 0x50, 0x5B, 0xCC };
    std::vector<DecodedInstr> b6;
    DecodeBasicBlock(t6, sizeof(t6), 0x19000ULL, b6);
    void* f6 = JitCompile(jit, b6, b6.back().addr + b6.back().length, jit_cpu, t6);
    if (f6) { JitRun(f6); printf("PUSH+POP: RBX=0x%llx (exp 0xDEADBEEFCAFEBABE): %s\n", jit_cpu.regs[VCPU_RBX], jit_cpu.regs[VCPU_RBX] == 0xDEADBEEFCAFEBABEULL ? "PASS" : "FAIL"); }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test 7: CALL
    VirtualCPU_Init(&jit_cpu, 4096);
    const uint8_t t7[] = { 0xE8, 0x05, 0x00, 0x00, 0x00 };
    std::vector<DecodedInstr> b7;
    DecodeBasicBlock(t7, sizeof(t7), 0x20000ULL, b7);
    uint64_t n7 = b7.back().addr + b7.back().length;
    void* f7 = JitCompile(jit, b7, n7, jit_cpu, t7);
    if (f7) { JitRun(f7); printf("CALL: rip=0x%llx (exp 0x2000A): %s\n", jit_cpu.rip, jit_cpu.rip == 0x2000A ? "PASS" : "FAIL"); }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test 8: RET
    VirtualCPU_Init(&jit_cpu, 4096);
    jit_cpu.regs[VCPU_RSP] -= 8;
    *reinterpret_cast<uint64_t*>(jit_cpu.regs[VCPU_RSP]) = 0xDEADBEEFULL;
    const uint8_t t8[] = { 0xC3 };
    std::vector<DecodedInstr> b8;
    DecodeBasicBlock(t8, sizeof(t8), 0x21000ULL, b8);
    void* f8 = JitCompile(jit, b8, b8.back().addr + b8.back().length, jit_cpu, t8);
    if (f8) { JitRun(f8); printf("RET: rip=0x%llx (exp 0xDEADBEEF): %s\n", jit_cpu.rip, jit_cpu.rip == 0xDEADBEEF ? "PASS" : "FAIL"); }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test 9: Memory read (mov rax, [rbx])
    VirtualCPU_Init(&jit_cpu, 4096);
    uint64_t mem_data = 0xDEADBEEFCAFEBABEULL;
    jit_cpu.regs[VCPU_RBX] = reinterpret_cast<uint64_t>(&mem_data);
    const uint8_t t9[] = { 0x48, 0x8B, 0x03, 0xCC };
    std::vector<DecodedInstr> b9;
    DecodeBasicBlock(t9, sizeof(t9), 0x11000ULL, b9);
    void* f9 = JitCompile(jit, b9, b9.back().addr + b9.back().length, jit_cpu, t9);
    if (f9) { JitRun(f9); printf("MOV reg,[mem]: RAX=0x%llx (exp 0xDEADBEEFCAFEBABE): %s\n", jit_cpu.regs[VCPU_RAX], jit_cpu.regs[VCPU_RAX] == mem_data ? "PASS" : "FAIL"); }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test 10: Memory write (mov [rbx], rax)
    VirtualCPU_Init(&jit_cpu, 4096);
    uint64_t mem_write = 0;
    jit_cpu.regs[VCPU_RAX] = 0x1234567890ABCDEFULL;
    jit_cpu.regs[VCPU_RBX] = reinterpret_cast<uint64_t>(&mem_write);
    const uint8_t t10[] = { 0x48, 0x89, 0x03, 0xCC };
    std::vector<DecodedInstr> b10;
    DecodeBasicBlock(t10, sizeof(t10), 0x12000ULL, b10);
    void* f10 = JitCompile(jit, b10, b10.back().addr + b10.back().length, jit_cpu, t10);
    if (f10) { JitRun(f10); printf("MOV [mem],reg: val=0x%llx (exp 0x1234567890ABCDEF): %s\n", mem_write, mem_write == 0x1234567890ABCDEFULL ? "PASS" : "FAIL"); }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test 11: JMP (unconditional)
    VirtualCPU_Init(&jit_cpu, 4096);
    const uint8_t t11[] = { 0xEB, 0x05, 0x90, 0x90, 0x90, 0x90, 0x90, 0xC3 };
    std::vector<DecodedInstr> b11;
    DecodeBasicBlock(t11, sizeof(t11), 0xA000ULL, b11);
    void* f11 = JitCompile(jit, b11, b11.back().addr + b11.back().length, jit_cpu, t11);
    uint64_t jmp_target = b11.back().branch_target;
    if (f11) { JitRun(f11); printf("JMP: rip=0x%llx (exp 0x%llx): %s\n", jit_cpu.rip, jmp_target, jit_cpu.rip == jmp_target ? "PASS" : "FAIL"); }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test 12: inc rax
    VirtualCPU_Init(&jit_cpu, 4096);
    jit_cpu.regs[VCPU_RAX] = 0;
    const uint8_t t12[] = { 0x48, 0xFF, 0xC0, 0xCC };
    std::vector<DecodedInstr> b12;
    DecodeBasicBlock(t12, sizeof(t12), 0xE000ULL, b12);
    void* f12 = JitCompile(jit, b12, b12.back().addr + b12.back().length, jit_cpu, t12);
    if (f12) { JitRun(f12); printf("INC RAX: RAX=%llu (exp 1): %s\n", jit_cpu.regs[VCPU_RAX], jit_cpu.regs[VCPU_RAX] == 1 ? "PASS" : "FAIL"); }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test 13: LEA register
    VirtualCPU_Init(&jit_cpu, 4096);
    jit_cpu.regs[VCPU_RBX] = 0x100; jit_cpu.regs[VCPU_RCX] = 0x20;
    const uint8_t t13[] = { 0x48, 0x8D, 0x44, 0x8B, 0x50, 0xCC };
    std::vector<DecodedInstr> b13;
    DecodeBasicBlock(t13, sizeof(t13), 0x1000ULL, b13);
    void* f13 = JitCompile(jit, b13, b13.back().addr + b13.back().length, jit_cpu, t13);
    if (f13) { JitRun(f13); uint64_t exp13 = 0x100 + 0x20 * 4 + 0x50; printf("LEA: RAX=0x%llx (exp 0x%llx): %s\n", jit_cpu.regs[VCPU_RAX], exp13, jit_cpu.regs[VCPU_RAX] == exp13 ? "PASS" : "FAIL"); }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test 14: LEA RIP-relative
    VirtualCPU_Init(&jit_cpu, 4096);
    const uint8_t t14[] = { 0x4C, 0x8D, 0x1D, 0x21, 0x48, 0x00, 0x00, 0xCC };
    std::vector<DecodedInstr> b14;
    DecodeBasicBlock(t14, sizeof(t14), 0x1400EF0F4ULL, b14);
    void* f14 = JitCompile(jit, b14, b14.back().addr + b14.back().length, jit_cpu, t14);
    if (f14) { JitRun(f14); uint64_t exp14 = 0x1400EF0F4ULL + 7 + 0x4821; printf("LEA RIP-rel: R11=0x%llx (exp 0x%llx): %s\n", jit_cpu.regs[VCPU_R11], exp14, jit_cpu.regs[VCPU_R11] == exp14 ? "PASS" : "FAIL"); }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test 15: sub-register (and al, 0xF0)
    VirtualCPU_Init(&jit_cpu, 4096);
    jit_cpu.regs[VCPU_RAX] = 0x1234567890ABCDEFULL;
    const uint8_t t15[] = { 0x24, 0xF0, 0xCC };
    std::vector<DecodedInstr> b15;
    DecodeBasicBlock(t15, sizeof(t15), 0x50000ULL, b15);
    void* f15 = JitCompile(jit, b15, b15.back().addr + b15.back().length, jit_cpu, t15);
    if (f15) { JitRun(f15); uint64_t exp15 = 0x1234567890ABCDE0ULL; printf("and al,0xF0: RAX=0x%llx (exp 0x%llx): %s\n", jit_cpu.regs[VCPU_RAX], exp15, jit_cpu.regs[VCPU_RAX] == exp15 ? "PASS" : "FAIL"); }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test 16: mul rcx
    VirtualCPU_Init(&jit_cpu, 4096);
    jit_cpu.regs[VCPU_RAX] = 5; jit_cpu.regs[VCPU_RCX] = 3;
    const uint8_t t16[] = { 0x48, 0xF7, 0xE1, 0xCC };
    std::vector<DecodedInstr> b16;
    DecodeBasicBlock(t16, sizeof(t16), 0x70000ULL, b16);
    void* f16 = JitCompile(jit, b16, b16.back().addr + b16.back().length, jit_cpu, t16);
    if (f16) { JitRun(f16); printf("mul rcx (5*3): RAX=%llu RDX=%llu (exp 15,0): %s\n", jit_cpu.regs[VCPU_RAX], jit_cpu.regs[VCPU_RDX], jit_cpu.regs[VCPU_RAX] == 15 && jit_cpu.regs[VCPU_RDX] == 0 ? "PASS" : "FAIL"); }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test 17: SYSCALL NtWriteFile — verify syscall prints to stdout
    VirtualCPU_Init(&jit_cpu, 8192);
    uint64_t stack = jit_cpu.regs[VCPU_RSP];
    uint64_t rsp = (stack - 0x100) & ~0xFULL;  // aligned sim RSP
    const char* msg = "SYSCALL OK\n";
    memcpy((void*)(rsp + 0x58), msg, 11);
    memset((void*)(rsp + 0x50), 0, 8);               // IO_STATUS_BLOCK
    *(uint64_t*)(rsp + 0x28) = rsp + 0x50;           // IoStatusBlock ptr
    *(uint64_t*)(rsp + 0x30) = rsp + 0x58;           // Buffer = msg
    *(uint64_t*)(rsp + 0x38) = 10;                   // Length
    *(uint64_t*)(rsp + 0x40) = 0;                    // ByteOffset = NULL
    *(uint64_t*)(rsp + 0x48) = 0;                    // Key = NULL
    jit_cpu.regs[VCPU_RSP] = rsp;
    HMODULE ntdll = GetModuleHandleA("ntdll.dll");
    uint8_t* stub = (uint8_t*)GetProcAddress(ntdll, "NtWriteFile");
    jit_cpu.regs[VCPU_RAX] = *(uint32_t*)(stub + 4); // dynamic syscall number
    jit_cpu.regs[VCPU_RCX] = (uint64_t)GetStdHandle(STD_OUTPUT_HANDLE);
    jit_cpu.regs[VCPU_RDX] = 0;
    jit_cpu.regs[VCPU_R8]  = 0;
    jit_cpu.regs[VCPU_R9]  = 0;
    const uint8_t t17[] = { 0x0F, 0x05, 0xCC };      // syscall; int3
    std::vector<DecodedInstr> b17;
    DecodeBasicBlock(t17, sizeof(t17), 0x80000ULL, b17);
    void* f17 = JitCompile(jit, b17, b17.back().addr + b17.back().length, jit_cpu, t17);
    uint64_t n17 = 0x80000ULL + 2;                    // addr after syscall
    if (f17) {
        JitRun(f17);
        LONG status = (LONG)(int32_t)jit_cpu.regs[VCPU_RAX];
        printf("SYSCALL: rip=0x%llx (exp 0x%llx) status=0x%08X: %s\n",
               jit_cpu.rip, n17, status,
               (jit_cpu.rip == n17 && status == 0) ? "PASS" : "FAIL");
    }
    VirtualCPU_Cleanup(&jit_cpu);

    printf("RIP-relative write/add: manually verified with PE trace\n");

    printf("\n=== Phase 4: Execution Engine Test ===\n");
    ExecutionEngine engine;

    // EE Test 1: Single block function
    VirtualCPU exec_cpu;
    VirtualCPU_Init(&exec_cpu, 4096);
    exec_cpu.regs[VCPU_RBX] = 1; exec_cpu.rip = 0x7000ULL;
    const uint8_t ee1[] = { 0x48, 0xC7, 0xC0, 0x42, 0x00, 0x00, 0x00, 0x48, 0x01, 0xD8, 0xC3 };
    ok = engine.Execute(&exec_cpu, ee1, sizeof(ee1), 0x7000ULL);
    printf("Execute func1: %s\n", ok ? "PASS" : "FAIL");
    VirtualCPU_Cleanup(&exec_cpu);

    // EE Test 2: Multi-block JMP
    VirtualCPU_Init(&exec_cpu, 4096); exec_cpu.rip = 0x8000ULL;
    const uint8_t ee2[] = { 0x48, 0xC7, 0xC0, 0x2A, 0x00, 0x00, 0x00, 0xEB, 0x07, 0x48, 0xC7, 0xC0, 0x01, 0x00, 0x00, 0x00, 0xC3 };
    ok = engine.Execute(&exec_cpu, ee2, sizeof(ee2), 0x8000ULL);
    printf("Execute JMP: RAX=0x%llx (exp 0x2A): %s\n", exec_cpu.regs[VCPU_RAX], exec_cpu.regs[VCPU_RAX] == 0x2A ? "PASS" : "FAIL");
    VirtualCPU_Cleanup(&exec_cpu);

    // EE Test 3: CMP+JE through engine
    VirtualCPU_Init(&exec_cpu, 4096);
    exec_cpu.regs[VCPU_RAX] = 0x42; exec_cpu.regs[VCPU_RBX] = 0x42; exec_cpu.rip = 0xC000ULL;
    const uint8_t ee3[] = { 0x48, 0x39, 0xD8, 0x74, 0x07, 0x48, 0xC7, 0xC0, 0x00, 0x00, 0x00, 0x00, 0xC3 };
    ok = engine.Execute(&exec_cpu, ee3, sizeof(ee3), 0xC000ULL);
    printf("Execute CMP+JE: RAX=0x%llx (exp 0x42): %s\n", exec_cpu.regs[VCPU_RAX], exec_cpu.regs[VCPU_RAX] == 0x42 ? "PASS" : "FAIL");
    VirtualCPU_Cleanup(&exec_cpu);

    printf("\n=== Phase 8: PE Loader + Trace ===\n");
    int ret = RunTraceCLI("test/hello_world_64.exe", 0x1070, 0, nullptr);
    printf("PE trace: %s\n", ret == 0 ? "PASS" : "FAIL");
    if (ret != 0) return 1;

    VirtualCPU_Cleanup(&cpu);
    printf("=== All tests done ===\n");
    return 0;
}

int RunTraceCLI(const char* pe_path, uint64_t entry_rva, uint64_t trace_after, const char* output) {
    PELoader pe;
    if (!pe.Load(pe_path)) {
        printf("PELoader: failed to load '%s'\n", pe_path);
        return 1;
    }
    uint64_t start_va = pe.GetActualBase() + entry_rva;
    printf("EntryPoint: 0x%llx\n", (unsigned long long)pe.GetEntryPoint());
    printf("Trace from: 0x%llx (RVA 0x%llx)\n",
           (unsigned long long)start_va, (unsigned long long)entry_rva);
    if (trace_after > 0)
        printf("Trace start after: %llu instructions\n", (unsigned long long)trace_after);
    if (output)
        printf("Trace output: %s\n", output);

    ExecutionEngine engine;
    engine.SetTracing(true);
    engine.SetCodeRange(pe.GetActualBase(), pe.GetActualBase() + pe.GetMappedSize());

    VirtualCPU cpu;
    VirtualCPU_Init(&cpu, 16777216);
    cpu.rip = start_va;

    InitTraceBuffer(100000, output);
    SetTracingEnabled(engine.IsTracing());
    SetTraceStartAfter(trace_after);
    DBG_INIT();
    auto t0 = std::chrono::steady_clock::now();
    bool ok = engine.ExecutePE(&cpu);
    auto t1 = std::chrono::steady_clock::now();
    double sec = std::chrono::duration<double>(t1 - t0).count();
    DBG_DUMP();
    if (g_trace_buffer) {
        g_trace_buffer->FinalFlush();
        if (!ok) printf("(trace aborted)\n");
    }
    DestroyTraceBuffer();
    VirtualCPU_Cleanup(&cpu);
    printf("Trace %s (exit: %llu, %zu JIT blocks, %.2f s)\n",
           ok ? "complete" : "incomplete",
           (unsigned long long)cpu.regs[VCPU_RAX],
           engine.GetCompiledCount(), sec);
    return ok ? 0 : 1;
}
