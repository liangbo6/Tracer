// native_bridge.cpp — JIT trampolines for native DLL calls.
//
// Trampoline flow:
//   push rbx-r15              — save non-volatile registers on real stack
//   mov r15, rcx              — save VirtualCPU* in r15
//   mov r12, rsp              — save real RSP in r12
//   mov rax, [r15+RSP*8]     — read simulated RSP
//   mov rbx, [rax]           — pre-read return address from simulated stack
//   add rax, 8               — pop return address from simulated RSP
//   mov [r15+RSP*8], rax     — save back simulated RSP
//   ... load arg regs (rcx, rdx, r8, r9) from VirtualCPU ...
//   mov rsp, [r15+RSP*8]     — switch to simulated RSP
//   and rsp, -16             — force 16-byte alignment
//   sub rsp, 0x28            — allocate shadow space
//   ... load non-volatile regs (rbp, rsi, rdi, r13, r14) from VirtualCPU ...
//   mov rax, target          — load function pointer
//   call rax                  — call the native DLL function
//   add rsp, 0x28            — unwind shadow space
//   mov [r15+RSP*8], rsp     — save simulated RSP
//   mov rsp, r12             — restore real RSP
//   ... store volatile regs (rax, rcx, rdx, r8, r9, r10, r11) ...
//   pushfq; pop rax          — capture native flags
//   mov [r15+flags_off], rax — store flags to VirtualCPU
//   mov [r15+rip_off], rbx   — set cpu->rip = saved return address
//   pop r15-rbx              — restore non-volatile registers from real stack
//   ret

#include "native_bridge.h"
#include "virtual_cpu.h"
#include "debug_counters.h"
#include <asmjit/core.h>
#include <asmjit/x86.h>
#include <windows.h>
#include <cstdio>

using namespace asmjit;
using namespace asmjit::x86;

static uint64_t g_exit_funcs[8];
static int     g_exit_count = 0;
static bool    g_exit_resolved = false;

static void ResolveExitFuncsOnce() {
    if (g_exit_resolved) return;
    g_exit_resolved = true;
    auto add = [](const char* dll, const char* name) {
        HMODULE m = GetModuleHandleA(dll);
        if (!m) return;
        FARPROC p = GetProcAddress(m, name);
        if (p && g_exit_count < 8)
            g_exit_funcs[g_exit_count++] = (uint64_t)(intptr_t)p;
    };
    add("kernel32.dll", "ExitProcess");
    add("kernel32.dll", "TerminateProcess");
    add("ntdll.dll",    "RtlExitUserThread");
    add("ucrtbase.dll", "exit");
    add("msvcrt.dll",   "exit");
}

static bool IsExitFunc(uint64_t addr) {
    ResolveExitFuncsOnce();
    for (int i = 0; i < g_exit_count; i++)
        if (g_exit_funcs[i] == addr) return true;
    return false;
}

NativeBridge::NativeBridge()
    : rt_(new JitRuntime()), code_base_(0), code_end_(0) {}

NativeBridge::~NativeBridge() {
    delete static_cast<JitRuntime*>(rt_);
}

void NativeBridge::SetCodeRange(uint64_t base, uint64_t end) {
    code_base_ = base;
    code_end_ = end;
}

bool NativeBridge::IsInCodeRange(uint64_t va) const {
    return va >= code_base_ && va < code_end_;
}

