// trace_writer.h — Format a trace line for one instruction snapshot.
//
// Output format:
//   RIP(016llX)    INSTR_TEXT  ;eflags=...,rax=...,...,r15=...
//
// Register order (MS x64 calling convention priority, 17 fields):
//   eflags, rax, rcx, rdx, r8, r9, rsp, rbp, rbx, rsi, rdi, r10, r11, r12, r13, r14, r15

#pragma once
#include <cstdint>
#include <string>

struct VirtualCPU;

std::string FormatTraceLine(uint64_t rip, const char* instr_text, const VirtualCPU* cpu);
