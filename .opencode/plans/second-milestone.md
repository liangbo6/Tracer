# Second Milestone Plan: Bug Fixes + mul/div/imul/idiv + NativeBridge RSP

## Phase A: Bug Fixes (jit_compiler.cpp)

### A1. Fix `EmitCwd` — emit correct width instruction
**File**: `vmp_tracer/jit_compiler.cpp`
**Current**: Always emits `cwd` (16-bit sign-extend AX→DX:AX).
**Fix**: Take `int size` parameter. Based on decoded operand size:
- 2 bytes (16-bit) → `cwd`
- 4 bytes (32-bit) → `cdq`
- 8 bytes (64-bit) → `cqo`

**Dispatch change**: Pass `instr.op_sizes[0]` from the `cqo`/`cdq`/`cwd` branch.

### A2. Fix `EmitMovRegReg` — sub-register size aware
**Current**: Always 64-bit via `a.mov(rax, VReg(src)); a.mov(VReg(dst), rax);`
**Fix**: Take `int size` parameter. Use `PickReg`:
- Load src into rax, cast to sub-register
- Load dst into rdx, cast to sub-register  
- `a.mov(rd, rs)`, store back

### A3. Fix `EmitMovImmToReg` — sub-register size aware
**Current**: Always writes 64-bit immediate.
**Fix**: Take `int size` parameter. For 8/16-bit: read current dst, patch low bits with imm, write back.

### A4-5. Fix memory access handlers — operand size aware
**Current**: All memory handlers use `qword_ptr`.
**Fix**: Helper `static x86::Mem MemPtr(const x86::Gp& base, int bytes)` that returns `byte_ptr`/`word_ptr`/`dword_ptr`/`qword_ptr`. Apply to:
- `EmitMovRegMem`
- `EmitMovMemReg`
- `EmitAddRegMem`
- `EmitSubRegMem`
- `EmitXorRegMem`
- `EmitAndRegMem`
- `EmitOrRegMem`
- `EmitCmpRegMem`
- `EmitCmpMemReg`
- `EmitTestRegMem`
- `EmitTestMemReg`
- `EmitAddMemReg` (read size from op_sizes[0])
- `EmitSubMemReg`
- `EmitXorMemReg`
- `EmitAndMemReg`
- `EmitOrMemReg`

**Dispatch changes**: Pass `op_sizes[0]` (or `op_sizes[1]` for mem-write forms) to size-aware handlers.

### A6. Fix `EmitCallIndirect` — use `EmitComputeAddress` for memory-indirect
**Current**: Only handles RIP-relative. For `call [reg+disp]`, reads wrong address.
**Fix**: When `op_types[0] == 2` (memory), call `EmitComputeAddress` to get the effective address in rdx, then `a.mov(rax, qword_ptr(rdx))`. Fall back to RIP-relative fast path if `mem_is_rip_relative && mem_base == -1 && mem_index == -1`.

## Phase B: mul/div/imul/idiv Handlers

### B1. `EmitMul` — unsigned single-operand multiply
- Form: `mul reg` or `mul [mem]`
- Algorithm: RAX × src → RDX:RAX
- CF/OF = 1 if upper half non-zero, else 0
- Other flags undefined (we can set to whatever native `mul` produces)
- Implementation: `mul src` on native registers

### B2. `EmitImul` — signed multiply (3 forms)
- **Single-op**: `imul reg` or `imul [mem]` — same as mul but signed
- **Two-op**: `imul reg, reg/mem` — reg *= src (truncated to operand size)
- **Three-op**: `imul reg, reg/mem, imm` — reg = src * imm

### B3. `EmitDiv` — unsigned divide
- Form: `div reg` or `div [mem]`
- RDX:RAX / src → RAX=quotient, RDX=remainder
- Division by zero or overflow → should crash (per design principle)

### B4. `EmitIdiv` — signed divide
- Same structure as `EmitDiv` but signed

### Decoder support check
Verify that `decoder.cpp` correctly decodes these instructions (Zydis should handle all).

## Phase C: NativeBridge RSP Setup

### C1. Load simulated RSP before native call
**Current**: Trampoline uses real RSP (whatever it happens to be).
**Fix**: Before calling the DLL function:
- Save real RSP in a non-volatile register (e.g., r12)
- Load `cpu->regs[VCPU_RSP]` into real RSP
- Subtract 0x28 for shadow space
- After call return: restore real RSP from saved value

### C2. Stack pointer after call
After the DLL call returns, the simulated RSP needs to reflect any stack changes. Read real RSP, store back to `cpu->regs[VCPU_RSP]` (subtracting shadow space offset), THEN restore real RSP.

## Test Plan

For each change, add test cases in `test_x64/main.cpp`:
- **A1**: Test `cqo` with RAX=0x8000000000000000 → RDX=0xFFFFFFFFFFFFFFFF
- **A2**: Test 8-bit and 16-bit mov between different registers
- **A3**: Test `mov al, 0x42` with pre-set high bits of RAX
- **A4-5**: Test sub-register memory moves
- **A6**: Test `call [rax+rcx*8]` indirect
- **B1-B4**: Test mul/div/imul/idiv with known values
- **C1**: Test NativeBridge with a call into a DLL that modifies RSP

## Changed Files
- `vmp_tracer/jit_compiler.cpp` — all bug fixes + mul/div handlers
- `vmp_tracer/jit_compiler.h` — no changes needed
- `vmp_tracer/native_bridge.cpp` — RSP setup
- `test_x64/main.cpp` — new tests
- `AGENTS.md` — might need minor update
