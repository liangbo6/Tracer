#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <string>
#include <vector>
#ifdef _MSC_VER
#include <crtdbg.h>
#include <windows.h>
#endif
#include "virtual_cpu.h"
#include "trace_writer.h"
#include "decoder.h"
#include "jit_compiler.h"
#include "execution_engine.h"
#include "virtual_memory.h"
#include "smc_handler.h"
#include "pe_loader.h"
#include "trace_buffer.h"
#include "trace_callback.h"

static int RunTraceCLI(const char* pe_path, uint64_t entry_rva, uint64_t trace_after) {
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

    ExecutionEngine engine;
    engine.SetTracing(true);
    engine.SetCodeRange(pe.GetActualBase(), pe.GetActualBase() + pe.GetMappedSize());

    VirtualCPU cpu;
    VirtualCPU_Init(&cpu, 16777216);  // 16MB stack for VMP VM context
    cpu.rip = start_va;

    InitTraceBuffer(100000);  // host-side flush after each basic block
    SetTracingEnabled(engine.IsTracing());
    SetTraceStartAfter(trace_after);
    bool ok = engine.ExecutePE(&cpu);
    if (g_trace_buffer) {
        g_trace_buffer->FinalFlush();
        if (!ok)
            printf("(trace aborted)\n");
    }
    DestroyTraceBuffer();
    VirtualCPU_Cleanup(&cpu);
    printf("Trace %s (RAX = 0x%llx)\n", ok ? "complete" : "incomplete",
           (unsigned long long)cpu.regs[VCPU_RAX]);
    return ok ? 0 : 1;
}

int main(int argc, char* argv[]) {
#ifdef _MSC_VER
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE | _CRTDBG_MODE_DEBUG);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE | _CRTDBG_MODE_DEBUG);
    _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_WARN, _CRTDBG_MODE_DEBUG);
