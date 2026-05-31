// jit_cond.h — Condition code helpers shared between Jcc, Cmovcc, and Setcc handlers.
//
// Condition codes are encoded as 0-15 matching the x86 Jcc/Cmovcc/Setcc opcode modulo.
//  0=O, 1=NO, 2=B/C/NAE, 3=AE/NB/NC, 4=E/Z, 5=NE/NZ,
//  6=BE/NA, 7=A/NBE, 8=S, 9=NS, 10=P/PE, 11=NP/PO,
//  12=L/NGE, 13=GE/NL, 14=LE/NG, 15=G/NLE
//
// EFLAGS bit layout:
//   bit 0: CF (carry)
//   bit 2: PF (parity)
//   bit 4: AF (auxiliary carry)
//   bit 6: ZF (zero)
//   bit 7: SF (sign)
//   bit 11: OF (overflow)
//
// Signed comparisons (L, GE, LE, G) compute SF ^ OF and check ZF.
// Unsigned comparisons (B, AE, BE, A) check CF and ZF.

#pragma once
#include <cstdint>
#include <string>

// Get Jcc condition code from mnemonic (e.g. "je" → 4, "jg" → 15).
// Returns -1 if the mnemonic is not a valid Jcc.
int GetJccCondition(const std::string& mnemonic);

// Get Cmovcc/Setcc condition code from mnemonic (e.g. "cmove" → 4, "setnbe" → 7).
// Returns -1 if the mnemonic is not a valid Cmovcc or Setcc.
int GetCcCondition(const std::string& mnemonic);
