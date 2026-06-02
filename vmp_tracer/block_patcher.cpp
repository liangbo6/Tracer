#include "block_patcher.h"
#include "decoder.h"
#include "virtual_cpu.h"
#include "trace_callback.h"
#include <asmjit/core.h>
#include <asmjit/x86.h>
#include <Zydis/Zydis.h>
#include <cstring>
#include <cstdio>
#include <windows.h>

using namespace asmjit;
using namespace asmjit::x86;

static constexpr size_t kRipOffset   = offsetof(VirtualCPU, rip);
static constexpr size_t kFlagsOffset = offsetof(VirtualCPU, flags);
static constexpr size_t kSavedRspOff = offsetof(VirtualCPU, saved_real_rsp);
static constexpr size_t kTraceRspOff = offsetof(VirtualCPU, trace_temp_rsp);
static constexpr size_t kXmmOff      = offsetof(VirtualCPU, xmm);

static int GetJccCond(const std::string& m) {
    if (m == "jo") return 0; if (m == "jno") return 1;
    if (m == "jb"||m == "jc"||m == "jnae") return 2;
    if (m == "jae"||m == "jnb"||m == "jnc") return 3;
    if (m == "je"||m == "jz") return 4; if (m == "jne"||m == "jnz") return 5;
    if (m == "jbe"||m == "jna") return 6; if (m == "ja"||m == "jnbe") return 7;
    if (m == "js") return 8; if (m == "jns") return 9;
    if (m == "jp"||m == "jpe") return 10; if (m == "jnp"||m == "jpo") return 11;
    if (m == "jl"||m == "jnge") return 12; if (m == "jge"||m == "jnl") return 13;
    if (m == "jle"||m == "jng") return 14; if (m == "jg"||m == "jnle") return 15;
    return -1;
}

static void EmitJccTest(Assembler& a, int cc, Label& taken) {
    switch (cc) {
        case 0:  a.test(rdx,0x800); a.jnz(taken); break; case 1: a.test(rdx,0x800); a.jz(taken); break;
        case 2:  a.test(rdx,0x001); a.jnz(taken); break; case 3: a.test(rdx,0x001); a.jz(taken); break;
        case 4:  a.test(rdx,0x040); a.jnz(taken); break; case 5: a.test(rdx,0x040); a.jz(taken); break;
        case 6:  a.test(rdx,0x041); a.jnz(taken); break; case 7: a.test(rdx,0x041); a.jz(taken); break;
        case 8:  a.test(rdx,0x080); a.jnz(taken); break; case 9: a.test(rdx,0x080); a.jz(taken); break;
        case 10: a.test(rdx,0x004); a.jnz(taken); break; case 11: a.test(rdx,0x004); a.jz(taken); break;
        case 12: a.mov(rax,rdx); a.shr(rdx,4); a.xor_(rax,rdx); a.test(rax,0x080); a.jnz(taken); break;
        case 13: a.mov(rax,rdx); a.shr(rdx,4); a.xor_(rax,rdx); a.test(rax,0x080); a.jz(taken); break;
        case 14: a.mov(rax,rdx); a.shr(rax,4); a.xor_(rax,rdx); a.test(rax,0x080); a.jnz(taken); a.test(rdx,0x040); a.jnz(taken); break;
        case 15: {Label sk=a.new_label(); a.mov(rax,rdx); a.shr(rax,4); a.xor_(rax,rdx); a.test(rax,0x080); a.jnz(sk); a.test(rdx,0x040); a.jnz(sk); a.jmp(taken); a.bind(sk); break;}
    }
}

