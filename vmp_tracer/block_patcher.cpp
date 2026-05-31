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
static const uint64_t kMarker = 0xDEADBEEFCAFEBABEULL;

std::vector<RipFixup> CollectRipFixups(const uint8_t* code, size_t size, uint64_t orig_rip) {
    std::vector<RipFixup> fixups;
    ZydisDecoder d; ZydisDecoderInit(&d, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
    size_t off = 0;
    while (off < size) {
        ZydisDecodedInstruction insn;
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&d, code + off, size - off, &insn, ops))) break;
        for (ZyanU8 i = 0; i < insn.operand_count_visible; i++)
            if (ops[i].type == ZYDIS_OPERAND_TYPE_MEMORY && ops[i].mem.base == ZYDIS_REGISTER_RIP)
                fixups.push_back({off, (uint8_t)ops[i].mem.disp.offset, (uint8_t)(ops[i].mem.disp.size / 8), (uint64_t)ops[i].mem.disp.value});
        off += insn.length;
    }
    return fixups;
}

void ApplyRipFixups(uint8_t* code, size_t size, uint64_t orig_base, uint64_t new_base, const std::vector<RipFixup>& fixups) {
    ZydisDecoder d; ZydisDecoderInit(&d, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
    for (auto& f : fixups) {
        ZydisDecodedInstruction insn;
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&d, code + f.insn_offset, size - f.insn_offset, &insn, ops))) continue;
        uint64_t tgt = orig_base + f.insn_offset + insn.length + f.original_disp;
        int64_t nd = (int64_t)tgt - (int64_t)(new_base + f.insn_offset + insn.length);
        uint8_t* p = code + f.insn_offset + f.disp_offset;
        if (f.disp_size == 4) { int32_t v = (int32_t)nd; memcpy(p, &v, 4); }
        else if (f.disp_size == 1) { int8_t v = (int8_t)nd; memcpy(p, &v, 1); }
    }
}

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
    a.mov(qword_ptr(r15, 0*8), rax);   a.mov(qword_ptr(r15, 1*8), rcx);
    a.mov(qword_ptr(r15, 2*8), rdx);   a.mov(qword_ptr(r15, 3*8), rbx);
    a.lea(rax, ptr(rsp, 8)); a.mov(qword_ptr(r15, 4*8), rax);
    a.mov(qword_ptr(r15, 5*8), rbp);   a.mov(qword_ptr(r15, 6*8), rsi);
    a.mov(qword_ptr(r15, 7*8), rdi);   a.mov(qword_ptr(r15, 8*8), r8);
    a.mov(qword_ptr(r15, 9*8), r9);    a.mov(qword_ptr(r15, 10*8), r10);
    a.mov(qword_ptr(r15, 11*8), r11);  a.mov(qword_ptr(r15, 12*8), r12);
    a.mov(qword_ptr(r15, 13*8), r13);  a.mov(qword_ptr(r15, 14*8), r14);
    a.pop(rax); a.mov(qword_ptr(r15, 15*8), rax);
    a.pushfq(); a.pop(rax); a.mov(qword_ptr(r15, (int)kFlagsOffset), rax);
    a.mov(rax, rip); a.mov(qword_ptr(r15, (int)kRipOffset), rax);
    a.mov(qword_ptr(r15, (int)kTraceRspOff), rsp);
    a.mov(rsp, qword_ptr(r15, (int)kSavedRspOff));
    a.mov(rcx, vcpu); a.mov(rdx, rip);
    a.mov(r8, reinterpret_cast<uint64_t>(text));
    a.sub(rsp, 0x28);
    a.call(reinterpret_cast<uint64_t>(&TraceAfterBlock));
    a.add(rsp, 0x28);
    a.mov(r15, vcpu);
    a.mov(rsp, qword_ptr(r15, (int)kTraceRspOff));
    a.push(qword_ptr(r15, (int)kFlagsOffset)); a.popfq();
    a.mov(rax, qword_ptr(r15, 0*8));   a.mov(rcx, qword_ptr(r15, 1*8));
    a.mov(rdx, qword_ptr(r15, 2*8));   a.mov(rbx, qword_ptr(r15, 3*8));
    a.mov(rbp, qword_ptr(r15, 5*8));   a.mov(rsi, qword_ptr(r15, 6*8));
    a.mov(rdi, qword_ptr(r15, 7*8));   a.mov(r8,  qword_ptr(r15, 8*8));
    a.mov(r9,  qword_ptr(r15, 9*8));   a.mov(r10, qword_ptr(r15, 10*8));
    a.mov(r11, qword_ptr(r15, 11*8));  a.mov(r12, qword_ptr(r15, 12*8));
    a.mov(r13, qword_ptr(r15, 13*8));  a.mov(r14, qword_ptr(r15, 14*8));
    a.mov(r15, qword_ptr(r15, 15*8));
}

