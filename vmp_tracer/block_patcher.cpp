#include "block_patcher.h"
#include "decoder.h"
#include "virtual_cpu.h"
#include "trace_callback.h"
#include <asmjit/core.h>
#include <asmjit/x86.h>
#include <cstring>
#include <cstdio>
#include <windows.h>

using namespace asmjit;
using namespace asmjit::x86;

static constexpr size_t kRipOffset   = offsetof(VirtualCPU, rip);
static constexpr size_t kFlagsOffset = offsetof(VirtualCPU, flags);
static constexpr size_t kSavedRspOff = offsetof(VirtualCPU, saved_real_rsp);
static constexpr size_t kTraceRspOff = offsetof(VirtualCPU, trace_temp_rsp);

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

// Handle RIP-relative memory instructions generically
static void EmitRipRelHandler(Assembler& a, uint64_t vcpu, const DecodedInstr& last, uint64_t next_rip) {
    (void)vcpu;
    uint64_t target = last.addr + last.length + static_cast<uint64_t>(last.mem_disp);

    if (last.mnemonic == "lea") {
        a.mov(rax, target);
        a.mov(qword_ptr(r15, last.reg_ids[0] * 8), rax);
    } else if (last.op_types[0] == 1 && last.op_types[1] == 2) {
        // reg = reg OP [rip+disp]
        int dst = last.reg_ids[0];
        a.mov(rdx, target);  // load target address into rdx
        if (last.mnemonic == "mov") {
            a.mov(rax, qword_ptr(rdx));
        } else if (last.mnemonic == "add") {
            a.mov(rax, qword_ptr(r15, dst * 8));
            a.add(rax, qword_ptr(rdx));
            a.pushfq(); a.pop(r8);
        } else if (last.mnemonic == "sub") {
            a.mov(rax, qword_ptr(r15, dst * 8));
            a.sub(rax, qword_ptr(rdx));
            a.pushfq(); a.pop(r8);
        } else if (last.mnemonic == "cmp") {
            a.mov(rax, qword_ptr(r15, dst * 8));
            a.sub(rax, qword_ptr(rdx));
            a.pushfq(); a.pop(r8);
        } else if (last.mnemonic == "xor") {
            a.mov(rax, qword_ptr(r15, dst * 8));
            a.xor_(rax, qword_ptr(rdx));
            a.pushfq(); a.pop(r8);
        } else if (last.mnemonic == "and") {
            a.mov(rax, qword_ptr(r15, dst * 8));
            a.and_(rax, qword_ptr(rdx));
            a.pushfq(); a.pop(r8);
        } else if (last.mnemonic == "or") {
            a.mov(rax, qword_ptr(r15, dst * 8));
            a.or_(rax, qword_ptr(rdx));
            a.pushfq(); a.pop(r8);
        } else if (last.mnemonic == "test") {
            a.mov(rax, qword_ptr(r15, dst * 8));
            a.and_(rax, qword_ptr(rdx));
            a.pushfq(); a.pop(r8);
        } else if (last.mnemonic == "movsx" || last.mnemonic == "movsxd") {
            a.movsxd(rax, qword_ptr(rdx));
        } else if (last.mnemonic == "movzx") {
            a.mov(rax, qword_ptr(rdx));
            a.mov(eax, eax);
        } else { return; }
        a.mov(qword_ptr(r15, dst * 8), rax);
        if (last.mnemonic != "mov" && last.mnemonic != "movsx" &&
            last.mnemonic != "movsxd" && last.mnemonic != "movzx") {
            a.mov(qword_ptr(r15, (int)kFlagsOffset), r8);
        }
    } else if (last.op_types[0] == 2 && last.op_types[1] == 1) {
        int src = last.reg_ids[1];
        a.mov(rdx, target);
        if (last.mnemonic == "mov") {
            a.mov(rax, qword_ptr(r15, src * 8));
            a.mov(qword_ptr(rdx), rax);
        } else {
            a.mov(rax, qword_ptr(r15, src * 8));
            if (last.mnemonic == "add") {
                a.add(qword_ptr(rdx), rax);
            } else if (last.mnemonic == "sub") {
                a.sub(qword_ptr(rdx), rax);
            } else if (last.mnemonic == "xor") {
                a.xor_(qword_ptr(rdx), rax);
            } else if (last.mnemonic == "and") {
                a.and_(qword_ptr(rdx), rax);
            } else if (last.mnemonic == "or") {
                a.or_(qword_ptr(rdx), rax);
            }
            a.pushfq(); a.pop(r8);
            a.mov(qword_ptr(r15, (int)kFlagsOffset), r8);
        }
    } else if (last.op_types[0] == 2 && last.op_types[1] == 4) {
        a.mov(rdx, target);
        if (last.mnemonic == "cmp") {
            a.mov(rax, qword_ptr(rdx));
            a.sub(rax, last.immediates[1]);
            a.pushfq(); a.pop(r8);
            a.mov(qword_ptr(r15, (int)kFlagsOffset), r8);
        } else if (last.mnemonic == "mov") {
            a.mov(rax, last.immediates[1]);
            a.mov(qword_ptr(rdx), rax);
        } else {
            a.mov(rax, qword_ptr(rdx));
            if (last.mnemonic == "add") a.add(rax, last.immediates[1]);
            else if (last.mnemonic == "sub") a.sub(rax, last.immediates[1]);
            else if (last.mnemonic == "xor") a.xor_(rax, last.immediates[1]);
            else if (last.mnemonic == "and") a.and_(rax, last.immediates[1]);
            else if (last.mnemonic == "or") a.or_(rax, last.immediates[1]);
            a.mov(qword_ptr(rdx), rax);
            a.pushfq(); a.pop(r8);
            a.mov(qword_ptr(r15, (int)kFlagsOffset), r8);
        }
    } else if (last.op_types[0] == 2 && last.op_types[1] == 1) {
        int src = last.reg_ids[1];
        if (last.mnemonic == "mov") {
            a.mov(rax, qword_ptr(r15, src * 8));
            a.mov(qword_ptr(target), rax);
        } else {
            a.mov(rax, qword_ptr(r15, src * 8));
            if (last.mnemonic == "add") {
                a.add(qword_ptr(target), rax);
            } else if (last.mnemonic == "sub") {
                a.sub(qword_ptr(target), rax);
            } else if (last.mnemonic == "xor") {
                a.xor_(qword_ptr(target), rax);
            } else if (last.mnemonic == "and") {
                a.and_(qword_ptr(target), rax);
            } else if (last.mnemonic == "or") {
                a.or_(qword_ptr(target), rax);
            }
            a.pushfq(); a.pop(r8);
            a.mov(qword_ptr(r15, (int)kFlagsOffset), r8);
        }
    } else if (last.op_types[0] == 2 && last.op_types[1] == 4) {
        // op [rip+disp], imm  (cmp/add/sub/etc. with immediate)
        if (last.mnemonic == "cmp") {
            a.mov(rax, qword_ptr(target));
            a.sub(rax, last.immediates[1]);
            a.pushfq(); a.pop(r8);
            a.mov(qword_ptr(r15, (int)kFlagsOffset), r8);
        } else if (last.mnemonic == "mov") {
            a.mov(rax, last.immediates[1]);
            a.mov(qword_ptr(target), rax);
        } else {
            // Add/sub/xor/and/or with memory and immediate
            a.mov(rax, qword_ptr(target));
            if (last.mnemonic == "add") a.add(rax, last.immediates[1]);
            else if (last.mnemonic == "sub") a.sub(rax, last.immediates[1]);
            else if (last.mnemonic == "xor") a.xor_(rax, last.immediates[1]);
            else if (last.mnemonic == "and") a.and_(rax, last.immediates[1]);
            else if (last.mnemonic == "or") a.or_(rax, last.immediates[1]);
            a.mov(qword_ptr(target), rax);
            a.pushfq(); a.pop(r8);
            a.mov(qword_ptr(r15, (int)kFlagsOffset), r8);
        }
    }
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
        EmitRipRelHandler(a, vcpu, last, next_rip);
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
            a.embed(raw_code + off, block[i].length);
        }
    } else {
        std::vector<uint8_t> copied(code_bytes_len);
        size_t bo = 0;
        for (size_t i = 0; i + 1 < block.size(); i++) {
            size_t off = block[i].addr - base_addr;
            memcpy(copied.data() + bo, raw_code + off, block[i].length);
            bo += block[i].length;
        }
        a.embed(copied.data(), (uint32_t)code_bytes_len);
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
