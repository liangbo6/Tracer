// decoder.cpp — Zydis-based instruction decoding with basic block boundaries.
//
// Register mapping: ZydisRegister enum → VirtualCPURegister index.
// Covers all 64/32/16/8-bit aliases (RAX-R15, EAX-R15D, AX-R15W, AL-R15B,
// plus high-byte AH/CH/DH/BH and low-byte SPL/BPL/SIL/DIL).

#include "decoder.h"
#include <Zydis/Zydis.h>
#include <cstring>
#include <cstdio>

// Map any x64 register (64/32/16/8-bit) to its VirtualCPURegister index.
// The index matches the VirtualCPU.regs[] array position.
static int ZydisRegToVirtualReg(ZydisRegister reg) {
    switch (reg) {
        // 64-bit registers
        case ZYDIS_REGISTER_RAX: return 0;
        case ZYDIS_REGISTER_RCX: return 1;
        case ZYDIS_REGISTER_RDX: return 2;
        case ZYDIS_REGISTER_RBX: return 3;
        case ZYDIS_REGISTER_RSP: return 4;
        case ZYDIS_REGISTER_RBP: return 5;
        case ZYDIS_REGISTER_RSI: return 6;
        case ZYDIS_REGISTER_RDI: return 7;
        case ZYDIS_REGISTER_R8:  return 8;
        case ZYDIS_REGISTER_R9:  return 9;
        case ZYDIS_REGISTER_R10: return 10;
        case ZYDIS_REGISTER_R11: return 11;
        case ZYDIS_REGISTER_R12: return 12;
        case ZYDIS_REGISTER_R13: return 13;
        case ZYDIS_REGISTER_R14: return 14;
        case ZYDIS_REGISTER_R15: return 15;
        // 32-bit registers
        case ZYDIS_REGISTER_EAX: return 0;
        case ZYDIS_REGISTER_ECX: return 1;
        case ZYDIS_REGISTER_EDX: return 2;
        case ZYDIS_REGISTER_EBX: return 3;
        case ZYDIS_REGISTER_ESP: return 4;
        case ZYDIS_REGISTER_EBP: return 5;
        case ZYDIS_REGISTER_ESI: return 6;
        case ZYDIS_REGISTER_EDI: return 7;
        case ZYDIS_REGISTER_R8D:  return 8;
        case ZYDIS_REGISTER_R9D:  return 9;
        case ZYDIS_REGISTER_R10D: return 10;
        case ZYDIS_REGISTER_R11D: return 11;
        case ZYDIS_REGISTER_R12D: return 12;
        case ZYDIS_REGISTER_R13D: return 13;
        case ZYDIS_REGISTER_R14D: return 14;
        case ZYDIS_REGISTER_R15D: return 15;
        // 16-bit registers
        case ZYDIS_REGISTER_AX: return 0;
        case ZYDIS_REGISTER_CX: return 1;
        case ZYDIS_REGISTER_DX: return 2;
        case ZYDIS_REGISTER_BX: return 3;
        case ZYDIS_REGISTER_SP: return 4;
        case ZYDIS_REGISTER_BP: return 5;
        case ZYDIS_REGISTER_SI: return 6;
        case ZYDIS_REGISTER_DI: return 7;
        case ZYDIS_REGISTER_R8W:  return 8;
        case ZYDIS_REGISTER_R9W:  return 9;
        case ZYDIS_REGISTER_R10W: return 10;
        case ZYDIS_REGISTER_R11W: return 11;
        case ZYDIS_REGISTER_R12W: return 12;
        case ZYDIS_REGISTER_R13W: return 13;
        case ZYDIS_REGISTER_R14W: return 14;
        case ZYDIS_REGISTER_R15W: return 15;
        // 8-bit registers (low byte)
        case ZYDIS_REGISTER_AL: return 0;
        case ZYDIS_REGISTER_CL: return 1;
        case ZYDIS_REGISTER_DL: return 2;
        case ZYDIS_REGISTER_BL: return 3;
        case ZYDIS_REGISTER_R8B:  return 8;
        case ZYDIS_REGISTER_R9B:  return 9;
        case ZYDIS_REGISTER_R10B: return 10;
        case ZYDIS_REGISTER_R11B: return 11;
        case ZYDIS_REGISTER_R12B: return 12;
        case ZYDIS_REGISTER_R13B: return 13;
        case ZYDIS_REGISTER_R14B: return 14;
        case ZYDIS_REGISTER_R15B: return 15;
        // 8-bit registers (high byte) — map to same index, size info in op_sizes
        case ZYDIS_REGISTER_AH: return 0;
        case ZYDIS_REGISTER_CH: return 1;
        case ZYDIS_REGISTER_DH: return 2;
        case ZYDIS_REGISTER_BH: return 3;
        // 8-bit registers (SPL/BPL/SIL/DIL — requires REX prefix)
        case ZYDIS_REGISTER_SPL: return 4;
        case ZYDIS_REGISTER_BPL: return 5;
        case ZYDIS_REGISTER_SIL: return 6;
        case ZYDIS_REGISTER_DIL: return 7;
        default: return -1;
    }
}

