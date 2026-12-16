# The PowerPC recompiler: a plan for review

Roadmap step 6 for Model 3. This is a plan only, for Jake to review before any code is written. Per
the house rule, the recompiler is laid out as arqGBA's (`JBA/src/cpu`): the same files, pieces and
names where they fit. arqMDL's i960 recompiler (`src/cpu/i960`) already follows that layout and is
the nearest example. Anything arqGBA lacks is listed as a question at the end, not built on my own.

## Why it is needed

On a Pi 5 core, 600 frames from a 3D scene take 13.4 s with the GPU renderer, about 45 fps. The
PowerPC interpreter (`src/cpu/ppc`) is the largest remaining cost there, about 30% of the time
(shared note `arqmdl-pi5-profile.md`). The roadmap expects Model 3 to need the recompiler on every
ARM device.

Model 3 suits a recompiler better than Model 2 did. The board runs the PowerPC a whole scan line at
a time (`model3.c`'s `runTo`), thousands of cycles, stopping early only for the sound board's 1 ms
interrupt and the end of a Real3D DMA. The i960 was held back because the 500 kHz serial clock cut
every slice to 25 cycles; nothing like that happens here.

## Layout (as arqGBA's)

In `src/cpu/ppc/`:

| File | What it holds, as in arqGBA |
|---|---|
| `jit.h` | The board's view: `struct PpcBoard` (the exact CPU's state, memory pages, the code memories, the exact CPU's step and execute, its loads and stores, the frame count), `jitInit`, `jitDeinit`, `jitRunLoop`, `jitCodeWritten` |
| `jit-internal.h` | Blocks, links, lookup table, block hash, code maps, forms, idle loops, site cache |
| `jit-compile.h` | What doesn't depend on the host: cycle counts (MAME's, as the interpreter has them), liveness, branch targets, idle-loop recognition |
| `jit-layout.h` | Code memory in 1 MiB stretches, bodies apart from cold code, carving, reclaiming slots |
| `jit-tiny.h` | Tiny shared routines for the ARM backend |
| `decode.c`, `decode.h` | PowerPC instructions into the `Inst` list the backends compile |
| `jit.c` | The run loop, block lookup and linking, careful copies, code maps, idle loops, diagnostics |
| `nojit.c` | Hosts without a backend: the exact CPU only |
| `x64/backend.c`, `a64/backend.c` | The backends, on Arqulators' `emit/` (as the i960's) |

Build switch `ARQMDL_PPC_JIT` (on where there is a backend), and environment variables named as the
i960's: `ARQMDL_PPC_JIT_STATS`, `_PERFMAP`, `_DUMP`, `_SMCLOG`, `_STEP`.

## The mechanisms, mapped from arqGBA

- **Compiled code counts its own cycles.** It uses the interpreter's MAME cycle counts, so the time
  base and decrementer read exactly as they do now.
- **The exact fallback.** When an event falls inside a block, a careful copy with a check before each
  instruction takes over, and the exact CPU (`ppc.inc`) runs the instruction an event lands in.
  Events inside a slice are:
  - the decrementer passing zero with MSR[EE] set;
  - an interrupt line the board raises during a store (I/O writes);
  - the doze, nap and sleep modes.
- **Instructions left to the exact CPU**, as arqGBA leaves its rarer ARM modes:
  - `mtmsr`, `rfi`, `sc`;
  - the BAT, SR and TLB writes and `tlbie`;
  - the SPRs other than LR, CTR and XER;
  - `mftb`, which compiled code first brings up to date;
  - cache-control instructions other than the no-ops;
  - any exception.
- **Block linking**, with the lookup table and block hash.
- **Hot and cold code** in stretches, as `jit-layout.h` lays them out, and **tiny routines** on AArch64.
- **Code maps and self-modifying code.** Code runs from the program ROM (never changes) and from
  RAM. RAM words that compiled code depends on are marked baked, patchable, tail or checked. Writes
  to them recompile, patch, or switch between up to four forms, as in arqGBA.
- **Idle loops.** Provably idle loops, and waiting loops that span calls once the exact CPU has seen
  them go round twice the same way, skip to the next event. Model 3 games wait for the vertical blank
  and the Real3D's status, so this may matter more than anything else.
- **Loads and stores.** Pages map straight to memory for RAM and ROM, as in arqGBA. Anything else
  calls the board's read and write. The guest is big-endian, so loads and stores swap bytes (`rev`,
  `bswap` or `movbe`).
- **Flags.** arqGBA's liveness for CPSR flags becomes liveness for CR fields and XER[CA, OV, SO].
  Most PowerPC instructions set no flags, so this is smaller than ARM's.

## Order of work

0. **Measure before building.** Record, without changing behaviour, on all 62 complete sets:
   - how often translation is on and how the BATs map code and data;
   - where code runs (ROM or RAM);
   - how often RAM code is written;
   - which instructions are run most, the floating-point share among them;
   - where the games' waiting loops are.

   These counts decide items 1 to 3 of the questions below.
1. **x86-64 backend**, integer instructions, loads and stores, branches and linking. Everything else
   goes to the exact CPU.
2. **Run-by-run checks.** Every set against the interpreter, registers and memory at each slice end,
   as the i960's `ARQMDL_RUNLOG` check does. ppcfuzz's programs are also run through the recompiler
   and compared with the interpreter.
3. **Floating point**: compiled loads, stores and moves. The arithmetic calls the interpreter's
   (`ppc_fpArith`, now with its quick path), so FPSCR stays exact.
4. **Code maps, forms and idle loops**, each measured with every set's hashes unchanged.
5. **AArch64 backend** with tiny routines. Timed on the Pi 5, the Nova and the RP5.
6. **The Mode option.** If the recompiler is exact, every mode may use it; otherwise only Balanced
   and Fast, as for the i960.

Each step ends with the 62-set sweep: every frame's picture, the sound and the end state, the same
as the interpreter's.

## Questions for Jake (mechanisms arqGBA lacks)

1. **Address translation.** arqGBA has no MMU. The 603e translates through BATs and software-loaded
   TLBs. The plan keys blocks by effective address and a translation generation number. The number
   goes up whenever the exact CPU writes a BAT, a segment register or the TLB, or changes MSR[IR],
   [DR] or [PR], and compiled code checks it at block entry. Is that addition OK, or should
   translated code be left to the exact CPU entirely, if step 0 shows the games rarely need it?
2. **Floating point.** arqGBA has no FPU. The plan compiles FP loads, stores and register moves, and
   calls the interpreter's routines for the arithmetic to keep FPSCR exact. Compiling the arithmetic
   inline would be faster but is new design. Is calling out fine to start with?
3. **Instruction cache instructions.** PowerPC games run `icbi` and `isync` after writing code. The
   plan leaves arqGBA's code maps as the only way stale code is caught, and treats `icbi` as a no-op.
   Should `icbi` also drop blocks, which arqGBA has no equivalent of?
4. **Backends.** arqGBA has x86-64, AArch64 and 32-bit ARM. The i960's has x86-64 and AArch64. Model 3
   on 32-bit ARM devices is unlikely to reach full speed. Skip the 32-bit ARM backend, as the i960 did?
