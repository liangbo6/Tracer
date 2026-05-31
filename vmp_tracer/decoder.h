// decoder.h — Zydis-based x64 instruction decoder with basic block splitting.
//
// DecodeBasicBlock reads instructions until it hits a control transfer:
//   JMP, JCC (all conditional jumps), CALL, RET, SYSCALL, INT
// Each instruction produces a DecodedInstr with full operand decomposition.

#pragma once
#include <cstdint>
#include <string>
#include <vector>

struct DecodedInstr {
    uint64_t addr;           // virtual address of this instruction
    uint8_t  length;         // instruction length in bytes
    uint16_t category;       // Zydis instruction category

    std::string mnemonic;    // e.g. "mov", "add", "cmovne"
    std::string operands;    // e.g. "rax, qword ptr [rbx]"
    std::string text;        // full disassembly text (may include "rep " prefix)

    // Control flow
    bool     is_branch;      // JMP, JCC, CALL, RET, SYSCALL, INT
    bool     is_call;        // CALL (direct or indirect)
    bool     is_ret;         // RET, RETF
    uint64_t branch_target;  // calculated target address (0 if indirect/ret)

    // Operand decomposition (up to 4 operands)
    uint8_t  op_count;       // number of visible operands (0-4)
    uint8_t  op_types[4];    // operand types: 1=register, 2=memory, 4=immediate
    uint8_t  op_sizes[4];    // operand sizes in bytes (1/2/4/8)
    int      reg_ids[4];     // VirtualCPURegister index, or -1 if not a register
    uint64_t immediates[4];  // immediate values

    // Memory operand decomposition (for LEA and memory-reference instructions)
    int      mem_base;       // VirtualCPURegister index, or -1
    int      mem_index;      // VirtualCPURegister index, or -1
    uint8_t  mem_scale;      // 1, 2, 4, or 8
    int64_t  mem_disp;       // displacement
    bool     mem_is_rip_relative;  // RIP-relative addressing

    // REP prefix: 0=none, 1=REP, 2=REPE/REPZ, 3=REPNE/REPNZ
    uint8_t  rep_prefix;

    // Segment override: 0=none, 1=GS (Windows x64 TEB), 2=FS
    uint8_t  segment;

    // LOCK prefix detected (for cmpxchg and other atomic ops)
    bool     has_lock;
};

// Decode a basic block starting at 'address'.
// Stops at the first control-transfer instruction (inclusive).
// Returns true on success, false if any instruction fails to decode.
bool DecodeBasicBlock(const uint8_t* code, size_t code_size, uint64_t address,
                      std::vector<DecodedInstr>& block);
