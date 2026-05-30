#pragma once
#include <cstdint>
#include <string>
#include <vector>

struct DecodedInstr {
    uint64_t addr;
    uint8_t length;
    uint16_t category;
    std::string mnemonic;
    std::string operands;
    std::string text;
    bool is_branch;
    bool is_call;
    bool is_ret;
    uint64_t branch_target;

    uint8_t op_count;
    uint8_t op_types[4];
    uint8_t op_sizes[4];   // operand size in bytes (1/2/4/8)
    int reg_ids[4];
    uint64_t immediates[4];

    // Memory operand info (for LEA and memory access)
    int mem_base;     // -1 if none
    int mem_index;    // -1 if none
    uint8_t mem_scale; // 1, 2, 4, 8
    int64_t mem_disp;
    bool mem_is_rip_relative;
};

bool DecodeBasicBlock(const uint8_t* code, size_t code_size, uint64_t address,
                      std::vector<DecodedInstr>& block);