bool DecodeBasicBlock(const uint8_t* code, size_t code_size, uint64_t address,
                      std::vector<DecodedInstr>& block) {
    ZydisDecoder decoder;
    ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);

    ZydisFormatter formatter;
    ZydisFormatterInit(&formatter, ZYDIS_FORMATTER_STYLE_INTEL);

    size_t offset = 0;
    block.clear();

    while (offset < code_size) {
        ZydisDecodedInstruction instr;
        ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT];
        ZyanStatus status = ZydisDecoderDecodeFull(
            &decoder, code + offset, code_size - offset, &instr, operands);

        if (!ZYAN_SUCCESS(status)) {
            return false;
        }

        DecodedInstr di;
        di.addr = address + offset;
        di.length = static_cast<uint8_t>(instr.length);
        di.category = instr.meta.category;

        // Format full disassembly text (may include "rep " prefix)
        char mnem_buf[128];
        ZydisFormatterFormatInstruction(&formatter, &instr, operands,
            instr.operand_count_visible, mnem_buf, sizeof(mnem_buf),
            di.addr, ZYAN_NULL);

        di.text = mnem_buf;

        // Extract mnemonic and operands from formatted text.
        // For non-prefixed:  "mov rax, rcx" → mnem="mov", ops="rax, rcx"
        // For REP-prefixed:  "rep movsb"  → initially mnem="rep"
        const char* op_space = std::strchr(mnem_buf, ' ');
        if (op_space) {
            di.mnemonic = std::string(mnem_buf, op_space - mnem_buf);
            di.operands = op_space + 1;
        } else {
            di.mnemonic = mnem_buf;
        }

        // Strip REP/REPE/REPNE prefix from mnemonic so dispatch matches base op.
        // e.g. "rep movsb" → mnemonic="movsb", "rep stosb" → mnemonic="stosb"
        // The rep_prefix field in DecodedInstr tracks the prefix type.
        if (di.mnemonic == "rep" || di.mnemonic == "repe" || di.mnemonic == "repne") {
            const char* real_start = di.text.c_str() + di.mnemonic.size() + 1;
            const char* real_op = std::strchr(real_start, ' ');
            if (real_op) {
                di.mnemonic = std::string(real_start, real_op - real_start);
                di.operands = real_op + 1;
            } else {
                di.mnemonic = real_start;
                di.operands.clear();
            }
        }

        // Initialize operand fields
        di.is_branch = false;
        di.is_call = false;
        di.is_ret = false;
        di.branch_target = 0;

        di.op_count = 0;
        for (int i = 0; i < 4; ++i) {
            di.op_types[i] = 0;
            di.op_sizes[i] = 0;
            di.reg_ids[i] = -1;
            di.immediates[i] = 0;
        }
        di.mem_base = -1;
        di.mem_index = -1;
        di.mem_scale = 1;
        di.mem_disp = 0;
        di.mem_is_rip_relative = false;
        di.rep_prefix = 0;

        // Decompose operands
        for (ZyanU8 i = 0; i < instr.operand_count_visible && i < 4; ++i) {
            di.op_types[i] = static_cast<uint8_t>(operands[i].type);
            di.op_sizes[i] = static_cast<uint8_t>(operands[i].size / 8);
            if (operands[i].type == ZYDIS_OPERAND_TYPE_REGISTER) {
                di.reg_ids[i] = ZydisRegToVirtualReg(operands[i].reg.value);
            } else if (operands[i].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
                di.immediates[i] = static_cast<uint64_t>(operands[i].imm.value.u);
            } else if (operands[i].type == ZYDIS_OPERAND_TYPE_MEMORY) {
                di.mem_base = ZydisRegToVirtualReg(operands[i].mem.base);
                di.mem_index = ZydisRegToVirtualReg(operands[i].mem.index);
                di.mem_scale = operands[i].mem.scale;
                di.mem_disp = static_cast<int64_t>(operands[i].mem.disp.value);
                di.mem_is_rip_relative = (operands[i].mem.base == ZYDIS_REGISTER_RIP);
            }
            di.op_count++;
        }

        // Classify control transfer
        if (instr.meta.category == ZYDIS_CATEGORY_CALL) {
            di.is_call = true;
            di.is_branch = true;
        } else if (instr.meta.category == ZYDIS_CATEGORY_RET) {
            di.is_ret = true;
            di.is_branch = true;
        } else if (instr.meta.category == ZYDIS_CATEGORY_COND_BR ||
                   instr.meta.category == ZYDIS_CATEGORY_UNCOND_BR) {
            di.is_branch = true;
        }

        // Calculate branch target for direct branches (relative immediate)
        if (di.is_branch && !di.is_ret) {
            for (ZyanU8 i = 0; i < instr.operand_count_visible; ++i) {
                if (operands[i].type == ZYDIS_OPERAND_TYPE_IMMEDIATE &&
                    operands[i].imm.is_relative) {
                    ZyanI64 rel = operands[i].imm.value.s;
                    di.branch_target = di.addr + di.length + static_cast<uint64_t>(rel);
                    break;
                }
            }
        }

        if (instr.meta.category == ZYDIS_CATEGORY_SYSCALL ||
            instr.meta.category == ZYDIS_CATEGORY_SYSRET ||
            instr.meta.category == ZYDIS_CATEGORY_INTERRUPT) {
            di.is_branch = true;
        }

        // Detect REP prefix (check REPNE before REP, they may overlap)
        if (instr.attributes & ZYDIS_ATTRIB_HAS_REPNE)
            di.rep_prefix = 3;
        else if (instr.attributes & ZYDIS_ATTRIB_HAS_REPE)
            di.rep_prefix = 2;
        else if (instr.attributes & ZYDIS_ATTRIB_HAS_REP)
            di.rep_prefix = 1;

        // Detect LOCK prefix
        di.has_lock = (instr.attributes & ZYDIS_ATTRIB_HAS_LOCK) != 0;

        // Detect segment override (GS, FS, etc.) used for TEB/TLS access.
        // Convert to simple flag: 0=none, 1=GS, 2=FS
        di.segment = 0;
        for (ZyanU8 i = 0; i < instr.operand_count_visible; ++i) {
            if (operands[i].type == ZYDIS_OPERAND_TYPE_MEMORY &&
                operands[i].mem.segment != ZYDIS_REGISTER_NONE) {
                if (operands[i].mem.segment == ZYDIS_REGISTER_GS)
                    di.segment = 1;
                else if (operands[i].mem.segment == ZYDIS_REGISTER_FS)
                    di.segment = 2;
                break;
            }
        }

        block.push_back(di);
        offset += instr.length;

        // Stop at control transfer OR RIP-relative — this is a basic block boundary
        if (di.is_branch || di.is_call || di.is_ret || di.mem_is_rip_relative) {
            break;
        }
    }

    return true;
}
