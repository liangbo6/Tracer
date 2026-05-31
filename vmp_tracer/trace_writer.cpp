// trace_writer.cpp — Format a trace line from VirtualCPU state.
//
// Trace register order differs from VirtualCPURegister storage order.
// kTraceRegNames: display names in output order (17 strings: eflags + 16 regs).
// kTraceRegIndices: maps output position to VirtualCPURegister index.

#include "trace_writer.h"
#include "virtual_cpu.h"
#include <cstdio>
#include <string>
#include <array>

// Register names in display order (eflags first, then MS x64 calling convention)
static const std::array<const char*, 17> kTraceRegNames = {
    "eflags",
    "rax", "rcx", "rdx", "r8", "r9",
    "rsp", "rbp",
    "rbx", "rsi", "rdi",
    "r10", "r11", "r12", "r13", "r14", "r15",
};

// Maps display position (0-15) to VirtualCPURegister enum value in cpu->regs[]
static const std::array<int, 16> kTraceRegIndices = {
    VCPU_RAX, VCPU_RCX, VCPU_RDX,
    VCPU_R8,  VCPU_R9,
    VCPU_RSP, VCPU_RBP,
    VCPU_RBX, VCPU_RSI, VCPU_RDI,
    VCPU_R10, VCPU_R11, VCPU_R12, VCPU_R13, VCPU_R14, VCPU_R15,
};

std::string FormatTraceLine(uint64_t rip, const char* instr_text, const VirtualCPU* cpu) {
    char buf[2048];
    int pos = std::snprintf(buf, sizeof(buf), "%016llX    %s",
        static_cast<unsigned long long>(rip),
        instr_text ? instr_text : "");

    const char* sep = "  ;";
    pos += std::snprintf(buf + pos, sizeof(buf) - pos, "%s%s=%016llX",
        sep, kTraceRegNames[0],
        static_cast<unsigned long long>(cpu->flags));

    for (int i = 0; i < 16; ++i) {
        pos += std::snprintf(buf + pos, sizeof(buf) - pos,
            ",%s=%016llX",
            kTraceRegNames[i + 1],
            static_cast<unsigned long long>(cpu->regs[kTraceRegIndices[i]]));
    }

    return std::string(buf);
}