static void EmitPerInsnTrace(Assembler& a, uint64_t vcpu, uint64_t rip, const char* text) {
    a.push(r15); a.mov(r15, vcpu);
    a.mov(qword_ptr(r15, (int)VCPU_RAX * 8), rax);   a.mov(qword_ptr(r15, (int)VCPU_RCX * 8), rcx);
    a.mov(qword_ptr(r15, (int)VCPU_RDX * 8), rdx);   a.mov(qword_ptr(r15, (int)VCPU_RBX * 8), rbx);
    a.lea(rax, ptr(rsp, 8)); a.mov(qword_ptr(r15, (int)VCPU_RSP * 8), rax);
    a.mov(qword_ptr(r15, (int)VCPU_RBP * 8), rbp);   a.mov(qword_ptr(r15, (int)VCPU_RSI * 8), rsi);
    a.mov(qword_ptr(r15, (int)VCPU_RDI * 8), rdi);   a.mov(qword_ptr(r15, (int)VCPU_R8 * 8), r8);
    a.mov(qword_ptr(r15, (int)VCPU_R9 * 8), r9);    a.mov(qword_ptr(r15, (int)VCPU_R10 * 8), r10);
    a.mov(qword_ptr(r15, (int)VCPU_R11 * 8), r11);  a.mov(qword_ptr(r15, (int)VCPU_R12 * 8), r12);
    a.mov(qword_ptr(r15, (int)VCPU_R13 * 8), r13);  a.mov(qword_ptr(r15, (int)VCPU_R14 * 8), r14);
    a.pop(rax); a.mov(qword_ptr(r15, (int)VCPU_R15 * 8), rax);
    a.pushfq(); a.pop(rax); a.mov(qword_ptr(r15, (int)kFlagsOffset), rax);
    a.mov(rax, rip); a.mov(qword_ptr(r15, (int)kRipOffset), rax);
    a.mov(qword_ptr(r15, (int)kTraceRspOff), rsp);
    a.mov(rsp, qword_ptr(r15, (int)kSavedRspOff));
    a.mov(rcx, vcpu);
    a.mov(rdx, reinterpret_cast<uint64_t>(text));
    a.sub(rsp, 96);
    a.movups(oword_ptr(rsp, 0*16), xmm0); a.movups(oword_ptr(rsp, 1*16), xmm1);
    a.movups(oword_ptr(rsp, 2*16), xmm2); a.movups(oword_ptr(rsp, 3*16), xmm3);
    a.movups(oword_ptr(rsp, 4*16), xmm4); a.movups(oword_ptr(rsp, 5*16), xmm5);
    a.sub(rsp, 0x28);
    a.call(reinterpret_cast<uint64_t>(&TraceAfterBlock));
    a.add(rsp, 0x28);
    a.movups(xmm0, oword_ptr(rsp, 0*16)); a.movups(xmm1, oword_ptr(rsp, 1*16));
    a.movups(xmm2, oword_ptr(rsp, 2*16)); a.movups(xmm3, oword_ptr(rsp, 3*16));
    a.movups(xmm4, oword_ptr(rsp, 4*16)); a.movups(xmm5, oword_ptr(rsp, 5*16));
    a.add(rsp, 96);
    a.mov(r15, vcpu);
    a.mov(rsp, qword_ptr(r15, (int)kTraceRspOff));
    a.push(qword_ptr(r15, (int)kFlagsOffset)); a.popfq();
    a.mov(rax, qword_ptr(r15, (int)VCPU_RAX * 8));   a.mov(rcx, qword_ptr(r15, (int)VCPU_RCX * 8));
    a.mov(rdx, qword_ptr(r15, (int)VCPU_RDX * 8));   a.mov(rbx, qword_ptr(r15, (int)VCPU_RBX * 8));
    a.mov(rbp, qword_ptr(r15, (int)VCPU_RBP * 8));   a.mov(rsi, qword_ptr(r15, (int)VCPU_RSI * 8));
    a.mov(rdi, qword_ptr(r15, (int)VCPU_RDI * 8));   a.mov(r8,  qword_ptr(r15, (int)VCPU_R8 * 8));
    a.mov(r9,  qword_ptr(r15, (int)VCPU_R9 * 8));   a.mov(r10, qword_ptr(r15, (int)VCPU_R10 * 8));
    a.mov(r11, qword_ptr(r15, (int)VCPU_R11 * 8));  a.mov(r12, qword_ptr(r15, (int)VCPU_R12 * 8));
    a.mov(r13, qword_ptr(r15, (int)VCPU_R13 * 8));  a.mov(r14, qword_ptr(r15, (int)VCPU_R14 * 8));
    a.mov(r15, qword_ptr(r15, (int)VCPU_R15 * 8));
}

