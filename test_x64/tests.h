#pragma once
#include <cstdint>

int RunAllTests();
int RunTraceCLI(const char* pe_path, uint64_t entry_rva, uint64_t trace_after, const char* output);
