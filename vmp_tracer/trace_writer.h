#pragma once
#include <cstdint>
#include <string>

struct VirtualCPU;

std::string FormatTraceLine(uint64_t rip, const char* instr_text, const VirtualCPU* cpu);