static void EmitLoadStub(Assembler& a, uint64_t vcpu, Label& L_next) {
    a.push(rbx); a.push(rbp); a.push(rdi); a.push(rsi);
    a.push(r12); a.push(r13); a.push(r14); a.push(r15);
    a.mov(r15, vcpu);
    a.mov(qword_ptr(r15, (int)kSavedRspOff), rsp);
    a.mov(rsp, qword_ptr(r15, (int)VCPU_RSP * 8));
    a.mov(rbx, qword_ptr(r15, (int)VCPU_RBX * 8));
    a.mov(rbp, qword_ptr(r15, (int)VCPU_RBP * 8));
    a.mov(rdi, qword_ptr(r15, (int)VCPU_RDI * 8));
    a.mov(rsi, qword_ptr(r15, (int)VCPU_RSI * 8));
    a.mov(r12, qword_ptr(r15, (int)VCPU_R12 * 8));
    a.mov(r13, qword_ptr(r15, (int)VCPU_R13 * 8));
    a.mov(r14, qword_ptr(r15, (int)VCPU_R14 * 8));
    a.mov(rax, qword_ptr(r15, (int)VCPU_RAX * 8));
    a.mov(rcx, qword_ptr(r15, (int)VCPU_RCX * 8));
    a.mov(rdx, qword_ptr(r15, (int)VCPU_RDX * 8));
    a.mov(r8,  qword_ptr(r15, (int)VCPU_R8 * 8));
    a.mov(r9,  qword_ptr(r15, (int)VCPU_R9 * 8));
    a.mov(r10, qword_ptr(r15, (int)VCPU_R10 * 8));
    a.mov(r11, qword_ptr(r15, (int)VCPU_R11 * 8));
    a.movups(xmm0, oword_ptr(r15, (int)kXmmOff + 0*16));   // restore volatile XMM from VCPU
    a.movups(xmm1, oword_ptr(r15, (int)kXmmOff + 1*16));
    a.movups(xmm2, oword_ptr(r15, (int)kXmmOff + 2*16));
    a.movups(xmm3, oword_ptr(r15, (int)kXmmOff + 3*16));
    a.movups(xmm4, oword_ptr(r15, (int)kXmmOff + 4*16));
    a.movups(xmm5, oword_ptr(r15, (int)kXmmOff + 5*16));
    a.push(qword_ptr(r15, (int)kFlagsOffset)); a.popfq();
    a.mov(r15, qword_ptr(r15, (int)VCPU_R15 * 8));
    a.jmp(L_next);
}