NativeBridge::NativeCallFunc NativeBridge::GetOrCreateTrampoline(uint64_t target) {
    auto it = trampolines_.find(target);
    if (it != trampolines_.end()) return it->second;

    static constexpr int kRipOff   = (int)offsetof(VirtualCPU, rip);
    static constexpr int kFlagsOff = (int)offsetof(VirtualCPU, flags);
    static constexpr int kXmmOff   = (int)offsetof(VirtualCPU, xmm);

    auto* rt = static_cast<JitRuntime*>(rt_);

    if (IsExitFunc(target)) {
        CodeHolder code;
        code.init(rt->environment());
        x86::Assembler a(&code);
        a.mov(rax, qword_ptr(rcx, (int)VCPU_RCX * 8));
        a.mov(qword_ptr(rcx, (int)VCPU_RAX * 8), rax);
        a.mov(qword_ptr(rcx, kRipOff), 0);
        a.ret();
        NativeCallFunc func;
        asmjit::Error err = rt->add(&func, &code);
        if (static_cast<uint32_t>(err) != 0) return nullptr;
        trampolines_[target] = func;
        return func;
    }

    CodeHolder code;
    code.init(rt->environment());
    x86::Assembler a(&code);

    // Save non-volatile registers on real stack
    a.push(rbx);
    a.push(rbp);
    a.push(rsi);
    a.push(rdi);
    a.push(r12);
    a.push(r13);
    a.push(r14);
    a.push(r15);

    // Save VirtualCPU* in r15 and real RSP in r12
    a.mov(r15, rcx);
    a.mov(r12, rsp);

    // Read return address from simulated stack before switching RSP.
    // EmitCallIndirect pushed return address to the top of the simulated stack.
    // Must read it BEFORE the RSP switch because the shadow space allocation
    // (sub rsp, 0x28) would overwrite it on the simulated stack.
    a.mov(rax, qword_ptr(r15, (int)VCPU_RSP * 8)); // rax = simulated RSP
    a.mov(rbx, qword_ptr(rax));         // rbx = return address (saved in non-volatile)

    // Advance simulated RSP past the return address (pop it off)
    a.add(rax, 8);
    a.mov(qword_ptr(r15, (int)VCPU_RSP * 8), rax); // cpu->regs[VCPU_RSP] += 8

    // Load argument registers from VirtualCPU (before RSP switch because
    // VReg uses rcx as base, and rcx will be overwritten by VirtualCPU_RCX)
    a.mov(rcx, qword_ptr(r15, (int)VCPU_RCX * 8));
    a.mov(rdx, qword_ptr(r15, (int)VCPU_RDX * 8));
    a.mov(r8,  qword_ptr(r15, (int)VCPU_R8 * 8));
    a.mov(r9,  qword_ptr(r15, (int)VCPU_R9 * 8));

    // Load float arg registers from VirtualCPU
    a.movups(xmm0, oword_ptr(r15, kXmmOff + 0*16));
    a.movups(xmm1, oword_ptr(r15, kXmmOff + 1*16));
    a.movups(xmm2, oword_ptr(r15, kXmmOff + 2*16));
    a.movups(xmm3, oword_ptr(r15, kXmmOff + 3*16));

    // Switch to simulated stack, ensure 16-byte alignment, allocate shadow space
    a.mov(rsp, qword_ptr(r15, (int)VCPU_RSP * 8));
    a.and_(rsp, -16);             // Force 16-byte alignment
    a.sub(rsp, 0x28);             // Shadow space (32 bytes = 4 register homes)

    // Load other non-volatile registers from VirtualCPU
    a.mov(rbp, qword_ptr(r15, (int)VCPU_RBP * 8));
    a.mov(rsi, qword_ptr(r15, (int)VCPU_RSI * 8));
    a.mov(rdi, qword_ptr(r15, (int)VCPU_RDI * 8));
    a.mov(r13, qword_ptr(r15, (int)VCPU_R13 * 8));
    a.mov(r14, qword_ptr(r15, (int)VCPU_R14 * 8));

    // Load target address and call
    a.mov(rax, target);
    a.call(rax);

    a.movups(oword_ptr(r15, kXmmOff + 0*16), xmm0);  // save float return value

    // Unwind shadow space, store simulated RSP back to VirtualCPU
    a.add(rsp, 0x28);
    a.mov(qword_ptr(r15, (int)VCPU_RSP * 8), rsp);

    // Restore real RSP
    a.mov(rsp, r12);

    // Store volatile registers back to VirtualCPU
    a.mov(qword_ptr(r15, (int)VCPU_RAX * 8),  rax);  // Return value
    a.mov(qword_ptr(r15, (int)VCPU_RCX * 8),  rcx);
    a.mov(qword_ptr(r15, (int)VCPU_RDX * 8),  rdx);
    a.mov(qword_ptr(r15, (int)VCPU_R8 * 8),  r8);
    a.mov(qword_ptr(r15, (int)VCPU_R9 * 8),  r9);
    a.mov(qword_ptr(r15, (int)VCPU_R10 * 8), r10);
    a.mov(qword_ptr(r15, (int)VCPU_R11 * 8), r11);

    // Store flags and return address back to VirtualCPU
    a.pushfq();
    a.pop(rax);
    a.mov(qword_ptr(r15, kFlagsOff), rax);

    // Set cpu->rip from saved return address (was stashed in rbx at entry)
    a.mov(qword_ptr(r15, kRipOff), rbx);

    // Restore non-volatile registers (reverse push order)
    a.pop(r15);
    a.pop(r14);
    a.pop(r13);
    a.pop(r12);
    a.pop(rdi);
    a.pop(rsi);
    a.pop(rbp);
    a.pop(rbx);

    a.ret();

    NativeCallFunc func;
    asmjit::Error err = rt->add(&func, &code);
    if (static_cast<uint32_t>(err) != 0) {
        return nullptr;
    }

    trampolines_[target] = func;
    return func;
}

bool NativeBridge::HandleCall(VirtualCPU* cpu, uint64_t target_va) {
    if (IsInCodeRange(target_va)) return false;

    if (IsExitFunc(target_va)) {
        DBG_INC(nb_exits);
        printf("[Tracer] intercepted exit function at 0x%llx, exit code: %llu\n",
               (unsigned long long)target_va,
               (unsigned long long)cpu->regs[VCPU_RCX]);
    }

    NativeCallFunc trampoline = GetOrCreateTrampoline(target_va);
    if (!trampoline) return false;

    DBG_INC(nb_calls);
    trampoline(cpu);

    // After trampoline returns, cpu->rip should be set to the return address

    // After trampoline returns, cpu->rip should be set to the return address
    // inside our code range. Continue execution.
    return IsInCodeRange(cpu->rip);
}