static void EmitLoadStub(Assembler& a, uint64_t vcpu, Label& L_next) {
    a.push(rbx); a.push(rbp); a.push(rdi); a.push(rsi);
    a.push(r12); a.push(r13); a.push(r14); a.push(r15);
    a.mov(r15, vcpu);
    a.mov(qword_ptr(r15, (int)kSavedRspOff), rsp);
    a.mov(rsp, qword_ptr(r15, 4*8));
    a.mov(rbx, qword_ptr(r15, 3*8));
    a.mov(rbp, qword_ptr(r15, 5*8));
    a.mov(rdi, qword_ptr(r15, 7*8));
    a.mov(rsi, qword_ptr(r15, 6*8));
    a.mov(r12, qword_ptr(r15, 12*8));
    a.mov(r13, qword_ptr(r15, 13*8));
    a.mov(r14, qword_ptr(r15, 14*8));
    a.mov(rax, qword_ptr(r15, 0*8));
    a.mov(rcx, qword_ptr(r15, 1*8));
    a.mov(rdx, qword_ptr(r15, 2*8));
    a.mov(r8,  qword_ptr(r15, 8*8));
    a.mov(r9,  qword_ptr(r15, 9*8));
    a.mov(r10, qword_ptr(r15, 10*8));
    a.mov(r11, qword_ptr(r15, 11*8));
    a.push(qword_ptr(r15, (int)kFlagsOffset)); a.popfq();
    a.mov(r15, qword_ptr(r15, 15*8));
    a.jmp(L_next);
}

static void EmitMirrorStub(Assembler& a, uint64_t vcpu, Label& L_target,
                           uint64_t block_rip, const char* text, bool tracing) {
    if (!tracing) { a.jmp(L_target); return; }
    a.push(r15); a.mov(r15, vcpu);
    a.mov(qword_ptr(r15, 0*8), rax); a.mov(qword_ptr(r15, 1*8), rcx);
    a.mov(qword_ptr(r15, 2*8), rdx); a.mov(qword_ptr(r15, 3*8), rbx);
    a.lea(rax, ptr(rsp, 8)); a.mov(qword_ptr(r15, 4*8), rax);
    a.mov(qword_ptr(r15, 5*8), rbp); a.mov(qword_ptr(r15, 6*8), rsi);
    a.mov(qword_ptr(r15, 7*8), rdi); a.mov(qword_ptr(r15, 8*8), r8);
    a.mov(qword_ptr(r15, 9*8), r9);  a.mov(qword_ptr(r15, 10*8), r10);
    a.mov(qword_ptr(r15, 11*8), r11); a.mov(qword_ptr(r15, 12*8), r12);
    a.mov(qword_ptr(r15, 13*8), r13); a.mov(qword_ptr(r15, 14*8), r14);
    a.pop(rax); a.mov(qword_ptr(r15, 15*8), rax);
    a.pushfq(); a.pop(rax); a.mov(qword_ptr(r15, (int)kFlagsOffset), rax);
    a.mov(rax, block_rip); a.mov(qword_ptr(r15, (int)kRipOffset), rax);
    a.mov(r12, rsp);  // save sim RSP
    a.mov(rsp, qword_ptr(r15, (int)kSavedRspOff));  // switch to real RSP
    a.mov(rcx, vcpu); a.mov(rdx, block_rip);
    a.mov(r8, reinterpret_cast<uint64_t>(text));
    a.sub(rsp, 0x28);
    a.call(reinterpret_cast<uint64_t>(&TraceAfterBlock));
    a.add(rsp, 0x28);
    a.mov(rsp, r12);  // restore sim RSP, r12 reloaded from VCPU below
    a.mov(r15, vcpu);
    a.push(qword_ptr(r15, (int)kFlagsOffset)); a.popfq();
    a.mov(rax, qword_ptr(r15, 0*8)); a.mov(rcx, qword_ptr(r15, 1*8));
    a.mov(rdx, qword_ptr(r15, 2*8)); a.mov(rbx, qword_ptr(r15, 3*8));
    a.mov(rsp, qword_ptr(r15, 4*8));
    a.mov(rbp, qword_ptr(r15, 5*8)); a.mov(rsi, qword_ptr(r15, 6*8));
    a.mov(rdi, qword_ptr(r15, 7*8)); a.mov(r8,  qword_ptr(r15, 8*8));
    a.mov(r9,  qword_ptr(r15, 9*8)); a.mov(r10, qword_ptr(r15, 10*8));
    a.mov(r11, qword_ptr(r15, 11*8)); a.mov(r12, qword_ptr(r15, 12*8));
    a.mov(r13, qword_ptr(r15, 13*8)); a.mov(r14, qword_ptr(r15, 14*8));
    a.mov(r15, qword_ptr(r15, 15*8));
    a.jmp(L_target);
}