static void EmitMirrorStub(Assembler& a, uint64_t vcpu, Label& L_target,
                           uint64_t block_rip, const char* text, bool tracing) {
    if (!tracing) { a.jmp(L_target); return; }
    a.push(r15); a.mov(r15, vcpu);
    a.mov(qword_ptr(r15, (int)VCPU_RAX * 8), rax); a.mov(qword_ptr(r15, (int)VCPU_RCX * 8), rcx);
    a.mov(qword_ptr(r15, (int)VCPU_RDX * 8), rdx); a.mov(qword_ptr(r15, (int)VCPU_RBX * 8), rbx);
    a.lea(rax, ptr(rsp, 8)); a.mov(qword_ptr(r15, (int)VCPU_RSP * 8), rax);
    a.mov(qword_ptr(r15, (int)VCPU_RBP * 8), rbp); a.mov(qword_ptr(r15, (int)VCPU_RSI * 8), rsi);
    a.mov(qword_ptr(r15, (int)VCPU_RDI * 8), rdi); a.mov(qword_ptr(r15, (int)VCPU_R8 * 8), r8);
    a.mov(qword_ptr(r15, (int)VCPU_R9 * 8), r9);  a.mov(qword_ptr(r15, (int)VCPU_R10 * 8), r10);
    a.mov(qword_ptr(r15, (int)VCPU_R11 * 8), r11); a.mov(qword_ptr(r15, (int)VCPU_R12 * 8), r12);
    a.mov(qword_ptr(r15, (int)VCPU_R13 * 8), r13); a.mov(qword_ptr(r15, (int)VCPU_R14 * 8), r14);
    a.pop(rax); a.mov(qword_ptr(r15, (int)VCPU_R15 * 8), rax);
    a.pushfq(); a.pop(rax); a.mov(qword_ptr(r15, (int)kFlagsOffset), rax);
    a.mov(rax, block_rip); a.mov(qword_ptr(r15, (int)kRipOffset), rax);
    a.mov(r12, rsp);  // save sim RSP
    a.mov(rsp, qword_ptr(r15, (int)kSavedRspOff));  // switch to real RSP
    a.mov(rcx, vcpu);
    a.mov(rdx, reinterpret_cast<uint64_t>(text));
    a.sub(rsp, 96);
    a.movups(oword_ptr(rsp, 0*16), xmm0); a.movups(oword_ptr(rsp, 1*16), xmm1);
    a.movups(oword_ptr(rsp, 2*16), xmm2); a.movups(oword_ptr(rsp, 3*16), xmm3);
    a.movups(oword_ptr(rsp, 4*16), xmm4); a.movups(oword_ptr(rsp, 5*16), xmm5);
    a.sub(rsp, 0x28);
    a.call(reinterpret_cast<uint64_t>(&TraceAfterBlock));
    a.add(rsp, 0x28);
    a.movups(xmm0, oword_ptr(rsp, 0*16)); a.movups(xmm1, oword_ptr(rsp, 1*16));
    a.movups(xmm2, oword_ptr(rsp, 2*16)); a.movups(xmm3, oword_ptr(rsp, 3*16));
    a.movups(xmm4, oword_ptr(rsp, 4*16)); a.movups(xmm5, oword_ptr(rsp, 5*16));
    a.add(rsp, 96);
    a.mov(rsp, r12);  // restore sim RSP, r12 reloaded from VCPU below
    a.mov(r15, vcpu);
    a.push(qword_ptr(r15, (int)kFlagsOffset)); a.popfq();
    a.mov(rax, qword_ptr(r15, (int)VCPU_RAX * 8)); a.mov(rcx, qword_ptr(r15, (int)VCPU_RCX * 8));
    a.mov(rdx, qword_ptr(r15, (int)VCPU_RDX * 8)); a.mov(rbx, qword_ptr(r15, (int)VCPU_RBX * 8));
    a.mov(rsp, qword_ptr(r15, (int)VCPU_RSP * 8));
    a.mov(rbp, qword_ptr(r15, (int)VCPU_RBP * 8)); a.mov(rsi, qword_ptr(r15, (int)VCPU_RSI * 8));
    a.mov(rdi, qword_ptr(r15, (int)VCPU_RDI * 8)); a.mov(r8,  qword_ptr(r15, (int)VCPU_R8 * 8));
    a.mov(r9,  qword_ptr(r15, (int)VCPU_R9 * 8)); a.mov(r10, qword_ptr(r15, (int)VCPU_R10 * 8));
    a.mov(r11, qword_ptr(r15, (int)VCPU_R11 * 8)); a.mov(r12, qword_ptr(r15, (int)VCPU_R12 * 8));
    a.mov(r13, qword_ptr(r15, (int)VCPU_R13 * 8)); a.mov(r14, qword_ptr(r15, (int)VCPU_R14 * 8));
    a.mov(r15, qword_ptr(r15, (int)VCPU_R15 * 8));
    a.jmp(L_target);
}

