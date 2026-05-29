#include "native_bridge.h"
#include "virtual_cpu.h"
#include <asmjit/core.h>
#include <asmjit/x86.h>

using namespace asmjit;
using namespace asmjit::x86;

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

// Generate a JIT trampoline that:
// 1. Receives VirtualCPU* in rcx
// 2. Loads registers from VirtualCPU
// 3. Calls the target DLL function
// 4. Stores modified registers back
// 5. Pops simulated return address, sets cpu->rip
NativeBridge::NativeCallFunc NativeBridge::GetOrCreateTrampoline(uint64_t target) {
    auto it = trampolines_.find(target);
    if (it != trampolines_.end()) return it->second;

    auto* rt = static_cast<JitRuntime*>(rt_);
    CodeHolder code;
    code.init(rt->environment());
    x86::Assembler a(&code);

    // Save non-volatile registers
    a.push(rbx);
    a.push(rbp);
    a.push(rsi);
    a.push(rdi);
    a.push(r12);
    a.push(r13);
    a.push(r14);
    a.push(r15);

    // Save VirtualCPU* in r15
    a.mov(r15, rcx);

    // Load argument registers from VirtualCPU structure
    // RCX = first arg (regs[1])
    a.mov(rcx, qword_ptr(r15, 1 * 8));
    // RDX = second arg (regs[2])
    a.mov(rdx, qword_ptr(r15, 2 * 8));
    // R8 = third arg (regs[8])
    a.mov(r8,  qword_ptr(r15, 8 * 8));
    // R9 = fourth arg (regs[9])
    a.mov(r9,  qword_ptr(r15, 9 * 8));

    // Load other non-volatile registers
    a.mov(rbx, qword_ptr(r15, 3 * 8));
    a.mov(rbp, qword_ptr(r15, 5 * 8));
    a.mov(rsi, qword_ptr(r15, 6 * 8));
    a.mov(rdi, qword_ptr(r15, 7 * 8));
    a.mov(r12, qword_ptr(r15, 12 * 8));
    a.mov(r13, qword_ptr(r15, 13 * 8));
    a.mov(r14, qword_ptr(r15, 14 * 8));

    // Allocate shadow space on real stack (32 bytes + alignment)
    a.sub(rsp, 0x28);

    // Load target address and call
    a.mov(rax, target);
    a.call(rax);

    // Restore stack
    a.add(rsp, 0x28);

    // Store volatile registers back to VirtualCPU
    a.mov(qword_ptr(r15, 0 * 8),  rax);  // Return value
    a.mov(qword_ptr(r15, 1 * 8),  rcx);
    a.mov(qword_ptr(r15, 2 * 8),  rdx);
    a.mov(qword_ptr(r15, 8 * 8),  r8);
    a.mov(qword_ptr(r15, 9 * 8),  r9);
    a.mov(qword_ptr(r15, 10 * 8), r10);
    a.mov(qword_ptr(r15, 11 * 8), r11);

    // Save flags
    a.pushfq();
    a.pop(rax);
    // flags offset: regs[16] (128) + rip (8) = 136
    a.mov(qword_ptr(r15, 136), rax);

    // Handle simulated return address:
    // The JIT's EmitCallIndirect pushed return address to simulated stack
    // Read it, pop simulated RSP, set cpu->rip
    a.mov(rax, qword_ptr(r15, 4 * 8));   // rax = simulated RSP
    a.mov(rcx, qword_ptr(rax));           // rcx = return address
    a.add(rax, 8);                         // RSP += 8
    a.mov(qword_ptr(r15, 4 * 8), rax);    // save simulated RSP
    a.mov(qword_ptr(r15, 128), rcx);      // cpu->rip = return address

    // Restore non-volatile registers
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
    // Only handle addresses outside our code range (imported DLLs)
    if (IsInCodeRange(target_va)) return false;

    NativeCallFunc trampoline = GetOrCreateTrampoline(target_va);
    if (!trampoline) return false;

    trampoline(cpu);

    // After trampoline returns, cpu->rip should be set to the return address
    // inside our code range. Continue execution.
    return IsInCodeRange(cpu->rip);
}