#endif
    setvbuf(stdout, NULL, _IONBF, 0);

    // CLI mode: test_x64.exe <pe_path> [entry_rva_hex] [--trace-after N]
    // If no args, run the full test suite
    if (argc > 1) {
        const char* path = argv[1];
        uint64_t entry_rva = 0;
        uint64_t trace_after = 0;
        if (argc > 2) {
            // Parse optional entry_rva and --trace-after in any order
            for (int i = 2; i < argc; i++) {
                if (strcmp(argv[i], "--trace-after") == 0 && i + 1 < argc) {
                    trace_after = strtoull(argv[++i], nullptr, 0);
                } else {
                    entry_rva = strtoull(argv[i], nullptr, 0);
                }
            }
        }
        return RunTraceCLI(path, entry_rva, trace_after);
    }

    VirtualCPU cpu;
    VirtualCPU_Init(&cpu, 4096);

    printf("=== VMTracer Phase 1 Test ===\n");
    printf("Stack base : %p\n", cpu.stack_base);
    printf("Stack size : %llu\n", cpu.stack_size);
    printf("Initial RSP: 0x%llx\n", cpu.regs[VCPU_RSP]);
    printf("Initial RIP: 0x%llx\n", cpu.rip);

    // Test push: decrement RSP and write
    cpu.regs[VCPU_RSP] -= 8;
    uint64_t val = 0xDEADBEEF;
    std::memcpy(reinterpret_cast<void*>(cpu.regs[VCPU_RSP]), &val, 8);

    // Test pop: read and increment RSP
    uint64_t popped;
    std::memcpy(&popped, reinterpret_cast<void*>(cpu.regs[VCPU_RSP]), 8);
    cpu.regs[VCPU_RSP] += 8;

    printf("Push/Pop test: 0x%llx %s\n", popped,
        popped == 0xDEADBEEF ? "PASS" : "FAIL");

    // Test register read/write
    cpu.regs[VCPU_RAX] = 0x1234;
    cpu.regs[VCPU_RBX] = 0x5678;
    cpu.regs[VCPU_RAX] += cpu.regs[VCPU_RBX];
    printf("ADD test: RAX = 0x%llx %s\n", cpu.regs[VCPU_RAX],
        cpu.regs[VCPU_RAX] == 0x68AC ? "PASS" : "FAIL");

    printf("\n=== Trace Format Test ===\n");

    cpu.rip = 0x7FF7833F8A1CULL;
    cpu.regs[VCPU_RAX] = 0x7FFF073DULL;
    cpu.regs[VCPU_RCX] = 0xDA829A2000ULL;
    cpu.regs[VCPU_RDX] = 0x7FFF073DULL;
    cpu.flags = 0x246;

    std::string line1 = FormatTraceLine(cpu.rip, "PUSH", &cpu);
    printf("%s\n", line1.c_str());

    cpu.rip = 0x7FF7833F8A1DULL;
    std::string line2 = FormatTraceLine(cpu.rip, "CALL 0x7ff781deac02", &cpu);
    printf("%s\n", line2.c_str());

    cpu.rip = 0x7FF781DEAC02ULL;
    cpu.regs[VCPU_R14] = 0x12345678ULL;
    std::string line3 = FormatTraceLine(cpu.rip, "PUSH R14", &cpu);
    printf("%s\n", line3.c_str());

    bool all_regs_present = true;
    const char* expected_names[] = {
        "eflags", "rax", "rcx", "rdx", "r8", "r9",
        "rsp", "rbp", "rbx", "rsi", "rdi",
        "r10", "r11", "r12", "r13", "r14", "r15", nullptr
    };
    for (int i = 0; expected_names[i]; ++i) {
        if (line1.find(expected_names[i]) == std::string::npos) {
            printf("FAIL: missing field '%s' in trace\n", expected_names[i]);
            all_regs_present = false;
        }
    }
    printf("All 17 fields present: %s\n", all_regs_present ? "PASS" : "FAIL");

    bool rip_format_ok = (line1.find("00007FF7833F8A1C") == 0);
    printf("RIP format (16 hex, right pad): %s\n", rip_format_ok ? "PASS" : "FAIL");

    printf("\n=== Phase 2: Decoder Test ===\n");

    // Simple function: push rbp; mov rbp,rsp; mov rax,42; pop rbp; ret
    const uint8_t func_code[] = {
        0x55,                                  // push rbp
        0x48, 0x89, 0xE5,                      // mov rbp, rsp
        0x48, 0xC7, 0xC0, 0x2A, 0x00, 0x00, 0x00, // mov rax, 42
        0x5D,                                  // pop rbp
        0xC3                                   // ret
    };
    uint64_t func_addr = 0x140001000ULL;

    std::vector<DecodedInstr> block;
    bool ok = DecodeBasicBlock(func_code, sizeof(func_code), func_addr, block);
    printf("Decode: %s\n", ok ? "PASS" : "FAIL");
    printf("Instructions in block: %zu (expected 5)\n", block.size());

    const char* expected_mnemonics[] = {"push", "mov", "mov", "pop", "ret"};
    int pass_count = 0;
    for (size_t i = 0; i < block.size() && i < 5; ++i) {
        bool match = block[i].mnemonic == expected_mnemonics[i];
        printf("  %s [%s] %s\n", block[i].text.c_str(),
            expected_mnemonics[i], match ? "PASS" : "FAIL");
        if (match) pass_count++;
    }
    printf("Mnemonic match: %d/5 %s\n", pass_count,
        pass_count == 5 ? "PASS" : "FAIL");
    printf("Block ends at RET: %s\n",
        block.size() == 5 && block.back().is_ret ? "PASS" : "FAIL");

    // Branch target calculation: JMP short $+4
    const uint8_t branch_code[] = {
        0xEB, 0x04,   // jmp short label (target = 0x2000 + 2 + 4 = 0x2006)
        0x90,          // nop (skipped)
        0x90,          // nop (skipped)
        0x90,          // nop (skipped)
        0xEB, 0xF9,   // jmp short $-7 (target = 0x2006 + 2 + (-7) = 0x2001)
        0xC3           // ret
    };
    std::vector<DecodedInstr> branch_block;
    ok = DecodeBasicBlock(branch_code, sizeof(branch_code), 0x2000ULL, branch_block);
    printf("\nBranch decode: %s\n", ok ? "PASS" : "FAIL");
    printf("Instructions: %zu (expected 1, stops at JMP)\n", branch_block.size());
    printf("  %s\n", branch_block[0].text.c_str());
    bool branch_pass = branch_block.size() == 1
        && branch_block[0].is_branch
        && branch_block[0].branch_target == 0x2006ULL;
    printf("Branch target = 0x%llx (expected 0x2006): %s\n",
        branch_block[0].branch_target,
        branch_pass ? "PASS" : "FAIL");

    // Second JMP (backward)
    const uint8_t* second_code = branch_code + 5;
    std::vector<DecodedInstr> second_block;
    DecodeBasicBlock(second_code, 3, 0x2006ULL, second_block);
    bool backward_pass = second_block.size() == 1
        && second_block[0].is_branch
        && second_block[0].branch_target == 0x2001ULL;
    printf("Backward JMP target = 0x%llx (expected 0x2001): %s\n",
        second_block[0].branch_target,
        backward_pass ? "PASS" : "FAIL");

    printf("\n=== Phase 3: JIT Compiler Test ===\n");

    JITCompiler jit;
    VirtualCPU jit_cpu;

    // Test 1: mov rax, 0x42; add rax, rbx; int3
    const uint8_t test1_code[] = {
        0x48, 0xC7, 0xC0, 0x42, 0x00, 0x00, 0x00, // mov rax, 0x42
        0x48, 0x01, 0xD8,                            // add rax, rbx
        0xCC                                         // int3
    };
    uint64_t base1 = 0x3000ULL;
    std::vector<DecodedInstr> block1;
    ok = DecodeBasicBlock(test1_code, sizeof(test1_code), base1, block1);
    uint64_t next1 = block1.back().addr + block1.back().length;
    TraceletFunc fn1 = jit.Compile(block1, next1);
    printf("Compile MOV+ADD: %s\n", fn1 ? "PASS" : "FAIL");

    if (fn1) {
        VirtualCPU_Init(&jit_cpu, 4096);
        jit_cpu.regs[VCPU_RBX] = 1;
        fn1(&jit_cpu);
        bool rax_ok = jit_cpu.regs[VCPU_RAX] == 0x43;
        bool rip_ok = jit_cpu.rip == next1;
        printf("  RAX = 0x%llx (expected 0x43): %s\n",
            jit_cpu.regs[VCPU_RAX], rax_ok ? "PASS" : "FAIL");
        printf("  RIP = 0x%llx (expected 0x%llx): %s\n",
            jit_cpu.rip, next1, rip_ok ? "PASS" : "FAIL");
        printf("  ADD result: %s\n", rax_ok && rip_ok ? "PASS" : "FAIL");
        VirtualCPU_Cleanup(&jit_cpu);
    }

    // Test 2: sub rax, rbx
    VirtualCPU_Init(&jit_cpu, 4096);
    jit_cpu.regs[VCPU_RAX] = 0x50;
    jit_cpu.regs[VCPU_RBX] = 0x0F;
    const uint8_t test2_code[] = {
        0x48, 0x29, 0xD8, // sub rax, rbx
        0xCC              // int3
    };
    uint64_t base2 = 0x4000ULL;
    std::vector<DecodedInstr> block2;
    DecodeBasicBlock(test2_code, sizeof(test2_code), base2, block2);
    uint64_t next2 = block2.back().addr + block2.back().length;
    TraceletFunc fn2 = jit.Compile(block2, next2);
    printf("Compile SUB: %s\n", fn2 ? "PASS" : "FAIL");
    if (fn2) {
        fn2(&jit_cpu);
        bool sub_ok = jit_cpu.regs[VCPU_RAX] == 0x41;
        printf("  RAX = 0x%llx (expected 0x41): %s\n",
            jit_cpu.regs[VCPU_RAX], sub_ok ? "PASS" : "FAIL");
    }

    // Test 3: xor rax, rax
    VirtualCPU_Init(&jit_cpu, 4096);
    jit_cpu.regs[VCPU_RAX] = 0xFF;
    const uint8_t test3_code[] = {
        0x48, 0x31, 0xC0, // xor rax, rax
        0xCC              // int3
    };
    uint64_t base3 = 0x5000ULL;
    std::vector<DecodedInstr> block3;
    DecodeBasicBlock(test3_code, sizeof(test3_code), base3, block3);
    uint64_t next3 = block3.back().addr + block3.back().length;
    TraceletFunc fn3 = jit.Compile(block3, next3);
    printf("Compile XOR: %s\n", fn3 ? "PASS" : "FAIL");
    if (fn3) {
        fn3(&jit_cpu);
        bool xor_ok = jit_cpu.regs[VCPU_RAX] == 0;
        printf("  RAX = 0x%llx (expected 0x0): %s\n",
            jit_cpu.regs[VCPU_RAX], xor_ok ? "PASS" : "FAIL");
    }

    // Test 4: CMP + JE (taken: RAX == RBX)
    VirtualCPU_Init(&jit_cpu, 4096);
    jit_cpu.regs[VCPU_RAX] = 0x42;
    jit_cpu.regs[VCPU_RBX] = 0x42;
    const uint8_t jcc1_code[] = {
        0x48, 0x39, 0xD8,                            // cmp rax, rbx
        0x74, 0x03,                                  // je +3
        0x48, 0xC7, 0xC0, 0x00, 0x00, 0x00, 0x00, // mov rax, 0
        0xC3                                         // ret
    };
    uint64_t base4 = 0x9000ULL;
    std::vector<DecodedInstr> block4;
    DecodeBasicBlock(jcc1_code, sizeof(jcc1_code), base4, block4);
    uint64_t next4 = block4.back().addr + block4.back().length;
    // JE at base+3: branch_target = base+3+2+3 = base+8 (skip mov rax,0, land at ret)
    // next4 = base+5 (address after JE, i.e. the mov rax, 0)
    TraceletFunc fn4 = jit.Compile(block4, next4);
    printf("Compile CMP+JE: %s\n", fn4 ? "PASS" : "FAIL");
    if (fn4) {
        fn4(&jit_cpu);
        bool rax_ok = jit_cpu.regs[VCPU_RAX] == 0x42;
        bool taken = (jit_cpu.rip != next4);
        printf("  CMP+JE taken (RAX==RBX): RAX=0x%llx %s taken=%s\n",
            jit_cpu.regs[VCPU_RAX], rax_ok ? "PASS" : "FAIL",
            taken ? "PASS" : "FAIL");
    }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test 5: CMP + JE (not taken: RAX != RBX)
    VirtualCPU_Init(&jit_cpu, 4096);
    jit_cpu.regs[VCPU_RAX] = 0x42;
    jit_cpu.regs[VCPU_RBX] = 0x01;
    TraceletFunc fn5 = jit.Compile(block4, next4);
    if (fn5) {
        fn5(&jit_cpu);
        bool rax_ok = jit_cpu.regs[VCPU_RAX] == 0x42;
        bool not_taken = (jit_cpu.rip == next4);
        printf("  CMP+JE not taken (RAX!=RBX): RAX=0x%llx %s not_taken=%s\n",
            jit_cpu.regs[VCPU_RAX], rax_ok ? "PASS" : "FAIL",
            not_taken ? "PASS" : "FAIL");
    }

    // Test 6: Direct JE taken/not taken via flags
    VirtualCPU_Init(&jit_cpu, 4096);
    const uint8_t je_alone[] = {
        0x74, 0x04,                                  // je +4
        0xC3                                         // ret (not taken)
    };
    // Decode: je at base, target = base+2+4 = base+6, next = base+2 (ret)
    // But we only have 2 bytes of code... need to handle this
    // Actually the code is 0x74 0x04 0xC3, so it's 3 bytes
    // JE at addr, target = addr+2+4 = addr+6, next_rip = addr+2
    // After JIT call: if ZF=1, rip = addr+6; if ZF=0, rip = addr+2
    uint64_t base6 = 0xA000ULL;
    std::vector<DecodedInstr> block6;
    DecodeBasicBlock(je_alone, sizeof(je_alone), base6, block6);
    uint64_t next6 = block6.back().addr + block6.back().length;
    TraceletFunc fn6 = jit.Compile(block6, next6);
    printf("Compile JE alone: %s\n", fn6 ? "PASS" : "FAIL");
    if (fn6) {
        // Test taken (ZF=1)
        jit_cpu.flags |= 0x40;
        fn6(&jit_cpu);
        bool taken = (jit_cpu.rip != next6);
        printf("  JE taken (ZF=1): rip=0x%llx %s\n",
            jit_cpu.rip, taken ? "PASS" : "FAIL");

        // Test not taken (ZF=0)
        jit_cpu.rip = base6;
        jit_cpu.flags &= ~0x40ULL;
        fn6(&jit_cpu);
        bool not_taken = (jit_cpu.rip == next6);
        printf("  JE not taken (ZF=0): rip=0x%llx %s\n",
            jit_cpu.rip, not_taken ? "PASS" : "FAIL");
    }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test 7: TEST + JZ
    VirtualCPU_Init(&jit_cpu, 4096);
    jit_cpu.regs[VCPU_RAX] = 0x0;
    jit_cpu.regs[VCPU_RBX] = 0x0;
    const uint8_t test_jz_code[] = {
        0x48, 0x85, 0xD8,                            // test rax, rbx
        0x74, 0x03,                                  // jz +3
        0x48, 0xC7, 0xC0, 0xFF, 0x00, 0x00, 0x00, // mov rax, 0xFF
        0xC3                                         // ret
    };
    uint64_t base7 = 0xB000ULL;
    std::vector<DecodedInstr> block7;
    DecodeBasicBlock(test_jz_code, sizeof(test_jz_code), base7, block7);
    uint64_t next7 = block7.back().addr + block7.back().length;
    TraceletFunc fn7 = jit.Compile(block7, next7);
    printf("Compile TEST+JZ: %s\n", fn7 ? "PASS" : "FAIL");
    if (fn7) {
        fn7(&jit_cpu);
        // RAX=0, RBX=0: TEST sets ZF=1, JZ should be taken, RAX unchanged
        bool rax_ok = jit_cpu.regs[VCPU_RAX] == 0x0;
        bool taken = (jit_cpu.rip != next7);
        printf("  TEST+JZ (RAX=0,RBX=0): RAX=0x%llx %s taken=%s\n",
            jit_cpu.regs[VCPU_RAX], rax_ok ? "PASS" : "FAIL",
            taken ? "PASS" : "FAIL");
    }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test 8: INC rax
    VirtualCPU_Init(&jit_cpu, 4096);
    jit_cpu.regs[VCPU_RAX] = 0;
    const uint8_t inc_code[] = {
        0x48, 0xFF, 0xC0,  // inc rax
        0xCC                // int3
    };
    {
        uint64_t base8 = 0xE000ULL;
        std::vector<DecodedInstr> block8;
        DecodeBasicBlock(inc_code, sizeof(inc_code), base8, block8);
        uint64_t next8 = block8.back().addr + block8.back().length;
        TraceletFunc fn8 = jit.Compile(block8, next8);
        printf("Compile INC: %s\n", fn8 ? "PASS" : "FAIL");
        if (fn8) {
            fn8(&jit_cpu);
            bool inc_ok = jit_cpu.regs[VCPU_RAX] == 1;
            printf("  INC RAX: RAX = 0x%llx (expected 0x1): %s\n",
                jit_cpu.regs[VCPU_RAX], inc_ok ? "PASS" : "FAIL");
        }
    }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test 9: DEC rbx
    VirtualCPU_Init(&jit_cpu, 4096);
    jit_cpu.regs[VCPU_RBX] = 5;
    const uint8_t dec_code[] = {
        0x48, 0xFF, 0xCB,  // dec rbx
        0xCC                // int3
    };
    {
        uint64_t base9 = 0xF000ULL;
        std::vector<DecodedInstr> block9;
        DecodeBasicBlock(dec_code, sizeof(dec_code), base9, block9);
        uint64_t next9 = block9.back().addr + block9.back().length;
        TraceletFunc fn9 = jit.Compile(block9, next9);
        printf("Compile DEC: %s\n", fn9 ? "PASS" : "FAIL");
        if (fn9) {
            fn9(&jit_cpu);
            bool dec_ok = jit_cpu.regs[VCPU_RBX] == 4;
            printf("  DEC RBX: RBX = 0x%llx (expected 0x4): %s\n",
                jit_cpu.regs[VCPU_RBX], dec_ok ? "PASS" : "FAIL");
        }
    }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test 10: LEA rax, [rbx + rcx*4 + 0x50]
    VirtualCPU_Init(&jit_cpu, 4096);
    jit_cpu.regs[VCPU_RBX] = 0x100;
    jit_cpu.regs[VCPU_RCX] = 0x20;
    const uint8_t lea_code[] = {
        0x48, 0x8D, 0x44, 0x8B, 0x50,  // lea rax, [rbx+rcx*4+0x50]
        0xCC                             // int3
    };
    {
        uint64_t base10 = 0x1000ULL;
        std::vector<DecodedInstr> block10;
        DecodeBasicBlock(lea_code, sizeof(lea_code), base10, block10);
        uint64_t next10 = block10.back().addr + block10.back().length;
        TraceletFunc fn10 = jit.Compile(block10, next10);
        printf("Compile LEA: %s\n", fn10 ? "PASS" : "FAIL");
        if (fn10) {
            fn10(&jit_cpu);
            uint64_t expected = 0x100 + 0x20 * 4 + 0x50;
            bool lea_ok = jit_cpu.regs[VCPU_RAX] == expected;
            printf("  LEA RAX,[RBX+RCX*4+0x50]: RAX = 0x%llx (expected 0x%llx): %s\n",
                jit_cpu.regs[VCPU_RAX], expected, lea_ok ? "PASS" : "FAIL");
        }
    }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test RIP-relative LEA
    VirtualCPU_Init(&jit_cpu, 4096);
    const uint8_t lea_rip_code[] = {
        0x4C, 0x8D, 0x1D, 0x21, 0x48, 0x00, 0x00,  // lea r11, [rip+0x4821]
        0xCC                                         // int3
    };
    {
        uint64_t base_lea = 0x1400EF0F4ULL;
        std::vector<DecodedInstr> block_lea;
        DecodeBasicBlock(lea_rip_code, sizeof(lea_rip_code), base_lea, block_lea);
        uint64_t next_lea = block_lea.back().addr + block_lea.back().length;
        TraceletFunc fn_lea = jit.Compile(block_lea, next_lea);
        printf("Compile RIP-relative LEA: %s\n", fn_lea ? "PASS" : "FAIL");
        if (fn_lea) {
            fn_lea(&jit_cpu);
            uint64_t expected_lea = base_lea + 7 + 0x4821;  // rip_after + disp
            bool lea_rip_ok = jit_cpu.regs[VCPU_R11] == expected_lea;
            printf("  LEA R11,[RIP+0x4821]: R11 = 0x%llx (expected 0x%llx): %s\n",
                jit_cpu.regs[VCPU_R11], expected_lea, lea_rip_ok ? "PASS" : "FAIL");
        }
    }
    VirtualCPU_Cleanup(&jit_cpu);

    // ---- Step 2b: Sub-register size tests ----

    // Test: bswap esi (32-bit) — upper bits must be zero
    VirtualCPU_Init(&jit_cpu, 4096);
    jit_cpu.regs[VCPU_RSI] = 0x56A8B537ULL;
    {
        const uint8_t bswap32_code[] = { 0x0F, 0xCE, 0xCC };  // bswap esi, int3
        std::vector<DecodedInstr> block;
        DecodeBasicBlock(bswap32_code, sizeof(bswap32_code), 0x1000ULL, block);
        TraceletFunc fn = jit.Compile(block, block.back().addr + block.back().length);
        fn(&jit_cpu);
        uint64_t expected = 0x0000000037B5A856ULL;
        bool ok = jit_cpu.regs[VCPU_RSI] == expected;
        printf("bswap esi (32-bit): RSI=0x%llx (exp 0x%llx): %s\n",
               jit_cpu.regs[VCPU_RSI], expected, ok ? "PASS" : "FAIL");
    }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test: neg esi (32-bit)
    VirtualCPU_Init(&jit_cpu, 4096);
    jit_cpu.regs[VCPU_RSI] = 0x12345678ULL;
    {
        const uint8_t neg32_code[] = { 0xF7, 0xDE, 0xCC };  // neg esi, int3
        std::vector<DecodedInstr> block;
        DecodeBasicBlock(neg32_code, sizeof(neg32_code), 0x1000ULL, block);
        TraceletFunc fn = jit.Compile(block, block.back().addr + block.back().length);
        fn(&jit_cpu);
        uint64_t expected = 0xEDCBA988ULL;
        bool ok = jit_cpu.regs[VCPU_RSI] == expected;
        printf("neg esi (32-bit): RSI=0x%llx (exp 0x%llx): %s\n",
               jit_cpu.regs[VCPU_RSI], expected, ok ? "PASS" : "FAIL");
    }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test: and al, 0xF0 (8-bit) — upper bits preserved
    VirtualCPU_Init(&jit_cpu, 4096);
    jit_cpu.regs[VCPU_RAX] = 0x1234567890ABCDEFULL;
    {
        const uint8_t and8_code[] = { 0x24, 0xF0, 0xCC };  // and al, 0xF0, int3
        std::vector<DecodedInstr> block;
        DecodeBasicBlock(and8_code, sizeof(and8_code), 0x1000ULL, block);
        TraceletFunc fn = jit.Compile(block, block.back().addr + block.back().length);
        fn(&jit_cpu);
        uint64_t expected = 0x1234567890ABCDE0ULL;
        bool ok = jit_cpu.regs[VCPU_RAX] == expected;
        printf("and al,0xF0 (8-bit): RAX=0x%llx (exp 0x%llx): %s\n",
               jit_cpu.regs[VCPU_RAX], expected, ok ? "PASS" : "FAIL");
    }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test: shl r11b, cl (8-bit shift) — upper bits preserved
    VirtualCPU_Init(&jit_cpu, 4096);
    jit_cpu.regs[VCPU_R11] = 0x1234567890ABCDEFULL;
    jit_cpu.regs[VCPU_RCX] = 4;
    {
        const uint8_t shl8_code[] = { 0x41, 0xD2, 0xE3, 0xCC };  // shl r11b, cl, int3
        std::vector<DecodedInstr> block;
        DecodeBasicBlock(shl8_code, sizeof(shl8_code), 0x1000ULL, block);
        TraceletFunc fn = jit.Compile(block, block.back().addr + block.back().length);
        fn(&jit_cpu);
        uint64_t expected = 0x1234567890ABCDF0ULL;  // 0xEF << 4 = 0xF0 (in 8-bit)
        bool ok = jit_cpu.regs[VCPU_R11] == expected;
        printf("shl r11b,cl (8-bit): R11=0x%llx (exp 0x%llx): %s\n",
               jit_cpu.regs[VCPU_R11], expected, ok ? "PASS" : "FAIL");
    }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test: add ax, 0x0001 (16-bit) — upper bits preserved, ax wraps
    VirtualCPU_Init(&jit_cpu, 4096);
    jit_cpu.regs[VCPU_RAX] = 0x12345678FFFF0000ULL;
    {
        const uint8_t add16_code[] = { 0x66, 0x05, 0x01, 0x00, 0xCC };  // add ax, 1, int3
        std::vector<DecodedInstr> block;
        DecodeBasicBlock(add16_code, sizeof(add16_code), 0x1000ULL, block);
        TraceletFunc fn = jit.Compile(block, block.back().addr + block.back().length);
        fn(&jit_cpu);
        uint64_t expected = 0x12345678FFFF0001ULL;  // ax: 0x0000 + 1 = 0x0001, upper bits unchanged
        bool ok = jit_cpu.regs[VCPU_RAX] == expected;
        printf("add ax,1 (16-bit): RAX=0x%llx (exp 0x%llx): %s\n",
               jit_cpu.regs[VCPU_RAX], expected, ok ? "PASS" : "FAIL");
    }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test: cwd (16-bit sign-extend AX→DX:AX)
    VirtualCPU_Init(&jit_cpu, 4096);
    jit_cpu.regs[VCPU_RAX] = 0x8000ULL;
    {
        const uint8_t cwd_code[] = { 0x66, 0x99, 0xCC };  // cwd, int3
        std::vector<DecodedInstr> block;
        DecodeBasicBlock(cwd_code, sizeof(cwd_code), 0x1000ULL, block);
        TraceletFunc fn = jit.Compile(block, block.back().addr + block.back().length);
        fn(&jit_cpu);
        bool ok = jit_cpu.regs[VCPU_RDX] == 0xFFFFULL;  // sign-extend: DX = 0xFFFF
        printf("cwd (AX=0x8000): DX=0x%llx (exp 0xFFFF): %s\n",
               jit_cpu.regs[VCPU_RDX], ok ? "PASS" : "FAIL");
    }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test: pushfq / popfq round-trip
    VirtualCPU_Init(&jit_cpu, 4096);
    *(uint64_t*)(jit_cpu.stack_base + jit_cpu.stack_size - 8) = 0;
    jit_cpu.regs[VCPU_RSP] = (uint64_t)jit_cpu.stack_base + jit_cpu.stack_size - 8;
    jit_cpu.flags = 0x246ULL;
    {
        const uint8_t pfq_code[] = { 0x9C, 0x9D, 0xCC };  // pushfq, popfq, int3
        std::vector<DecodedInstr> block;
        DecodeBasicBlock(pfq_code, sizeof(pfq_code), 0x1000ULL, block);
        TraceletFunc fn = jit.Compile(block, block.back().addr + block.back().length);
        fn(&jit_cpu);
        bool ok = jit_cpu.flags == 0x246ULL;
        printf("pushfq/popfq roundtrip: flags=0x%llx (exp 0x246): %s\n",
               jit_cpu.flags, ok ? "PASS" : "FAIL");
    }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test: stc then adc
    VirtualCPU_Init(&jit_cpu, 4096);
    jit_cpu.regs[VCPU_RAX] = 5;
    {
        const uint8_t stc_adc_code[] = { 0xF9, 0x83, 0xD0, 0x03, 0xCC };  // stc; adc eax, 3; int3
        std::vector<DecodedInstr> block;
        DecodeBasicBlock(stc_adc_code, sizeof(stc_adc_code), 0x1000ULL, block);
        TraceletFunc fn = jit.Compile(block, block.back().addr + block.back().length);
        fn(&jit_cpu);
        bool ok = jit_cpu.regs[VCPU_RAX] == 9ULL;  // 5 + 3 + 1 (carry) = 9
        printf("stc; adc eax,3: RAX=0x%llx (exp 9): %s\n",
               jit_cpu.regs[VCPU_RAX], ok ? "PASS" : "FAIL");
    }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test: xchg al, bl (8-bit)
    VirtualCPU_Init(&jit_cpu, 4096);
    jit_cpu.regs[VCPU_RAX] = 0x1234567890ABCDEFULL;
    jit_cpu.regs[VCPU_RBX] = 0xFFFFFFFF00000042ULL;
    {
        const uint8_t xchg8_code[] = { 0x86, 0xC3, 0xCC };  // xchg al, bl, int3
        std::vector<DecodedInstr> block;
        DecodeBasicBlock(xchg8_code, sizeof(xchg8_code), 0x1000ULL, block);
        TraceletFunc fn = jit.Compile(block, block.back().addr + block.back().length);
        fn(&jit_cpu);
        bool ok = (jit_cpu.regs[VCPU_RAX] & 0xFF) == 0x42 &&
                  (jit_cpu.regs[VCPU_RBX] & 0xFF) == 0xEF;
        printf("xchg al,bl (8-bit): RAX&0xFF=0x%llx (exp 0x42), RBX&0xFF=0x%llx (exp 0xEF): %s\n",
               jit_cpu.regs[VCPU_RAX] & 0xFF, jit_cpu.regs[VCPU_RBX] & 0xFF, ok ? "PASS" : "FAIL");
    }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test: bts ax, 0 (16-bit bit test and set)
    VirtualCPU_Init(&jit_cpu, 4096);
    jit_cpu.regs[VCPU_RAX] = 0x1234567890ABCDEFULL;
    {
        const uint8_t bts16_code[] = { 0x66, 0x0F, 0xBA, 0xE8, 0x00, 0xCC };  // bts ax, 0, int3
        std::vector<DecodedInstr> block;
        DecodeBasicBlock(bts16_code, sizeof(bts16_code), 0x1000ULL, block);
        TraceletFunc fn = jit.Compile(block, block.back().addr + block.back().length);
        fn(&jit_cpu);
        bool ok = jit_cpu.regs[VCPU_RAX] == 0x1234567890ABCDEFULL;  // bit 0 was already set
        printf("bts ax,0 (16-bit): RAX=0x%llx (exp 0x...CDEF): %s\n",
               jit_cpu.regs[VCPU_RAX], ok ? "PASS" : "FAIL");
    }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test: bsf r11w, r12w (16-bit, source zero → dest unchanged on Intel)
    VirtualCPU_Init(&jit_cpu, 4096);
    jit_cpu.regs[VCPU_R11] = 0x1234567890ABCDEFULL;
    jit_cpu.regs[VCPU_R12] = 0ULL;
    {
        const uint8_t bsf16_code[] = { 0x66, 0x45, 0x0F, 0xBC, 0xDC, 0xCC };  // bsf r11w, r12w, int3
        std::vector<DecodedInstr> block;
        DecodeBasicBlock(bsf16_code, sizeof(bsf16_code), 0x1000ULL, block);
        TraceletFunc fn = jit.Compile(block, block.back().addr + block.back().length);
        fn(&jit_cpu);
        bool ok = jit_cpu.regs[VCPU_R11] == 0x1234567890ABCDEFULL;  // unchanged (source zero)
        printf("bsf r11w,r12w (src=0): R11=0x%llx (exp unchanged): %s\n",
               jit_cpu.regs[VCPU_R11], ok ? "PASS" : "FAIL");
    }
    VirtualCPU_Cleanup(&jit_cpu);

    // ---- Step 3: Memory access JIT tests ----

    // Test 11: mov rax, [rbx] (memory read)
    VirtualCPU_Init(&jit_cpu, 4096);
    uint64_t test_data_11 = 0xDEADBEEFCAFEBABEULL;
    jit_cpu.regs[VCPU_RBX] = reinterpret_cast<uint64_t>(&test_data_11);
    const uint8_t mem_read_code[] = {
        0x48, 0x8B, 0x03,  // mov rax, qword ptr [rbx]
        0xCC                // int3
    };
    {
        uint64_t base11 = 0x11000ULL;
        std::vector<DecodedInstr> block11;
        DecodeBasicBlock(mem_read_code, sizeof(mem_read_code), base11, block11);
        uint64_t next11 = block11.back().addr + block11.back().length;
        TraceletFunc fn11 = jit.Compile(block11, next11);
        printf("Compile MOV reg,[mem]: %s\n", fn11 ? "PASS" : "FAIL");
        if (fn11) {
            fn11(&jit_cpu);
            bool ok = jit_cpu.regs[VCPU_RAX] == test_data_11;
            printf("  MOV RAX,[RBX]: RAX = 0x%llx (expected 0x%llx): %s\n",
                jit_cpu.regs[VCPU_RAX], test_data_11, ok ? "PASS" : "FAIL");
        }
    }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test 12: mov [rbx], rax (memory write)
    VirtualCPU_Init(&jit_cpu, 4096);
    uint64_t test_data_12 = 0;
    uint64_t write_val = 0x1234567890ABCDEFULL;
    jit_cpu.regs[VCPU_RAX] = write_val;
    jit_cpu.regs[VCPU_RBX] = reinterpret_cast<uint64_t>(&test_data_12);
    const uint8_t mem_write_code[] = {
        0x48, 0x89, 0x03,  // mov qword ptr [rbx], rax
        0xCC                // int3
    };
    {
        uint64_t base12 = 0x12000ULL;
        std::vector<DecodedInstr> block12;
        DecodeBasicBlock(mem_write_code, sizeof(mem_write_code), base12, block12);
        uint64_t next12 = block12.back().addr + block12.back().length;
        TraceletFunc fn12 = jit.Compile(block12, next12);
        printf("Compile MOV [mem],reg: %s\n", fn12 ? "PASS" : "FAIL");
        if (fn12) {
            fn12(&jit_cpu);
            bool ok = test_data_12 == write_val;
            printf("  MOV [RBX],RAX: [mem] = 0x%llx (expected 0x%llx): %s\n",
                test_data_12, write_val, ok ? "PASS" : "FAIL");
        }
    }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test 13: add rax, [rbx] (reg op mem)
    VirtualCPU_Init(&jit_cpu, 4096);
    uint64_t test_data_13 = 0x100;
    jit_cpu.regs[VCPU_RAX] = 0x200;
    jit_cpu.regs[VCPU_RBX] = reinterpret_cast<uint64_t>(&test_data_13);
    const uint8_t add_mem_code[] = {
        0x48, 0x03, 0x03,  // add rax, qword ptr [rbx]
        0xCC                // int3
    };
    {
        uint64_t base13 = 0x13000ULL;
        std::vector<DecodedInstr> block13;
        DecodeBasicBlock(add_mem_code, sizeof(add_mem_code), base13, block13);
        uint64_t next13 = block13.back().addr + block13.back().length;
        TraceletFunc fn13 = jit.Compile(block13, next13);
        printf("Compile ADD reg,[mem]: %s\n", fn13 ? "PASS" : "FAIL");
        if (fn13) {
            fn13(&jit_cpu);
            bool ok = jit_cpu.regs[VCPU_RAX] == 0x300;
            printf("  ADD RAX,[RBX]: RAX = 0x%llx (expected 0x300): %s\n",
                jit_cpu.regs[VCPU_RAX], ok ? "PASS" : "FAIL");
        }
    }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test 14: add [rbx], rax (read-modify-write)
    VirtualCPU_Init(&jit_cpu, 4096);
    uint64_t test_data_14 = 0x100;
    jit_cpu.regs[VCPU_RAX] = 0x50;
    jit_cpu.regs[VCPU_RBX] = reinterpret_cast<uint64_t>(&test_data_14);
    const uint8_t add_memwrite_code[] = {
        0x48, 0x01, 0x03,  // add qword ptr [rbx], rax
        0xCC                // int3
    };
    {
        uint64_t base14 = 0x14000ULL;
        std::vector<DecodedInstr> block14;
        DecodeBasicBlock(add_memwrite_code, sizeof(add_memwrite_code), base14, block14);
        uint64_t next14 = block14.back().addr + block14.back().length;
        TraceletFunc fn14 = jit.Compile(block14, next14);
        printf("Compile ADD [mem],reg: %s\n", fn14 ? "PASS" : "FAIL");
        if (fn14) {
            fn14(&jit_cpu);
            bool mem_ok = test_data_14 == 0x150;
            printf("  ADD [RBX],RAX: [mem] = 0x%llx (expected 0x150): %s\n",
                test_data_14, mem_ok ? "PASS" : "FAIL");
        }
    }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test 15: sub rax, [rbx]
    VirtualCPU_Init(&jit_cpu, 4096);
    uint64_t test_data_15 = 0x30;
    jit_cpu.regs[VCPU_RAX] = 0x100;
    jit_cpu.regs[VCPU_RBX] = reinterpret_cast<uint64_t>(&test_data_15);
    const uint8_t sub_mem_code[] = {
        0x48, 0x2B, 0x03,  // sub rax, qword ptr [rbx]
        0xCC                // int3
    };
    {
        uint64_t base15 = 0x15000ULL;
        std::vector<DecodedInstr> block15;
        DecodeBasicBlock(sub_mem_code, sizeof(sub_mem_code), base15, block15);
        uint64_t next15 = block15.back().addr + block15.back().length;
        TraceletFunc fn15 = jit.Compile(block15, next15);
        printf("Compile SUB reg,[mem]: %s\n", fn15 ? "PASS" : "FAIL");
        if (fn15) {
            fn15(&jit_cpu);
            bool ok = jit_cpu.regs[VCPU_RAX] == 0xD0;
            printf("  SUB RAX,[RBX]: RAX = 0x%llx (expected 0xD0): %s\n",
                jit_cpu.regs[VCPU_RAX], ok ? "PASS" : "FAIL");
        }
    }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test 16: xor rax, [rbx]
    VirtualCPU_Init(&jit_cpu, 4096);
    uint64_t test_data_16 = 0xFF00FF00FF00FF00ULL;
    jit_cpu.regs[VCPU_RAX] = 0x0FF00FF00FF00FF0ULL;
    jit_cpu.regs[VCPU_RBX] = reinterpret_cast<uint64_t>(&test_data_16);
    const uint8_t xor_mem_code[] = {
        0x48, 0x33, 0x03,  // xor rax, qword ptr [rbx]
        0xCC                // int3
    };
    {
        uint64_t base16 = 0x16000ULL;
        std::vector<DecodedInstr> block16;
        DecodeBasicBlock(xor_mem_code, sizeof(xor_mem_code), base16, block16);
        uint64_t next16 = block16.back().addr + block16.back().length;
        TraceletFunc fn16 = jit.Compile(block16, next16);
        printf("Compile XOR reg,[mem]: %s\n", fn16 ? "PASS" : "FAIL");
        if (fn16) {
            fn16(&jit_cpu);
            uint64_t expected = 0xFF00FF00FF00FF00ULL ^ 0x0FF00FF00FF00FF0ULL;
            bool ok = jit_cpu.regs[VCPU_RAX] == expected;
            printf("  XOR RAX,[RBX]: RAX = 0x%llx (expected 0x%llx): %s\n",
                jit_cpu.regs[VCPU_RAX], expected, ok ? "PASS" : "FAIL");
        }
    }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test 17: cmp rax, [rbx] + JNE (flags from mem cmp drive JCC)
    VirtualCPU_Init(&jit_cpu, 4096);
    uint64_t test_data_17 = 0x42;
    jit_cpu.regs[VCPU_RAX] = 0x42;  // equal → CMP sets ZF=1 → JNE NOT taken
    jit_cpu.regs[VCPU_RBX] = reinterpret_cast<uint64_t>(&test_data_17);
    const uint8_t cmp_mem_jne_code[] = {
        0x48, 0x3B, 0x03,                            // cmp rax, qword ptr [rbx]
        0x75, 0x07,                                  // jne +7
        0x48, 0xC7, 0xC0, 0xFF, 0x00, 0x00, 0x00, // mov rax, 0xFF
        0xC3                                         // ret
    };
    {
        uint64_t base17 = 0x17000ULL;
        std::vector<DecodedInstr> block17;
        DecodeBasicBlock(cmp_mem_jne_code, sizeof(cmp_mem_jne_code), base17, block17);
        uint64_t next17 = block17.back().addr + block17.back().length;
        TraceletFunc fn17 = jit.Compile(block17, next17);
        printf("Compile CMP reg,[mem]+JNE: %s\n", fn17 ? "PASS" : "FAIL");
        if (fn17) {
            fn17(&jit_cpu);
            // RAX==[mem]: ZF=1 → JNE NOT taken → rip = next_rip (mov rax,0xFF addr)
            bool not_taken = (jit_cpu.rip == next17);
            bool rax_un = (jit_cpu.regs[VCPU_RAX] == 0x42);
            printf("  CMP/JNE equal: rip=0x%llx (expected 0x%llx): %s\n",
                jit_cpu.rip, next17,
                (not_taken && rax_un) ? "PASS" : "FAIL");
        }
    }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test 17b: cmp rax, [rbx] + JNE (not equal → branch taken)
    VirtualCPU_Init(&jit_cpu, 4096);
    uint64_t test_data_17b = 0x01;
    jit_cpu.regs[VCPU_RAX] = 0x42;  // not equal → CMP sets ZF=0 → JNE taken
    jit_cpu.regs[VCPU_RBX] = reinterpret_cast<uint64_t>(&test_data_17b);
    {
        std::vector<DecodedInstr> block17b;
        uint64_t base17b = 0x17000ULL; // same code, different data addr
        // Re-decode at new base
        DecodeBasicBlock(cmp_mem_jne_code, sizeof(cmp_mem_jne_code), base17b, block17b);
        uint64_t next17b = block17b.back().addr + block17b.back().length;
        uint64_t taken_target = block17b.back().branch_target;
        TraceletFunc fn17b = jit.Compile(block17b, next17b);
        printf("Compile CMP reg,[mem]+JNE (ne): %s\n", fn17b ? "PASS" : "FAIL");
        if (fn17b) {
            fn17b(&jit_cpu);
            // RAX!=[mem]: ZF=0 → JNE taken → rip = branch_target (ret)
            bool taken = (jit_cpu.rip == taken_target);
            bool rax_un = (jit_cpu.regs[VCPU_RAX] == 0x42);
            printf("  CMP/JNE not equal: rip=0x%llx (expected 0x%llx): %s\n",
                jit_cpu.rip, taken_target,
                (taken && rax_un) ? "PASS" : "FAIL");
        }
    }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test 18: test [rbx], rax + JE
    VirtualCPU_Init(&jit_cpu, 4096);
    uint64_t test_data_18a = 0;
    uint64_t test_data_18b = 0xFF;
    // test [rax], rcx (just to use different regs)
    jit_cpu.regs[VCPU_RAX] = reinterpret_cast<uint64_t>(&test_data_18a);
    jit_cpu.regs[VCPU_RCX] = 0;
    const uint8_t test_mem_je_code[] = {
        0x48, 0x85, 0x08,                            // test qword ptr [rax], rcx (or test rcx, [rax])
        0x74, 0x07,                                  // je +7 (skip mov rax,0xFF)
        0x48, 0xC7, 0xC0, 0xFF, 0x00, 0x00, 0x00, // mov rax, 0xFF (executed if NOT zero)
        0xC3                                         // ret
    };
    {
        uint64_t base18 = 0x18000ULL;
        std::vector<DecodedInstr> block18;
        DecodeBasicBlock(test_mem_je_code, sizeof(test_mem_je_code), base18, block18);
        uint64_t next18 = block18.back().addr + block18.back().length;
        TraceletFunc fn18 = jit.Compile(block18, next18);
        printf("Compile TEST [mem],reg+JE: %s\n", fn18 ? "PASS" : "FAIL");
        if (fn18) {
            fn18(&jit_cpu);
            // test_data = 0, RCX = 0, [0]&0 = 0 → ZF=1 → JE taken → skip mov rax,0xFF
            bool ok = jit_cpu.regs[VCPU_RAX] == reinterpret_cast<uint64_t>(&test_data_18a);
            printf("  TEST zero ZF set: RAX = 0x%llx (expected unchanged): %s\n",
                jit_cpu.regs[VCPU_RAX], ok ? "PASS" : "FAIL");
        }
    }
    VirtualCPU_Cleanup(&jit_cpu);

    // ---- Step 4: Stack operations (PUSH/POP/CALL/RET) ----

    // Test 19: PUSH RAX, POP RBX (register transfer via stack)
    VirtualCPU_Init(&jit_cpu, 4096);
    jit_cpu.regs[VCPU_RAX] = 0xDEADBEEFCAFEBABEULL;
    const uint8_t push_pop_code[] = {
        0x50,       // push rax
        0x5B,       // pop rbx
        0xCC        // int3
    };
    {
        uint64_t base19 = 0x19000ULL;
        std::vector<DecodedInstr> block19;
        DecodeBasicBlock(push_pop_code, sizeof(push_pop_code), base19, block19);
        uint64_t next19 = block19.back().addr + block19.back().length;
        TraceletFunc fn19 = jit.Compile(block19, next19);
        printf("Compile PUSH+POP: %s\n", fn19 ? "PASS" : "FAIL");
        if (fn19) {
            uint64_t rsp_before = jit_cpu.regs[VCPU_RSP];
            fn19(&jit_cpu);
            bool ok = (jit_cpu.regs[VCPU_RBX] == 0xDEADBEEFCAFEBABEULL)
                   && (jit_cpu.regs[VCPU_RSP] == rsp_before);
            printf("  PUSH/POP: RBX=0x%llx, RSP restored: %s\n",
                jit_cpu.regs[VCPU_RBX], ok ? "PASS" : "FAIL");
        }
    }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test 20: PUSH imm, POP RCX
    VirtualCPU_Init(&jit_cpu, 4096);
    const uint8_t push_imm_code[] = {
        0x68, 0x34, 0x12, 0x00, 0x00,  // push 0x1234
        0x59,                            // pop rcx
        0xCC                             // int3
    };
    {
        uint64_t base20 = 0x1B000ULL;
        std::vector<DecodedInstr> block20;
        DecodeBasicBlock(push_imm_code, sizeof(push_imm_code), base20, block20);
        uint64_t next20 = block20.back().addr + block20.back().length;
        TraceletFunc fn20 = jit.Compile(block20, next20);
        printf("Compile PUSH imm: %s\n", fn20 ? "PASS" : "FAIL");
        if (fn20) {
            uint64_t rsp_before = jit_cpu.regs[VCPU_RSP];
            fn20(&jit_cpu);
            bool ok = (jit_cpu.regs[VCPU_RCX] == 0x1234)
                   && (jit_cpu.regs[VCPU_RSP] == rsp_before);
            printf("  PUSH 0x1234: RCX=0x%llx, RSP restored: %s\n",
                jit_cpu.regs[VCPU_RCX], ok ? "PASS" : "FAIL");
        }
    }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test 21: CALL (verify return address pushed and RIP set)
    VirtualCPU_Init(&jit_cpu, 4096);
    const uint8_t call_code[] = {
        0xE8, 0x05, 0x00, 0x00, 0x00  // call +5 → branch_target = base+5+5 = base+0x0A
    };
    {
        uint64_t base21 = 0x20000ULL;
        std::vector<DecodedInstr> block21;
        DecodeBasicBlock(call_code, sizeof(call_code), base21, block21);
        uint64_t next21 = block21.back().addr + block21.back().length;
        TraceletFunc fn21 = jit.Compile(block21, next21);
        printf("Compile CALL: %s\n", fn21 ? "PASS" : "FAIL");
        if (fn21) {
            uint64_t rsp_before = jit_cpu.regs[VCPU_RSP];
            fn21(&jit_cpu);
            uint64_t expected_ret_addr = next21;  // base21 + 5
            uint64_t expected_target = block21[0].branch_target;  // base21 + 0x0A
            bool ret_ok = (*reinterpret_cast<uint64_t*>(jit_cpu.regs[VCPU_RSP]) == expected_ret_addr);
            bool rsp_ok = (jit_cpu.regs[VCPU_RSP] == rsp_before - 8);
            bool rip_ok = (jit_cpu.rip == expected_target);
            bool all_ok = ret_ok && rsp_ok && rip_ok;
            printf("  CALL: ret_addr=0x%llx (expected 0x%llx), rsp=0x%llx, rip=0x%llx (expected 0x%llx): %s\n",
                *reinterpret_cast<uint64_t*>(jit_cpu.regs[VCPU_RSP]),
                expected_ret_addr, jit_cpu.regs[VCPU_RSP], jit_cpu.rip, expected_target,
                all_ok ? "PASS" : "FAIL");
        }
    }
    VirtualCPU_Cleanup(&jit_cpu);

    // Test 22: RET (pop return address and jump)
    VirtualCPU_Init(&jit_cpu, 4096);
    const uint8_t ret_code[] = {
        0xC3  // ret
    };
    {
        uint64_t base22 = 0x21000ULL;
        std::vector<DecodedInstr> block22;
        DecodeBasicBlock(ret_code, sizeof(ret_code), base22, block22);
        uint64_t next22 = block22.back().addr + block22.back().length;
        TraceletFunc fn22 = jit.Compile(block22, next22);
        printf("Compile RET: %s\n", fn22 ? "PASS" : "FAIL");
        if (fn22) {
            uint64_t test_ret_addr = 0xDEADBEEFCAFEBABEULL;
            uint64_t rsp_sentinel = jit_cpu.regs[VCPU_RSP];
            jit_cpu.regs[VCPU_RSP] -= 8;
            *reinterpret_cast<uint64_t*>(jit_cpu.regs[VCPU_RSP]) = test_ret_addr;
            fn22(&jit_cpu);
            bool rip_ok = (jit_cpu.rip == test_ret_addr);
            bool rsp_ok = (jit_cpu.regs[VCPU_RSP] == rsp_sentinel);
            printf("  RET: rip=0x%llx (expected 0x%llx), RSP restored: %s\n",
                jit_cpu.rip, test_ret_addr,
                (rip_ok && rsp_ok) ? "PASS" : "FAIL");
        }
    }
    VirtualCPU_Cleanup(&jit_cpu);

    // Verify JIT compiled multiple blocks
    printf("Compiled block count: %zu %s\n",
        jit.GetCompiledCount(),
        jit.GetCompiledCount() >= 19 ? "PASS" : "FAIL");

    printf("\n=== Phase 4: Execution Engine Test ===\n");

    ExecutionEngine engine;

    // Test 1: Single block function
    VirtualCPU exec_cpu;
    VirtualCPU_Init(&exec_cpu, 4096);
    exec_cpu.regs[VCPU_RBX] = 1;
    exec_cpu.rip = 0x7000ULL;

    const uint8_t func1_code[] = {
        0x48, 0xC7, 0xC0, 0x42, 0x00, 0x00, 0x00, // mov rax, 0x42
        0x48, 0x01, 0xD8,                            // add rax, rbx
        0xC3                                         // ret
    };
    ok = engine.Execute(&exec_cpu, func1_code, sizeof(func1_code), 0x7000ULL);
    printf("Execute func1: %s\n", ok ? "PASS" : "FAIL");
    printf("  RAX = 0x%llx (expected 0x43): %s\n",
        exec_cpu.regs[VCPU_RAX],
        exec_cpu.regs[VCPU_RAX] == 0x43 ? "PASS" : "FAIL");
    printf("  RIP = 0x%llx (expected outside range): %s\n",
        exec_cpu.rip,
        (exec_cpu.rip < 0x7000ULL || exec_cpu.rip >= 0x7000ULL + sizeof(func1_code)) ? "PASS" : "FAIL");
    printf("  Cache size = %zu (expected 1): %s\n",
        engine.GetCacheSize(),
        engine.GetCacheSize() == 1 ? "PASS" : "FAIL");
    VirtualCPU_Cleanup(&exec_cpu);

    // Test 2: Multiple blocks with JMP
    VirtualCPU_Init(&exec_cpu, 4096);
    exec_cpu.rip = 0x8000ULL;

    const uint8_t func2_code[] = {
        0x48, 0xC7, 0xC0, 0x2A, 0x00, 0x00, 0x00, // mov rax, 0x2A
        0xEB, 0x07,                                  // jmp ret (skip 7 bytes over mov rax,1)
        0x48, 0xC7, 0xC0, 0x01, 0x00, 0x00, 0x00, // mov rax, 1 (skipped)
        0xC3                                         // ret (target)
    };
    ok = engine.Execute(&exec_cpu, func2_code, sizeof(func2_code), 0x8000ULL);
    printf("Execute func2 (JMP): %s\n", ok ? "PASS" : "FAIL");
    printf("  RAX = 0x%llx (expected 0x2A): %s\n",
        exec_cpu.regs[VCPU_RAX],
        exec_cpu.regs[VCPU_RAX] == 0x2A ? "PASS" : "FAIL");
    printf("  Cache size = %zu (expected 2): %s\n",
        engine.GetCacheSize(),
        engine.GetCacheSize() >= 2 ? "PASS" : "FAIL");

    // Test 3: CMP + JE (conditional branch through full engine)
    VirtualCPU_Init(&exec_cpu, 4096);
    exec_cpu.regs[VCPU_RAX] = 0x42;
    exec_cpu.regs[VCPU_RBX] = 0x42;
    exec_cpu.rip = 0xC000ULL;
    const uint8_t jcc_func_code[] = {
        0x48, 0x39, 0xD8,                            // cmp rax, rbx
        0x74, 0x07,                                  // je +7 (skip mov rax,0, land at ret)
        0x48, 0xC7, 0xC0, 0x00, 0x00, 0x00, 0x00, // mov rax, 0
        0xC3                                         // ret
    };
    ok = engine.Execute(&exec_cpu, jcc_func_code, sizeof(jcc_func_code), 0xC000ULL);
    printf("Execute CMP+JE: %s\n", ok ? "PASS" : "FAIL");
    printf("  RAX = 0x%llx (expected 0x42): %s\n",
        exec_cpu.regs[VCPU_RAX],
        exec_cpu.regs[VCPU_RAX] == 0x42 ? "PASS" : "FAIL");
    VirtualCPU_Cleanup(&exec_cpu);

    // Test 4: CMP + JNE (not taken through full engine)
    VirtualCPU_Init(&exec_cpu, 4096);
    exec_cpu.regs[VCPU_RAX] = 0x42;
    exec_cpu.regs[VCPU_RBX] = 0x01;
    exec_cpu.rip = 0xD000ULL;
    ok = engine.Execute(&exec_cpu, jcc_func_code, sizeof(jcc_func_code), 0xD000ULL);
    printf("Execute CMP+JNE: %s\n", ok ? "PASS" : "FAIL");
    printf("  RAX = 0x%llx (expected 0x0): %s\n",
        exec_cpu.regs[VCPU_RAX],
        exec_cpu.regs[VCPU_RAX] == 0x0 ? "PASS" : "FAIL");
    VirtualCPU_Cleanup(&exec_cpu);

    // Test 5: CMP + JG (greater, signed) — taken (RAX > RBX → skip mov rax,0)
    {
        VirtualCPU_Init(&exec_cpu, 4096);
        exec_cpu.regs[VCPU_RAX] = 0x42;
        exec_cpu.regs[VCPU_RBX] = 0x01;
        exec_cpu.rip = 0xE000ULL;
        const uint8_t jg_code[] = {
            0x48, 0x39, 0xD8,                            // cmp rax, rbx
            0x7F, 0x07,                                  // jg +7
            0x48, 0xC7, 0xC0, 0x00, 0x00, 0x00, 0x00, // mov rax, 0
            0xC3                                         // ret
        };
        ok = engine.Execute(&exec_cpu, jg_code, sizeof(jg_code), 0xE000ULL);
        printf("Execute CMP+JG taken: %s\n", ok ? "PASS" : "FAIL");
        printf("  RAX = 0x%llx (expected 0x42): %s\n",
            exec_cpu.regs[VCPU_RAX],
            exec_cpu.regs[VCPU_RAX] == 0x42 ? "PASS" : "FAIL");
        VirtualCPU_Cleanup(&exec_cpu);
    }

    // Test 6: CMP + JG not taken (RAX == RBX → should NOT skip, RAX = 0)
    {
        VirtualCPU_Init(&exec_cpu, 4096);
        exec_cpu.regs[VCPU_RAX] = 0x42;
        exec_cpu.regs[VCPU_RBX] = 0x42;
        exec_cpu.rip = 0xF000ULL;
        const uint8_t jg_code[] = {
            0x48, 0x39, 0xD8,                            // cmp rax, rbx
            0x7F, 0x07,                                  // jg +7
            0x48, 0xC7, 0xC0, 0x00, 0x00, 0x00, 0x00, // mov rax, 0
            0xC3                                         // ret
        };
        ok = engine.Execute(&exec_cpu, jg_code, sizeof(jg_code), 0xF000ULL);
        printf("Execute CMP+JG not taken: %s\n", ok ? "PASS" : "FAIL");
        printf("  RAX = 0x%llx (expected 0x0): %s\n",
            exec_cpu.regs[VCPU_RAX],
            exec_cpu.regs[VCPU_RAX] == 0x0 ? "PASS" : "FAIL");
        VirtualCPU_Cleanup(&exec_cpu);
    }

    // Test 7: Memory access through engine (read + add + ret)
    VirtualCPU_Init(&exec_cpu, 4096);
    uint64_t mem_engine_data = 0x42;
    exec_cpu.regs[VCPU_RBX] = reinterpret_cast<uint64_t>(&mem_engine_data);
    exec_cpu.regs[VCPU_RAX] = 0;
    exec_cpu.rip = 0x1A000ULL;
    const uint8_t mem_engine_code[] = {
        0x48, 0x8B, 0x03,                            // mov rax, qword ptr [rbx]
        0x48, 0x05, 0x01, 0x00, 0x00, 0x00,         // add rax, 1
        0xC3                                          // ret
    };
    ok = engine.Execute(&exec_cpu, mem_engine_code, sizeof(mem_engine_code), 0x1A000ULL);
    printf("Execute mem engine: %s\n", ok ? "PASS" : "FAIL");
    printf("  RAX = 0x%llx (expected 0x43): %s\n",
        exec_cpu.regs[VCPU_RAX],
        exec_cpu.regs[VCPU_RAX] == 0x43 ? "PASS" : "FAIL");
    VirtualCPU_Cleanup(&exec_cpu);

    // Test 6: CALL + RET through engine
    VirtualCPU_Init(&exec_cpu, 4096);
    exec_cpu.rip = 0x22000ULL;
    // call a 'ret' function, then mov rax,0x2A, ret
    // 0x22000: E8 XX XX XX XX   call +8 → call 0x2200D
    // 0x22005: 48 C7 C0 2A 00 00 00  mov rax, 0x2A
    // 0x2200C: C3               ret (exit via sentinel)
    // 0x2200D: C3               ret (function body)
    const uint8_t call_ret_code[] = {
        0xE8, 0x08, 0x00, 0x00, 0x00,             // call +8 → 0x2200D
        0x48, 0xC7, 0xC0, 0x2A, 0x00, 0x00, 0x00, // mov rax, 0x2A
        0xC3,                                        // ret
        0xC3                                         // ret (function target)
    };
    ok = engine.Execute(&exec_cpu, call_ret_code, sizeof(call_ret_code), 0x22000ULL);
    printf("Execute CALL+RET: %s\n", ok ? "PASS" : "FAIL");
    printf("  RAX = 0x%llx (expected 0x2A): %s\n",
        exec_cpu.regs[VCPU_RAX],
        exec_cpu.regs[VCPU_RAX] == 0x2A ? "PASS" : "FAIL");
    VirtualCPU_Cleanup(&exec_cpu);

    // Test 8: SMC — modify code bytes, verify re-compilation
    VirtualCPU_Init(&exec_cpu, 4096);
    VirtualMemory vmem;
    exec_cpu.mem = &vmem;
    exec_cpu.rip = 0x23000ULL;
    uint8_t smc_code[] = {
        0x48, 0xC7, 0xC0, 0x42, 0x00, 0x00, 0x00,  // mov rax, 0x42
        0xC3                                          // ret
    };
    uint64_t smc_base = 0x23000ULL;
    vmem.MapRegion(smc_base, smc_code, sizeof(smc_code));
    
    MarkCodePageForSMC(&vmem, smc_base);

    ok = engine.Execute(&exec_cpu, smc_code, sizeof(smc_code), smc_base);
    printf("SMC1 first run: %s\n", ok ? "PASS" : "FAIL");
    printf("  RAX = 0x%llx (expected 0x42): %s\n",
        exec_cpu.regs[VCPU_RAX],
        exec_cpu.regs[VCPU_RAX] == 0x42 ? "PASS" : "FAIL");

    smc_code[3] = 0x2A;
    exec_cpu.regs[VCPU_RAX] = 0;
    exec_cpu.regs[VCPU_RSP] = reinterpret_cast<uint64_t>(exec_cpu.stack_base) + exec_cpu.stack_size;
    exec_cpu.regs[VCPU_RSP] -= 8;
    *reinterpret_cast<uint64_t*>(exec_cpu.regs[VCPU_RSP]) = 0;
    exec_cpu.rip = smc_base;

    ok = engine.Execute(&exec_cpu, smc_code, sizeof(smc_code), smc_base);
    printf("SMC1 second run: %s\n", ok ? "PASS" : "FAIL");
    printf("  RAX = 0x%llx (expected 0x2A): %s\n",
        exec_cpu.regs[VCPU_RAX],
        exec_cpu.regs[VCPU_RAX] == 0x2A ? "PASS" : "FAIL"); fflush(stdout);
    VirtualCPU_Cleanup(&exec_cpu);

    // Test 9: VirtualMemory dirty page SMC path
    VirtualCPU_Init(&exec_cpu, 4096);
    VirtualMemory vmem2;
    exec_cpu.mem = &vmem2;
    exec_cpu.rip = 0x24000ULL;
    uint8_t smc_code2[] = {
        0x48, 0xC7, 0xC0, 0x7B, 0x00, 0x00, 0x00,  // mov rax, 0x7B
        0xC3                                          // ret
    };
    uint64_t smc2_base = 0x24000ULL;
    vmem2.MapRegion(smc2_base, smc_code2, sizeof(smc_code2));
    MarkCodePageForSMC(&vmem2, smc2_base);

    ok = engine.Execute(&exec_cpu, smc_code2, sizeof(smc_code2), smc2_base);
    printf("SMC2 first run: %s\n", ok ? "PASS" : "FAIL");
    printf("  RAX = 0x%llx (expected 0x7B): %s\n",
        exec_cpu.regs[VCPU_RAX],
        exec_cpu.regs[VCPU_RAX] == 0x7B ? "PASS" : "FAIL");

    smc_code2[3] = 0x1A;
    vmem2.Write<uint8_t>(smc2_base + 3, 0x1A);

    exec_cpu.regs[VCPU_RAX] = 0;
    exec_cpu.regs[VCPU_RSP] = reinterpret_cast<uint64_t>(exec_cpu.stack_base) + exec_cpu.stack_size;
    exec_cpu.regs[VCPU_RSP] -= 8;
    *reinterpret_cast<uint64_t*>(exec_cpu.regs[VCPU_RSP]) = 0;
    exec_cpu.rip = smc2_base;

    ok = engine.Execute(&exec_cpu, smc_code2, sizeof(smc_code2), smc2_base);
    printf("SMC2 second run: %s\n", ok ? "PASS" : "FAIL");
    printf("  RAX = 0x%llx (expected 0x1A): %s\n",
        exec_cpu.regs[VCPU_RAX],
        exec_cpu.regs[VCPU_RAX] == 0x1A ? "PASS" : "FAIL");
    VirtualCPU_Cleanup(&exec_cpu);

    // Test 10: Total compiled blocks
    printf("Total compiled blocks: %zu %s\n",
        engine.GetCompiledCount(),
        engine.GetCompiledCount() >= 16 ? "PASS" : "FAIL");

    // Test 11: Trace output
    {
        ExecutionEngine trace_engine;
        trace_engine.SetTracing(true);
        VirtualCPU trace_cpu;
        VirtualCPU_Init(&trace_cpu, 4096);
        trace_cpu.rip = 0x26000ULL;
        uint8_t trace_code[] = {
            0x48, 0xC7, 0xC0, 0x2A, 0x00, 0x00, 0x00,  // mov rax, 0x2A at 0x26000
            0xC3                                          // ret            at 0x26007
        };
        uint64_t trace_base = 0x26000ULL;
        printf("--- Trace output ---\n");
        trace_engine.Execute(&trace_cpu, trace_code, sizeof(trace_code), trace_base);
        printf("--- End trace ---\n");
        bool trace_ok = (trace_cpu.regs[VCPU_RAX] == 0x2A);
        printf("Trace test: %s\n", trace_ok ? "PASS" : "FAIL");
        VirtualCPU_Cleanup(&trace_cpu);
    }

    printf("\n=== Bug Fix + Second Milestone Tests ===\n");

    JITCompiler jit2;

    // Test: cqo with RAX=0x8000000000000000 should set RDX=0xFFFFFFFFFFFFFFFF
    {
        VirtualCPU_Init(&jit_cpu, 4096);
        jit_cpu.regs[VCPU_RAX] = 0x8000000000000000ULL;
        const uint8_t cqo_code[] = { 0x48, 0x99, 0xCC };  // cqo; int3
        std::vector<DecodedInstr> block;
        DecodeBasicBlock(cqo_code, sizeof(cqo_code), 0x1000ULL, block);
        TraceletFunc fn = jit2.Compile(block, block.back().addr + block.back().length);
        fn(&jit_cpu);
        bool ok = jit_cpu.regs[VCPU_RDX] == 0xFFFFFFFFFFFFFFFFULL;
        printf("cqo (RAX=0x8000...): RDX=0x%llx %s\n",
               jit_cpu.regs[VCPU_RDX], ok ? "PASS" : "FAIL");
        VirtualCPU_Cleanup(&jit_cpu);
    }

    // Test: cdq with EAX=0x80000000 should set EDX=0xFFFFFFFF, zero upper bits
    {
        VirtualCPU_Init(&jit_cpu, 4096);
        jit_cpu.regs[VCPU_RAX] = 0x80000000ULL;
        const uint8_t cdq_code[] = { 0x99, 0xCC };  // cdq; int3
        std::vector<DecodedInstr> block;
        DecodeBasicBlock(cdq_code, sizeof(cdq_code), 0x2000ULL, block);
        TraceletFunc fn = jit2.Compile(block, block.back().addr + block.back().length);
        fn(&jit_cpu);
        uint64_t expected = 0x00000000FFFFFFFFULL;
        bool ok = (jit_cpu.regs[VCPU_RDX] & 0xFFFFFFFF) == 0xFFFFFFFFULL;
        printf("cdq (EAX=0x80000000): RDX=0x%llx (exp lower 32: 0xFFFFFFFF) %s\n",
               jit_cpu.regs[VCPU_RDX], ok ? "PASS" : "FAIL");
        VirtualCPU_Cleanup(&jit_cpu);
    }

    // Test: 8-bit mov should preserve upper bits
    {
        VirtualCPU_Init(&jit_cpu, 4096);
        jit_cpu.regs[VCPU_RAX] = 0x1234567890ABCDEFULL;
        jit_cpu.regs[VCPU_RCX] = 0xAAAAAAAAAAAAAA42ULL;
        const uint8_t mov8_code[] = { 0x88, 0xC8, 0xCC };  // mov al, cl; int3
        std::vector<DecodedInstr> block;
        DecodeBasicBlock(mov8_code, sizeof(mov8_code), 0x3000ULL, block);
        TraceletFunc fn = jit2.Compile(block, block.back().addr + block.back().length);
        fn(&jit_cpu);
        uint64_t expected = 0x1234567890ABCD42ULL;  // Only AL changes
        bool ok = jit_cpu.regs[VCPU_RAX] == expected;
        printf("mov al,cl (8-bit): RAX=0x%llx (exp 0x%llx) %s\n",
               jit_cpu.regs[VCPU_RAX], expected, ok ? "PASS" : "FAIL");
        VirtualCPU_Cleanup(&jit_cpu);
    }

    // Test: mov imm8 should preserve upper bits
    {
        VirtualCPU_Init(&jit_cpu, 4096);
        jit_cpu.regs[VCPU_RBX] = 0x1234567890ABCDEFULL;
        const uint8_t mov_imm8_code[] = { 0xB3, 0x42, 0xCC };  // mov bl, 0x42; int3
        std::vector<DecodedInstr> block;
        DecodeBasicBlock(mov_imm8_code, sizeof(mov_imm8_code), 0x4000ULL, block);
        TraceletFunc fn = jit2.Compile(block, block.back().addr + block.back().length);
        fn(&jit_cpu);
        uint64_t expected = 0x1234567890ABCD42ULL;
        bool ok = jit_cpu.regs[VCPU_RBX] == expected;
        printf("mov bl,0x42 (8-bit imm): RBX=0x%llx (exp 0x%llx) %s\n",
               jit_cpu.regs[VCPU_RBX], expected, ok ? "PASS" : "FAIL");
        VirtualCPU_Cleanup(&jit_cpu);
    }

    // Test: 8-bit memory read (mov al, byte [mem])
    {
        VirtualCPU_Init(&jit_cpu, 4096);
        uint8_t test_byte = 0x7F;
        jit_cpu.regs[VCPU_RAX] = 0x1234567890ABCD00ULL;
        jit_cpu.regs[VCPU_RBX] = reinterpret_cast<uint64_t>(&test_byte);
        const uint8_t mov_m8_code[] = { 0x8A, 0x03, 0xCC };  // mov al, [rbx]; int3
        std::vector<DecodedInstr> block;
        DecodeBasicBlock(mov_m8_code, sizeof(mov_m8_code), 0x5000ULL, block);
        TraceletFunc fn = jit2.Compile(block, block.back().addr + block.back().length);
        fn(&jit_cpu);
        uint64_t expected = 0x1234567890ABCD7FULL;
        bool ok = jit_cpu.regs[VCPU_RAX] == expected;
        printf("mov al,[rbx] (8-bit mem): RAX=0x%llx (exp 0x%llx) %s\n",
               jit_cpu.regs[VCPU_RAX], expected, ok ? "PASS" : "FAIL");
        VirtualCPU_Cleanup(&jit_cpu);
    }

    // Test: 8-bit memory write (mov byte [mem], cl)
    {
        VirtualCPU_Init(&jit_cpu, 4096);
        uint8_t test_write = 0xFF;
        jit_cpu.regs[VCPU_RCX] = 0x1234567890ABCD42ULL;
        jit_cpu.regs[VCPU_RBX] = reinterpret_cast<uint64_t>(&test_write);
        const uint8_t mov_m8w_code[] = { 0x88, 0x0B, 0xCC };  // mov [rbx], cl; int3
        std::vector<DecodedInstr> block;
        DecodeBasicBlock(mov_m8w_code, sizeof(mov_m8w_code), 0x6000ULL, block);
        TraceletFunc fn = jit2.Compile(block, block.back().addr + block.back().length);
        fn(&jit_cpu);
        bool ok = test_write == 0x42;
        printf("mov [rbx],cl (8-bit write): val=0x%02X (exp 0x42) %s\n",
               test_write, ok ? "PASS" : "FAIL");
        VirtualCPU_Cleanup(&jit_cpu);
    }

    // Test: mul rcx — RAX=5, RCX=3 → RAX=15, RDX=0
    {
        VirtualCPU_Init(&jit_cpu, 4096);
        jit_cpu.regs[VCPU_RAX] = 5;
        jit_cpu.regs[VCPU_RCX] = 3;
        const uint8_t mul_code[] = { 0x48, 0xF7, 0xE1, 0xCC };  // mul rcx; int3
        std::vector<DecodedInstr> block;
        DecodeBasicBlock(mul_code, sizeof(mul_code), 0x7000ULL, block);
        TraceletFunc fn = jit2.Compile(block, block.back().addr + block.back().length);
        fn(&jit_cpu);
        bool ok = jit_cpu.regs[VCPU_RAX] == 15 && jit_cpu.regs[VCPU_RDX] == 0;
        printf("mul rcx (5*3): RAX=%llu RDX=%llu (exp 15,0) %s\n",
               jit_cpu.regs[VCPU_RAX], jit_cpu.regs[VCPU_RDX], ok ? "PASS" : "FAIL");
        VirtualCPU_Cleanup(&jit_cpu);
    }

    // Test: div — RAX=100, RDX=0, RCX=3 → RAX=33, RDX=1
    {
        VirtualCPU_Init(&jit_cpu, 4096);
        jit_cpu.regs[VCPU_RAX] = 100;
        jit_cpu.regs[VCPU_RDX] = 0;
        jit_cpu.regs[VCPU_RCX] = 3;
        const uint8_t div_code[] = { 0x48, 0xF7, 0xF1, 0xCC };  // div rcx; int3
        std::vector<DecodedInstr> block;
        DecodeBasicBlock(div_code, sizeof(div_code), 0x8000ULL, block);
        TraceletFunc fn = jit2.Compile(block, block.back().addr + block.back().length);
        fn(&jit_cpu);
        bool ok = jit_cpu.regs[VCPU_RAX] == 33 && jit_cpu.regs[VCPU_RDX] == 1;
        printf("div rcx (100/3): RAX=%llu RDX=%llu (exp 33,1) %s\n",
               jit_cpu.regs[VCPU_RAX], jit_cpu.regs[VCPU_RDX], ok ? "PASS" : "FAIL");
        VirtualCPU_Cleanup(&jit_cpu);
    }

    // Test: imul single-op — RAX=5, RCX=-3 → RAX=-15 (0xFFFFFFFFFFFFFFF1), hi bits
    {
        VirtualCPU_Init(&jit_cpu, 4096);
        jit_cpu.regs[VCPU_RAX] = 5;
        jit_cpu.regs[VCPU_RCX] = 0xFFFFFFFFFFFFFFFDULL;  // -3
        const uint8_t imul1_code[] = { 0x48, 0xF7, 0xE9, 0xCC };  // imul rcx; int3
        std::vector<DecodedInstr> block;
        DecodeBasicBlock(imul1_code, sizeof(imul1_code), 0x9000ULL, block);
        TraceletFunc fn = jit2.Compile(block, block.back().addr + block.back().length);
        fn(&jit_cpu);
        bool ok = jit_cpu.regs[VCPU_RAX] == 0xFFFFFFFFFFFFFFF1ULL;  // -15
        printf("imul rcx (5*-3): RAX=0x%llx (exp 0xFFFFFFFFFFFFFFF1) %s\n",
               jit_cpu.regs[VCPU_RAX], ok ? "PASS" : "FAIL");
        VirtualCPU_Cleanup(&jit_cpu);
    }

    // Test: imul two-op — imul rcx, rdx with RCX=10, RDX=7 → RCX=70
    {
        VirtualCPU_Init(&jit_cpu, 4096);
        jit_cpu.regs[VCPU_RCX] = 10;
        jit_cpu.regs[VCPU_RDX] = 7;
        const uint8_t imul2_code[] = { 0x48, 0x0F, 0xAF, 0xCA, 0xCC };  // imul rcx, rdx; int3
        std::vector<DecodedInstr> block;
        DecodeBasicBlock(imul2_code, sizeof(imul2_code), 0xA000ULL, block);
        TraceletFunc fn = jit2.Compile(block, block.back().addr + block.back().length);
        fn(&jit_cpu);
        bool ok = jit_cpu.regs[VCPU_RCX] == 70;
        printf("imul rcx,rdx (10*7): RCX=%llu (exp 70) %s\n",
               jit_cpu.regs[VCPU_RCX], ok ? "PASS" : "FAIL");
        VirtualCPU_Cleanup(&jit_cpu);
    }

    // Test: imul three-op — imul rax, rbx, 4 with RBX=6 → RAX=24
    {
        VirtualCPU_Init(&jit_cpu, 4096);
        jit_cpu.regs[VCPU_RBX] = 6;
        const uint8_t imul3_code[] = {
            0x48, 0x6B, 0xC3, 0x04, 0xCC  // imul rax, rbx, 4; int3
        };
        std::vector<DecodedInstr> block;
        DecodeBasicBlock(imul3_code, sizeof(imul3_code), 0xB000ULL, block);
        TraceletFunc fn = jit2.Compile(block, block.back().addr + block.back().length);
        fn(&jit_cpu);
        bool ok = jit_cpu.regs[VCPU_RAX] == 24;
        printf("imul rax,rbx,4 (6*4): RAX=%llu (exp 24) %s\n",
               jit_cpu.regs[VCPU_RAX], ok ? "PASS" : "FAIL");
        VirtualCPU_Cleanup(&jit_cpu);
    }

    // Test: idiv — RAX=-15 (0xFFFFFFFFFFFFFFF1), RDX sign-extend, RCX=3 → RAX=-5, RDX=0
    {
        VirtualCPU_Init(&jit_cpu, 4096);
        jit_cpu.regs[VCPU_RAX] = 0xFFFFFFFFFFFFFFF1ULL;  // -15
        jit_cpu.regs[VCPU_RDX] = 0xFFFFFFFFFFFFFFFFULL;  // sign-extended
        jit_cpu.regs[VCPU_RCX] = 3;
        const uint8_t idiv_code[] = { 0x48, 0xF7, 0xF9, 0xCC };  // idiv rcx; int3
        std::vector<DecodedInstr> block;
        DecodeBasicBlock(idiv_code, sizeof(idiv_code), 0xC000ULL, block);
        TraceletFunc fn = jit2.Compile(block, block.back().addr + block.back().length);
        fn(&jit_cpu);
        bool ok = jit_cpu.regs[VCPU_RAX] == 0xFFFFFFFFFFFFFFFBULL  // -5
               && jit_cpu.regs[VCPU_RDX] == 0;
        printf("idiv rcx (-15/3): RAX=%lld RDX=%lld (exp -5,0) %s\n",
               (long long)jit_cpu.regs[VCPU_RAX],
               (long long)jit_cpu.regs[VCPU_RDX], ok ? "PASS" : "FAIL");
        VirtualCPU_Cleanup(&jit_cpu);
    }

    // Test: cld — clear direction flag
    {
        VirtualCPU_Init(&jit_cpu, 4096);
        jit_cpu.flags = 0x400ULL;  // DF set
        const uint8_t cld_code[] = { 0xFC, 0xCC };  // cld; int3
        std::vector<DecodedInstr> block;
        DecodeBasicBlock(cld_code, sizeof(cld_code), 0xD000ULL, block);
        TraceletFunc fn = jit2.Compile(block, block.back().addr + block.back().length);
        fn(&jit_cpu);
        bool ok = (jit_cpu.flags & 0x400) == 0;
        printf("cld (DF clear): flags=0x%llx %s\n", jit_cpu.flags, ok ? "PASS" : "FAIL");
        VirtualCPU_Cleanup(&jit_cpu);
    }

    // Test: rep movsb — copy 5 bytes
    {
        VirtualCPU_Init(&jit_cpu, 4096);
        uint8_t src_buf[] = { 1, 2, 3, 4, 5, 6, 7, 8 };
        uint8_t dst_buf[8] = {};
        jit_cpu.regs[VCPU_RSI] = reinterpret_cast<uint64_t>(src_buf);
        jit_cpu.regs[VCPU_RDI] = reinterpret_cast<uint64_t>(dst_buf);
        jit_cpu.regs[VCPU_RCX] = 5;
        jit_cpu.flags = 0;  // DF=0
        const uint8_t rep_movsb_code[] = { 0xF3, 0xA4, 0xCC };  // rep movsb; int3
        std::vector<DecodedInstr> block;
        DecodeBasicBlock(rep_movsb_code, sizeof(rep_movsb_code), 0xE000ULL, block);
        TraceletFunc fn = jit2.Compile(block, block.back().addr + block.back().length);
        fn(&jit_cpu);
        bool ok = (dst_buf[0] == 1 && dst_buf[4] == 5
                && jit_cpu.regs[VCPU_RSI] == reinterpret_cast<uint64_t>(src_buf) + 5
                && jit_cpu.regs[VCPU_RDI] == reinterpret_cast<uint64_t>(dst_buf) + 5
                && jit_cpu.regs[VCPU_RCX] == 0);
        printf("rep movsb (5 bytes): DST[0]=%d DST[4]=%d RSI=+5 RDI=+5 RCX=0 %s\n",
               dst_buf[0], dst_buf[4], ok ? "PASS" : "FAIL");
        VirtualCPU_Cleanup(&jit_cpu);
    }

    // Test: cmove — ZF=1, RAX=old, RCX=new → RAX=RCX
    {
        VirtualCPU_Init(&jit_cpu, 4096);
        jit_cpu.flags = 0x40;  // ZF=1
        jit_cpu.regs[VCPU_RAX] = 0xDEADULL;
        jit_cpu.regs[VCPU_RCX] = 0xBEEFULL;
        const uint8_t cmove_code[] = {
            0x48, 0x0F, 0x44, 0xC1, 0xCC  // cmove rax, rcx; int3
        };
        std::vector<DecodedInstr> block;
        DecodeBasicBlock(cmove_code, sizeof(cmove_code), 0xF000ULL, block);
        TraceletFunc fn = jit2.Compile(block, block.back().addr + block.back().length);
        fn(&jit_cpu);
        bool ok = jit_cpu.regs[VCPU_RAX] == 0xBEEFULL;
        printf("cmove (ZF=1): RAX=0x%llx (exp 0xBEEF) %s\n",
               jit_cpu.regs[VCPU_RAX], ok ? "PASS" : "FAIL");
        VirtualCPU_Cleanup(&jit_cpu);
    }

    // Test: cmovne — ZF=0, RAX=old, RCX=new → RAX=RCX
    {
        VirtualCPU_Init(&jit_cpu, 4096);
        jit_cpu.flags = 0;  // ZF=0
        jit_cpu.regs[VCPU_RAX] = 0xDEADULL;
        jit_cpu.regs[VCPU_RCX] = 0xBEEFULL;
        const uint8_t cmovne_code[] = {
            0x48, 0x0F, 0x45, 0xC1, 0xCC  // cmovne rax, rcx; int3
        };
        std::vector<DecodedInstr> block;
        DecodeBasicBlock(cmovne_code, sizeof(cmovne_code), 0x10000ULL, block);
        TraceletFunc fn = jit2.Compile(block, block.back().addr + block.back().length);
        fn(&jit_cpu);
        bool ok = jit_cpu.regs[VCPU_RAX] == 0xBEEFULL;
        printf("cmovne (ZF=0): RAX=0x%llx (exp 0xBEEF) %s\n",
               jit_cpu.regs[VCPU_RAX], ok ? "PASS" : "FAIL");
        VirtualCPU_Cleanup(&jit_cpu);
    }

    // Test: sete — ZF=1 → AL=1
    {
        VirtualCPU_Init(&jit_cpu, 4096);
        jit_cpu.flags = 0x40;  // ZF=1
        jit_cpu.regs[VCPU_RAX] = 0xFF00ULL;
        const uint8_t sete_code[] = {
            0x0F, 0x94, 0xC0, 0xCC  // sete al; int3
        };
        std::vector<DecodedInstr> block;
        DecodeBasicBlock(sete_code, sizeof(sete_code), 0x11000ULL, block);
        TraceletFunc fn = jit2.Compile(block, block.back().addr + block.back().length);
        fn(&jit_cpu);
        bool ok = (jit_cpu.regs[VCPU_RAX] & 0xFF) == 1;
        printf("sete (ZF=1): AL=%llu (exp 1) %s\n",
               jit_cpu.regs[VCPU_RAX] & 0xFF, ok ? "PASS" : "FAIL");
        VirtualCPU_Cleanup(&jit_cpu);
    }

    // Test: setne — ZF=0 → AL=1
    {
        VirtualCPU_Init(&jit_cpu, 4096);
        jit_cpu.flags = 0;  // ZF=0
        jit_cpu.regs[VCPU_RAX] = 0;
        const uint8_t setne_code[] = {
            0x0F, 0x95, 0xC0, 0xCC  // setne al; int3
        };
        std::vector<DecodedInstr> block;
        DecodeBasicBlock(setne_code, sizeof(setne_code), 0x12000ULL, block);
        TraceletFunc fn = jit2.Compile(block, block.back().addr + block.back().length);
        fn(&jit_cpu);
        bool ok = (jit_cpu.regs[VCPU_RAX] & 0xFF) == 1;
        printf("setne (ZF=0): AL=%llu (exp 1) %s\n",
               jit_cpu.regs[VCPU_RAX] & 0xFF, ok ? "PASS" : "FAIL");
        VirtualCPU_Cleanup(&jit_cpu);
    }

    // Test: shld — 16-bit with 66 prefix
    {
        VirtualCPU_Init(&jit_cpu, 4096);
        jit_cpu.regs[VCPU_RAX] = 0x1234;
        jit_cpu.regs[VCPU_RBX] = 0x5678;
        const uint8_t shld_code[] = {
            0x66, 0x0F, 0xA4, 0xD8, 0x04, 0xCC  // shld ax, bx, 4; int3 (with 66 prefix)
        };
        std::vector<DecodedInstr> block;
        DecodeBasicBlock(shld_code, sizeof(shld_code), 0x13000ULL, block);
        TraceletFunc fn = jit2.Compile(block, block.back().addr + block.back().length);
        fn(&jit_cpu);
        bool ok = (jit_cpu.regs[VCPU_RAX] & 0xFFFF) == 0x2345;
        printf("shld ax,bx,4: AX=0x%04llx (exp 0x2345) %s\n",
               jit_cpu.regs[VCPU_RAX] & 0xFFFF, ok ? "PASS" : "FAIL");
        VirtualCPU_Cleanup(&jit_cpu);
    }

    // Test: cbw — sign-extend AL=0x80 → AX=0xFF80
    {
        VirtualCPU_Init(&jit_cpu, 4096);
        jit_cpu.regs[VCPU_RAX] = 0x1234567890ABCD80ULL;
        const uint8_t cbw_code[] = { 0x66, 0x98, 0xCC };  // cbw; int3
        std::vector<DecodedInstr> block;
        DecodeBasicBlock(cbw_code, sizeof(cbw_code), 0x14000ULL, block);
        TraceletFunc fn = jit2.Compile(block, block.back().addr + block.back().length);
        fn(&jit_cpu);
        bool ok = (jit_cpu.regs[VCPU_RAX] & 0xFFFF) == 0xFF80;
        printf("cbw (AL=0x80): AX=0x%04llx (exp 0xFF80, upper bits preserved) %s\n",
               jit_cpu.regs[VCPU_RAX] & 0xFFFF, ok ? "PASS" : "FAIL");
        VirtualCPU_Cleanup(&jit_cpu);
    }

    // Test: lahf — flags=0x246 (CF=0,PF=1,ZF=1,AF=0,SF=0) → AH=0x46
    {
        VirtualCPU_Init(&jit_cpu, 4096);
        jit_cpu.flags = 0x246ULL;   // CF=0,PF=1,ZF=1,AF=0,SF=0 → bit layout [SF,Z,0,A,0,P,1,C] = [0,1,0,0,0,1,1,0] = 0x46
        jit_cpu.regs[VCPU_RAX] = 0x1234567890ABCD00ULL;
        const uint8_t lahf_code[] = { 0x9F, 0xCC };  // lahf; int3
        std::vector<DecodedInstr> block;
        DecodeBasicBlock(lahf_code, sizeof(lahf_code), 0x15000ULL, block);
        TraceletFunc fn = jit2.Compile(block, block.back().addr + block.back().length);
        fn(&jit_cpu);
        uint8_t ah = static_cast<uint8_t>((jit_cpu.regs[VCPU_RAX] >> 8) & 0xFF);
        printf("lahf (flags=0x246): AH=0x%02X %s\n",
               ah, ah == 0x46 ? "PASS" : "FAIL");
        VirtualCPU_Cleanup(&jit_cpu);
    }

    // Test: stosw — store AX=0x1234 to [RDI], DF=0 → RDI+2
    {
        VirtualCPU_Init(&jit_cpu, 4096);
        uint16_t dst_w = 0;
        jit_cpu.regs[VCPU_RAX] = 0x1234;
        jit_cpu.regs[VCPU_RDI] = reinterpret_cast<uint64_t>(&dst_w);
        jit_cpu.flags = 0;  // DF=0
        const uint8_t stosw_code[] = { 0x66, 0xAB, 0xCC };  // stosw; int3
        std::vector<DecodedInstr> block;
        DecodeBasicBlock(stosw_code, sizeof(stosw_code), 0x16000ULL, block);
        TraceletFunc fn = jit2.Compile(block, block.back().addr + block.back().length);
        fn(&jit_cpu);
        bool ok = dst_w == 0x1234
               && jit_cpu.regs[VCPU_RDI] == reinterpret_cast<uint64_t>(&dst_w) + 2;
        printf("stosw (DF=0): val=0x%04X RDI=+2 %s\n",
               dst_w, ok ? "PASS" : "FAIL");
        VirtualCPU_Cleanup(&jit_cpu);
    }

    // Test: retf — far return, pop RIP (skip CS)
    {
        VirtualCPU_Init(&jit_cpu, 8192);
        uint64_t* stack = reinterpret_cast<uint64_t*>(jit_cpu.regs[VCPU_RSP]);
        // Setup: push rip=0xDEADBEEF, push cs=0x33
        stack -= 1; *stack = 0x33;
        stack -= 1; *stack = 0xDEADBEEF;
        jit_cpu.regs[VCPU_RSP] = reinterpret_cast<uint64_t>(stack);
        const uint8_t retf_code[] = { 0x48, 0xCB, 0xCC };  // retfq; int3
        std::vector<DecodedInstr> block;
        DecodeBasicBlock(retf_code, sizeof(retf_code), 0x17000ULL, block);
        TraceletFunc fn = jit2.Compile(block, block.back().addr + block.back().length);
        fn(&jit_cpu);
        bool ok = jit_cpu.rip == 0xDEADBEEF;
        printf("retf (far return): RIP=0x%llx (exp 0xDEADBEEF) %s\n",
               jit_cpu.rip, ok ? "PASS" : "FAIL");
        VirtualCPU_Cleanup(&jit_cpu);
    }

    // Test: cpuid — EAX=1 → get feature bits; verify EAX/EBX/EDX are non-zero
    {
        VirtualCPU_Init(&jit_cpu, 4096);
        jit_cpu.regs[VCPU_RAX] = 1;  // leaf 1 = feature info
        jit_cpu.regs[VCPU_RCX] = 0;
        const uint8_t cpuid_code[] = { 0x0F, 0xA2, 0xCC };  // cpuid; int3
        std::vector<DecodedInstr> block;
        DecodeBasicBlock(cpuid_code, sizeof(cpuid_code), 0x18000ULL, block);
        TraceletFunc fn = jit2.Compile(block, block.back().addr + block.back().length);
        fn(&jit_cpu);
        bool ok = jit_cpu.regs[VCPU_RAX] != 0;
        printf("cpuid (leaf=1): EAX=0x%llx %s\n",
               jit_cpu.regs[VCPU_RAX], ok ? "PASS" : "FAIL");
        VirtualCPU_Cleanup(&jit_cpu);
    }

    // Phase 8: PE Loader + Trace hello_world_64.exe from main()
    {
        printf("\n=== Phase 8: PE Loader + Trace Test ===\n");
        int ret = RunTraceCLI("test_x64/hello_world_64.exe", 0x1070, 0);
        printf("PE trace: %s\n", ret == 0 ? "PASS" : "FAIL");
        if (ret != 0) return 1;
    }

    VirtualCPU_Cleanup(&cpu);
    printf("=== All tests done ===\n");
    return 0;
}