// Rewrite a RIP-relative instruction to use indirect addressing via a scratch register.
// Strategy: default scratch=rdx; if instruction touches rdx, fallback to rax; if both, then r11.
static std::vector<uint8_t> RewriteRipRel(const uint8_t* raw, const DecodedInstr& di) {
    ZydisDecoder d; ZydisDecoderInit(&d, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
    ZydisDecodedInstruction insn;
    ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
    if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&d, raw, di.length, &insn, ops)))
        return {};

    int disp_off = -1, disp_size = 0;
    for (ZyanU8 i = 0; i < insn.operand_count_visible; i++)
        if (ops[i].type == ZYDIS_OPERAND_TYPE_MEMORY && ops[i].mem.base == ZYDIS_REGISTER_RIP) {
            disp_off = (int)ops[i].mem.disp.offset; disp_size = (int)(ops[i].mem.disp.size / 8); break;
        }
    if (disp_off <= 0 || disp_size <= 0) return {};

    int modrm_off = disp_off - 1;
    int value_bytes = disp_size;
    int after_disp = modrm_off + 1 + value_bytes;
    if (modrm_off < 0 || modrm_off >= (int)di.length) return {};

    bool uses_rdx = false, uses_rax = false;
    for (ZyanU8 i = 0; i < insn.operand_count_visible; i++) {
        if (ops[i].type != ZYDIS_OPERAND_TYPE_REGISTER) continue;
        ZydisRegister r = ops[i].reg.value;
        if (r == ZYDIS_REGISTER_RDX || r == ZYDIS_REGISTER_EDX ||
            r == ZYDIS_REGISTER_DX  || r == ZYDIS_REGISTER_DL || r == ZYDIS_REGISTER_DH) uses_rdx = true;
        if (r == ZYDIS_REGISTER_RAX || r == ZYDIS_REGISTER_EAX ||
            r == ZYDIS_REGISTER_AX  || r == ZYDIS_REGISTER_AL || r == ZYDIS_REGISTER_AH) uses_rax = true;
    }

    int scratch_rm;      // r/m field value: 0=rax, 2=rdx, 3=rbx/r11(REX.B)
    uint8_t push_op;     // base push opcode (50+scratch_rm)
    uint8_t mov_rex;     // REX for mov imm64
    uint8_t mov_opc;     // opcode for mov (B8+scratch_rm)
    uint8_t pop_op;      // base pop opcode (58+scratch_rm)
    bool need_rex_b;     // true if scratch needs REX.B prefix byte
    int push_len, pop_len;

    if (!uses_rdx) {
        scratch_rm = 2; push_op = 0x52; mov_rex = 0x48; mov_opc = 0xBA; pop_op = 0x5A;
        need_rex_b = false; push_len = pop_len = 1;
    } else if (!uses_rax) {
        scratch_rm = 0; push_op = 0x50; mov_rex = 0x48; mov_opc = 0xB8; pop_op = 0x58;
        need_rex_b = false; push_len = pop_len = 1;
    } else {
        scratch_rm = 3; push_op = 0x53; mov_rex = 0x49; mov_opc = 0xBB; pop_op = 0x5B;
        need_rex_b = true; push_len = pop_len = 2;
    }

    int prefix_len = (modrm_off > 0 && (raw[0] & 0xF0) == 0x40) ? 1 : 0;
    int prefix_extra = (need_rex_b && !prefix_len) ? 1 : 0;
    int tail_len = (int)di.length - after_disp;

    // total = push + mov_imm64(10) + prefixes+opcode + extra_REX? + MODRM + tail + pop
    size_t total = (size_t)push_len + 10 + modrm_off + prefix_extra + 1 + (size_t)tail_len + pop_len;
    uint64_t abs_addr = di.addr + di.length + di.mem_disp;
    std::vector<uint8_t> ret(total);
    int pos = 0;

    if (push_len == 2) ret[pos++] = 0x41;
    ret[pos++] = push_op;

    ret[pos++] = mov_rex;
    ret[pos++] = mov_opc;
    memcpy(&ret[pos], &abs_addr, 8); pos += 8;

    if (prefix_len == 0 && need_rex_b) {
        ret[pos++] = 0x41;
        memcpy(&ret[pos], raw, modrm_off); pos += modrm_off;
    } else if (prefix_len == 1 && need_rex_b) {
        ret[pos++] = raw[0] | 0x01;
        memcpy(&ret[pos], raw + 1, modrm_off - 1); pos += modrm_off - 1;
    } else {
        memcpy(&ret[pos], raw, modrm_off); pos += modrm_off;
    }

    uint8_t modrm = (raw[modrm_off] & 0xF8) | (uint8_t)scratch_rm;
    ret[pos++] = modrm;

    if (tail_len > 0) { memcpy(&ret[pos], raw + after_disp, tail_len); pos += tail_len; }

    if (pop_len == 2) ret[pos++] = 0x41;
    ret[pos++] = pop_op;
    return ret;
}