static void EmitExitTrampoline(Assembler& a, uint64_t vcpu,
                                const DecodedInstr& last, uint64_t next_rip,
                                const char* term_text, uint64_t term_rip) {
    a.push(r15); a.mov(r15, vcpu);
    a.mov(qword_ptr(r15, 0*8), rax); a.mov(qword_ptr(r15, 1*8), rcx);
    a.mov(qword_ptr(r15, 2*8), rdx); a.mov(qword_ptr(r15, 3*8), rbx);
    a.lea(rax, ptr(rsp, 8)); a.mov(qword_ptr(r15, 4*8), rax);
    a.mov(qword_ptr(r15, 5*8), rbp); a.mov(qword_ptr(r15, 6*8), rsi);
    a.mov(qword_ptr(r15, 7*8), rdi); a.mov(qword_ptr(r15, 8*8), r8);
    a.mov(qword_ptr(r15, 9*8), r9);  a.mov(qword_ptr(r15, 10*8), r10);
    a.mov(qword_ptr(r15, 11*8), r11); a.mov(qword_ptr(r15, 12*8), r12);
    a.mov(qword_ptr(r15, 13*8), r13); a.mov(qword_ptr(r15, 14*8), r14);
    a.pop(rax); a.mov(qword_ptr(r15, 15*8), rax);
    a.pushfq(); a.pop(rax); a.mov(qword_ptr(r15, (int)kFlagsOffset), rax);
    a.mov(rsp, qword_ptr(r15, (int)kSavedRspOff));
    if (term_text && term_rip) {
        a.mov(rax, term_rip);
        a.mov(qword_ptr(r15, (int)kRipOffset), rax);
        a.mov(rcx, vcpu); a.mov(rdx, term_rip);
        a.mov(r8, reinterpret_cast<uint64_t>(term_text));
        a.sub(rsp, 0x28);
        a.call(reinterpret_cast<uint64_t>(&TraceAfterBlock));
        a.add(rsp, 0x28);
    }
    bool rip_rel = (last.op_count > 0 && last.op_types[0] == 2 && last.mem_is_rip_relative)
                || (last.op_count > 1 && last.op_types[1] == 2 && last.mem_is_rip_relative);
    if (rip_rel && last.is_call) {
        uint64_t iat_addr = last.addr + last.length + static_cast<uint64_t>(last.mem_disp);
        a.mov(rax, qword_ptr(r15, 4*8)); a.sub(rax, 8);
        a.mov(qword_ptr(r15, 4*8), rax); a.mov(rcx, next_rip);
        a.mov(qword_ptr(rax), rcx);
        a.mov(rax, qword_ptr(iat_addr));
        a.mov(qword_ptr(r15, (int)kRipOffset), rax);
    } else if (rip_rel && last.mnemonic == "jmp") {
        uint64_t iat_addr = last.addr + last.length + static_cast<uint64_t>(last.mem_disp);
        a.mov(rax, qword_ptr(iat_addr));
        a.mov(qword_ptr(r15, (int)kRipOffset), rax);
    } else if (rip_rel) {
        uint64_t target = last.addr + last.length + static_cast<uint64_t>(last.mem_disp);
        if (last.mnemonic == "lea") {
            a.mov(rax, target);
            a.mov(qword_ptr(r15, last.reg_ids[0] * 8), rax);
        } else if (last.mnemonic == "mov" && last.op_types[0] == 1) {
            a.mov(rax, qword_ptr(target));
            a.mov(qword_ptr(r15, last.reg_ids[0] * 8), rax);
        }
        a.mov(rax, next_rip);
        a.mov(qword_ptr(r15, (int)kRipOffset), rax);
    } else if (last.is_ret) {
        a.mov(rax, qword_ptr(r15, 4*8)); a.mov(rcx, qword_ptr(rax));
        a.add(rax, 8); a.mov(qword_ptr(r15, 4*8), rax);
        a.mov(qword_ptr(r15, (int)kRipOffset), rcx);
    } else if (last.is_call) {
        a.mov(rax, qword_ptr(r15, 4*8)); a.sub(rax, 8);
        a.mov(qword_ptr(r15, 4*8), rax); a.mov(rcx, next_rip);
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

    std::vector<uint8_t> copied;
    std::vector<RipFixup> fixups;
    uint64_t base_addr = block[0].addr;

    if (tracing) {
        // Per-instruction embed with trace stubs between (insn[0] traced by MirrorStub)
        a.embed(&kMarker, 8);
        a.bind(L_copied);
        for (size_t i = 0; i + 1 < block.size(); i++) {
            if (i > 0) {
                const char* t = nullptr;
                if (text_ptrs) t = text_ptrs[i - 1];
                if (!t) t = block[i - 1].text.c_str();
                EmitPerInsnTrace(a, vcpu, block[i].addr, t);
            }
            // Embed this instruction
            size_t off = block[i].addr - base_addr;
            a.embed(raw_code + off, block[i].length);
        }
        // Collect fixups on all non-terminator bytes for the search pass
        if (code_bytes_len > 0) {
            copied.resize(code_bytes_len);
            size_t bo = 0;
            for (size_t i = 0; i + 1 < block.size(); i++) {
                size_t off = block[i].addr - base_addr;
                memcpy(copied.data() + bo, raw_code + off, block[i].length);
                bo += block[i].length;
            }
            fixups = CollectRipFixups(copied.data(), code_bytes_len, base_addr);
        }
    } else {
        if (code_bytes_len > 0) {
            copied.resize(code_bytes_len);
            size_t bo = 0;
            for (size_t i = 0; i + 1 < block.size(); i++) {
                size_t off = block[i].addr - base_addr;
                memcpy(copied.data() + bo, raw_code + off, block[i].length);
                bo += block[i].length;
            }
            fixups = CollectRipFixups(copied.data(), code_bytes_len, base_addr);
            a.embed(&kMarker, 8);
        }
        a.bind(L_copied);
        if (code_bytes_len > 0)
            a.embed(copied.data(), (uint32_t)code_bytes_len);
        else
            a.nop();
    }
    a.bind(L_exit);
    const char* term_text = nullptr;
    if (code_bytes_len > 0) {  // only trace terminator for multi-insn blocks
        term_text = (text_ptrs && block.size() > 0) ? text_ptrs[block.size() - 1] : nullptr;
        if (!term_text) term_text = last.text.c_str();
    }
    EmitExitTrampoline(a, vcpu, last, next_rip, term_text, term_text ? last.addr : 0);

    void* fn = nullptr;
    Error err = rt->add(&fn, &code);
    if (static_cast<uint32_t>(err) != 0) return result;

    if (!fixups.empty()) {
        uint8_t* buf = static_cast<uint8_t*>(fn);
        for (size_t off = 0; off < 2048 - 8; off++) {
            if (memcmp(buf + off, &kMarker, 8) == 0) {
                uint8_t* embed_loc = buf + off + 8;
                ApplyRipFixups(embed_loc, code_bytes_len,
                               base_addr, reinterpret_cast<uint64_t>(embed_loc), fixups);
                break;
            }
        }
    }

    result.exec_mem = fn; result.total_size = 0;
    return result;
}
