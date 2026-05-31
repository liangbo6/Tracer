// native_bridge.h — JIT trampoline for calling native DLL functions from simulated code.
//
// When a simulated call/jmp targets an address outside the PE code range,
// NativeBridge creates a JIT trampoline that:
//   1. Saves virtual → loads real registers
//   2. Switches to the simulated RSP (so stack-passed arguments work)
//   3. Calls the real DLL function via a native call instruction
//   4. Saves volatile registers + flags back to VirtualCPU
//   5. Sets cpu->rip to the saved return address
//   6. Restores real RSP and non-volatile registers
//
// Register allocation in the trampoline:
//   r15 = VirtualCPU* (saved from rcx)
//   r12 = real RSP (saved before switch)
//   rbx = return address (pre-read from simulated stack before RSP switch)
//
// The return address is pre-read because switching to the simulated RSP
// and allocating shadow space would overwrite it on the simulated stack.

#pragma once
#include <cstdint>
#include <unordered_map>

struct VirtualCPU;

class NativeBridge {
public:
    using NativeCallFunc = void (*)(VirtualCPU* cpu);

    NativeBridge();
    ~NativeBridge();

    // Handle a call to an address outside the PE code range.
    // Returns true if the return address is within the code range.
    bool HandleCall(VirtualCPU* cpu, uint64_t target_va);

    void SetCodeRange(uint64_t base, uint64_t end);
    bool IsInCodeRange(uint64_t va) const;

private:
    // Get or create a JIT trampoline for a specific target address.
    NativeCallFunc GetOrCreateTrampoline(uint64_t target);

    std::unordered_map<uint64_t, NativeCallFunc> trampolines_;
    void* rt_;                    // AsmJit JitRuntime
    uint64_t code_base_;
    uint64_t code_end_;
};