static void EmitExitTrampoline(Assembler& a, uint64_t vcpu,
                                const DecodedInstr& last, uint64_t next_rip,
                                const char* term_text, uint64_t term_rip) {
    a.push(r15); a.mov(r15, vcpu);
    a.mov(qword_ptr(r15, (int)VCPU_RAX * 8), rax); a.mov(qword_ptr(r15, (int)VCPU_RCX * 8), rcx);
    a.mov(qword_ptr(r15, (int)VCPU_RDX * 8), rdx); a.mov(qword_ptr(r15, (int)VCPU_RBX * 8), rbx);
    a.lea(rax, ptr(rsp, 8)); a.mov(qword_ptr(r15, (int)VCPU_RSP * 8), rax);
    a.mov(qword_ptr(r15, (int)VCPU_RBP * 8), rbp); a.mov(qword_ptr(r15, (int)VCPU_RSI * 8), rsi);
    a.mov(qword_ptr(r15, (int)VCPU_RDI * 8), rdi); a.mov(qword_ptr(r15, (int)VCPU_R8 * 8), r8);
    a.mov(qword_ptr(r15, (int)VCPU_R9 * 8), r9);  a.mov(qword_ptr(r15, (int)VCPU_R10 * 8), r10);
    a.mov(qword_ptr(r15, (int)VCPU_R11 * 8), r11); a.mov(qword_ptr(r15, (int)VCPU_R12 * 8), r12);
    a.mov(qword_ptr(r15, (int)VCPU_R13 * 8), r13); a.mov(qword_ptr(r15, (int)VCPU_R14 * 8), r14);
    a.pop(rax); a.mov(qword_ptr(r15, (int)VCPU_R15 * 8), rax);
    a.pushfq(); a.pop(rax); a.mov(qword_ptr(r15, (int)kFlagsOffset), rax);
    a.movups(oword_ptr(r15, (int)kXmmOff + 0*16), xmm0);
    a.movups(oword_ptr(r15, (int)kXmmOff + 1*16), xmm1);
    a.movups(oword_ptr(r15, (int)kXmmOff + 2*16), xmm2);
    a.movups(oword_ptr(r15, (int)kXmmOff + 3*16), xmm3);
    a.movups(oword_ptr(r15, (int)kXmmOff + 4*16), xmm4);
    a.movups(oword_ptr(r15, (int)kXmmOff + 5*16), xmm5);
    a.mov(rsp, qword_ptr(r15, (int)kSavedRspOff));
    if (term_text && term_rip) {
        a.mov(rax, term_rip);
        a.mov(qword_ptr(r15, (int)kRipOffset), rax);
        a.mov(rcx, vcpu);
        a.mov(rdx, reinterpret_cast<uint64_t>(term_text));
        a.sub(rsp, 0x28);
        a.call(reinterpret_cast<uint64_t>(&TraceAfterBlock));
        a.add(rsp, 0x28);
    }
    bool rip_rel = (last.op_count > 0 && last.op_types[0] == 2 && last.mem_is_rip_relative)
                || (last.op_count > 1 && last.op_types[1] == 2 && last.mem_is_rip_relative);
    if (rip_rel && last.is_call) {
        uint64_t iat_addr = last.addr + last.length + static_cast<uint64_t>(last.mem_disp);
        a.mov(rax, qword_ptr(r15, (int)VCPU_RSP * 8)); a.sub(rax, 8);
        a.mov(qword_ptr(r15, (int)VCPU_RSP * 8), rax); a.mov(rcx, next_rip);
        a.mov(qword_ptr(rax), rcx);
        a.mov(rax, qword_ptr(iat_addr));
        a.mov(qword_ptr(r15, (int)kRipOffset), rax);
    } else if (rip_rel && last.mnemonic == "jmp") {
        uint64_t iat_addr = last.addr + last.length + static_cast<uint64_t>(last.mem_disp);
        a.mov(rax, qword_ptr(iat_addr));
        a.mov(qword_ptr(r15, (int)kRipOffset), rax);
    } else if (last.is_ret) {
        a.mov(rax, qword_ptr(r15, (int)VCPU_RSP * 8)); a.mov(rcx, qword_ptr(rax));
        a.add(rax, 8); a.mov(qword_ptr(r15, (int)VCPU_RSP * 8), rax);
        a.mov(qword_ptr(r15, (int)kRipOffset), rcx);
    } else if (last.is_call) {
        a.mov(rax, qword_ptr(r15, (int)VCPU_RSP * 8)); a.sub(rax, 8);
        a.mov(qword_ptr(r15, (int)VCPU_RSP * 8), rax); a.mov(rcx, next_rip);
        a.mov(qword_ptr(rax), rcx);
        if (last.branch_target != 0) a.mov(rax, last.branch_target);
        else if (last.op_types[0]==1 && last.reg_ids[0]>=0) a.mov(rax, qword_ptr(r15, last.reg_ids[0]*8));
        else a.mov(rax, 0);
        a.mov(qword_ptr(r15, (int)kRipOffset), rax);
    } else if (last.mnemonic == "jmp") {
        if (last.branch_target != 0) a.mov(rax, last.branch_target);
        else if (last.op_types[0]==1 && last.reg_ids[0]>=0) a.mov(rax, qword_ptr(r15, last.reg_ids[0]*8));
        else a.mov(rax, 0);
        a.mov(qword_ptr(r15, (int)kRipOffset), rax);
    } else if (last.category == ZYDIS_CATEGORY_SYSCALL) {
        a.mov(eax, dword_ptr(r15, (int)VCPU_RAX * 8));
        a.mov(r10, qword_ptr(r15, (int)VCPU_RCX * 8));
        a.mov(rdx, qword_ptr(r15, (int)VCPU_RDX * 8));
        a.mov(r8,  qword_ptr(r15, (int)VCPU_R8  * 8));
        a.mov(r9,  qword_ptr(r15, (int)VCPU_R9  * 8));
        a.mov(rsp, qword_ptr(r15, (int)VCPU_RSP * 8));         // switch to sim RSP for stack args
        a.and_(rsp, -16);
        a.sub(rsp, 0x28);
        a.syscall();
        a.add(rsp, 0x28);
        a.mov(qword_ptr(r15, (int)VCPU_RSP * 8), rsp);         // save sim RSP
        a.mov(rsp, qword_ptr(r15, (int)kSavedRspOff));         // restore real RSP
        a.mov(qword_ptr(r15, (int)VCPU_RAX * 8), rax);
        a.mov(rax, next_rip);
        a.mov(qword_ptr(r15, (int)kRipOffset), rax);
    } else {
        int cc = GetJccCond(last.mnemonic);
        if (cc >= 0 && last.branch_target != 0) {
            Label Lt = a.new_label(), Ld = a.new_label();
            a.mov(rdx, qword_ptr(r15, (int)kFlagsOffset));
            EmitJccTest(a, cc, Lt);
            a.mov(rax, next_rip); a.mov(qword_ptr(r15, (int)kRipOffset), rax); a.jmp(Ld);
            a.bind(Lt);
            a.mov(rax, last.branch_target); a.mov(qword_ptr(r15, (int)kRipOffset), rax);
            a.bind(Ld);
        } else { a.mov(rax, next_rip); a.mov(qword_ptr(r15, (int)kRipOffset), rax); }
    }
    a.pop(r15); a.pop(r14); a.pop(r13); a.pop(r12);
    a.pop(rsi); a.pop(rdi); a.pop(rbp); a.pop(rbx);
    a.ret();
}

PatchedBlock CreatePatchedBlock(
    const std::vector<DecodedInstr>& block, uint64_t next_rip,
    VirtualCPU* cpu, bool tracing, const char* const* text_ptrs,
    const uint8_t* raw_code, JitRuntime* rt) {
    PatchedBlock result = {nullptr, 0};
    if (block.empty()) return result;

    uint64_t vcpu = reinterpret_cast<uint64_t>(cpu);
    const auto& last = block.back();
    const char* first_text = (text_ptrs && !block.empty()) ? text_ptrs[0] : nullptr;
    if (!first_text) first_text = block[0].text.c_str();

    size_t code_bytes_len = 0;
    for (size_t i = 0; i + 1 < block.size(); i++) code_bytes_len += block[i].length;

    CodeHolder code; code.init(rt->environment());
    Assembler a(&code);
    Label L_load=a.new_label(), L_mirror=a.new_label(), L_copied=a.new_label(), L_exit=a.new_label();

    a.bind(L_load); EmitLoadStub(a, vcpu, L_mirror);
    a.bind(L_mirror); EmitMirrorStub(a, vcpu, L_copied, block[0].addr, first_text, tracing);

    uint64_t base_addr = block[0].addr;

    a.bind(L_copied);
    if (tracing) {
        for (size_t i = 0; i + 1 < block.size(); i++) {
            if (i > 0) {
                const char* t = nullptr;
                if (text_ptrs) t = text_ptrs[i];
                if (!t) t = block[i].text.c_str();
                EmitPerInsnTrace(a, vcpu, block[i].addr, t);
            }
            size_t off = block[i].addr - base_addr;
            if (block[i].mem_is_rip_relative) {
                auto rw = RewriteRipRel(raw_code + off, block[i]);
                a.embed(rw.empty() ? raw_code + off : rw.data(),
                        rw.empty() ? block[i].length : (uint32_t)rw.size());
            } else {
                a.embed(raw_code + off, block[i].length);
            }
        }
    } else {
        for (size_t i = 0; i + 1 < block.size(); i++) {
            size_t off = block[i].addr - base_addr;
            if (block[i].mem_is_rip_relative) {
                auto rw = RewriteRipRel(raw_code + off, block[i]);
                a.embed(rw.empty() ? raw_code + off : rw.data(),
                        rw.empty() ? block[i].length : (uint32_t)rw.size());
            } else {
                a.embed(raw_code + off, block[i].length);
            }
        }
    }
    a.bind(L_exit);
    const char* term_text = nullptr;
    if (code_bytes_len > 0) {
        term_text = (text_ptrs && block.size() > 0) ? text_ptrs[block.size() - 1] : nullptr;
        if (!term_text) term_text = last.text.c_str();
    }
    EmitExitTrampoline(a, vcpu, last, next_rip, term_text, term_text ? last.addr : 0);

    void* fn = nullptr;
    Error err = rt->add(&fn, &code);
    if (static_cast<uint32_t>(err) != 0) return result;

    result.exec_mem = fn; result.total_size = 0;
    return result;
}
