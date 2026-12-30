# The PowerPC recompiler: a plan for review

Roadmap step 6 for Model 3. This is a plan only, for the maintainer to review before any code is written. Per
the house rule, the recompiler is laid out as arqGBA's (`JBA/src/cpu`): the same files, pieces and
names where they fit. arqMDL's i960 recompiler (`src/cpu/i960`) already follows that layout and is
the nearest example. Anything arqGBA lacks is listed as a question at the end, not built on my own.

## Status

The maintainer answered the four questions below with their suggestions (blocks keyed by address with lookups
dropped on IBAT or MSR[IR] changes, FP arithmetic called out, `icbi` drops every block, x86-64 and
AArch64 only), and asked for the recompiler to follow arqGBA's `src/cpu` wherever it can.

- **Steps 1 and 2, done** (branch `ppc-jit`). The x86-64 backend compiles the integer instructions,
  loads and stores, branches and linking; everything else goes to the exact CPU. Checks:
  `ARQMDL_PPC_RUNLOG` writes the CPU's state at every slice end and the RAM's hash at every frame's
  end; all 62 Model 3 sets give the same log, picture, sound and end state as the interpreter over
  300 frames. `ARQMDL_PPC_STATELOG` logs the state before every instruction the interpreter runs and
  every block the recompiler enters, to find where two runs part. `ppcfuzz jit` runs a fuzz program
  through both: 100,000 cases with the same output, cycles and instruction counts.
- **Step 3, done.** FP loads, stores and moves (`lfs`, `lfd`, `stfs`, `stfd`, `stfiwx` and their
  update and indexed forms; `fmr`, `fneg`, `fabs`, `fnabs` without Rc) are compiled; a single that
  would need a denormal, an unaligned double and FP turned off in the MSR go to the exact CPU. FP
  arithmetic is still called out. The byte-reversed loads and stores are compiled too.
- **Code and data through the TLB.** Model 3 runs much of its code and data through page tables,
  which first went to the exact CPU (the slowest sets ran at half the interpreter's speed). Blocks may
  now be fetched through the TLB: such a block checks the exact CPU's fetch page on entry, filling it
  as the exact CPU's fetch does, and steps if the page holds other code. Data accesses keep a small
  table of 4 KB pages the TLB has translated, writing the TLB's LRU bit on a hit as a TLB hit does;
  `mtsr`, `mtsrin`, `tlbie`, `tlbld`, `tlbli`, a DBAT write and a flush empty it. All 62 sets still
  match the interpreter in log, picture, sound and end state, and `ppcfuzz jit` still agrees.
- **Modes.** As it does just what the exact CPU does, the recompiler runs in every mode;
  `ARQMDL_PPC_JIT=0` in the environment turns it off. `ARQMDL_TIME` fixes the RTC's clock, so that
  two runs read the same time.
- **Step 4, idle loops, done** (as arqGBA's loops that span blocks and calls). Model 3 games spend
  most of their cycles waiting: in the interpreter's profiles (`ARQMDL_PPC_PCPROF`), 40-90% of each
  set's cycles go round a loop polling RAM or the comm board's registers. A block ending in a branch
  back makes a span; runs ending in a span often enough make its head an idle head, which leaves for
  the run loop once per run; there the exact CPU goes round twice, and if both times round match
  (state, cycles, instructions, loads and stores), later arrivals in that state skip the times round
  left before the run ends, after checking what the loop reads. A run is the PowerPC's event: the
  board's devices run between runs, so within one nothing but the CPU changes what a loop reads. The
  board says what a loop may read (`idlePeek`: the RAM, the ROM and the comm board) and keeps the
  comm board's access count (`idleRepeat`). Loops that read the time base or the decrementer are
  left alone, since a probe can't see the time change. All 62 sets still match the interpreter on
  both backends.
- **Step 5, AArch64 backend, done** (`a64/backend.c`, a port of the x86-64 one): all 62 sets match
  the interpreter on the RP5, and `ppcfuzz jit` agrees.
- **Cheaper slow paths.** An aligned access whose translation raises nothing goes from the slow
  path straight to the board's bus (`physAccess`); `mftb` and `mfspr` of DEC are made in the
  execute helper without the exact CPU's fetch and decode; `tlbld` and `tlbie` drop only their set
  from the TLB translations compiled code keeps. Idle loops may also wait on the system and DMA
  registers, and their state holds the fetch's page as the head's fetch leaves it.
- **Timings** (CPU renderer, one core, `ARQMDL_TIME` fixed, the same pictures and sound as the
  interpreter). The halftop's i7-10510U, 1200 frames (20.9 s of game time): interpreter, then
  recompiler, in seconds.

  | Set | Interpreter | Recompiler | Speed-up |
  |---|---|---|---|
  | Step 1.5 racer | 31.8 | 7.6 | 4.2x |
  | Step 1.5 endurance racer | 28.0 | 7.4 | 3.8x |
  | Step 1.0 fighter | 36.4 | 24.6 | 1.5x |
  | Step 2.1 racer | 58.1 | 12.3 | 4.7x |
  | Step 2.0 motorbike racer | 51.0 | 41.6 | 1.2x |
  | Step 2.1 brawler | 25.8 | 17.8 | 1.5x |
  | Step 2.1 space shooter | 40.5 | 4.8 | 8.5x |
  | Step 2.1 ambulance driver | 14.1 | 11.0 | 1.3x |

  The RP5's A77 core (2.42 GHz), 600 frames (10.4 s of game time), in the same order: 14.1 to
  4.2, 13.1 to 4.2, 11.1 to 6.0, 28.4 to 10.3, 18.0 to 12.9, 10.3 to 5.4, 19.1 to 2.9 and 9.6 to
  7.1 seconds: every set but the motorbike racer faster than full speed on one core, before the
  GPU renderer takes the drawing. What is left is mostly drawing, sound, and floating-point
  arithmetic in the exact CPU (its host rounding-mode and exception-flag calls cost as much as the
  arithmetic).
- Not yet: step 6 is moot (the recompiler runs in every mode); loops that wait on the decrementer
  or the time base (left to compiled code, with the time read made cheaply); and from arqGBA the
  careful copies, patchable words and forms, code memory stretches, and guest registers held in
  host registers. arqGBA's tiny routines have no counterpart: they share the GBA's wait-state
  sequences, and the PowerPC's costs are fixed.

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
- **The exact fallback.** When an event falls inside a block, a careful copy with a check before
  each instruction takes over, and the exact CPU (`ppc.inc`) runs the instruction an event lands in.
  Events inside a slice are:
  - the decrementer passing zero with MSR[EE] set;
  - an interrupt line the board raises during a store (I/O writes);
  - the doze, nap and sleep modes.
- **Instructions left to the exact CPU**, as arqGBA leaves its rarer ARM modes:
  - `mtmsr`, `rfi`, `sc`;
  - the BAT, SR and TLB writes and `tlbie`;
  - the SPRs other than LR, CTR and XER;
  - cache-control instructions other than the no-ops;
  - any exception.
- **The time base.** `mftb` is compiled, reading the time base from compiled code's own count: it
  is up to 6.4% of one family's instructions, inside its waiting loops.
- **Block linking**, with the lookup table and block hash.
- **Hot and cold code** in stretches, as `jit-layout.h` lays them out, and **tiny routines** on
  AArch64.
- **Code maps and self-modifying code.** Code runs from the program ROM (never changes) and from
  RAM. RAM words that compiled code depends on are marked baked, patchable, tail or checked. Writes
  to them recompile, patch, or switch between up to four forms, as in arqGBA.
- **Idle loops.** Provably idle loops, and waiting loops that span calls once the exact CPU has seen
  them go round twice the same way, skip to the next event. Model 3 games wait for the vertical
  blank and the Real3D's status, so this may matter more than anything else.
- **Loads and stores.** Pages map straight to memory for RAM and ROM, as in arqGBA. Anything else
  calls the board's read and write. The guest is big-endian, so loads and stores swap bytes (`rev`,
  `bswap` or `movbe`).
- **Flags.** arqGBA's liveness for CPSR flags becomes liveness for CR fields and XER[CA, OV, SO].
  Most PowerPC instructions set no flags, so this is smaller than ARM's.

## Order of work

0. **Measure before building.** Done; see "What the games do" below.
1. **x86-64 backend**, integer instructions, loads and stores, branches and linking. Everything else
   goes to the exact CPU.
2. **Run-by-run checks.** Every set against the interpreter, registers and memory at each slice end,
   as the i960's `ARQMDL_RUNLOG` check does. ppcfuzz's programs are also run through the recompiler
   and compared with the interpreter.
3. **Floating point**: compiled loads, stores and moves. The arithmetic calls the interpreter's
   (`ppc_fpArith`, now with its quick path), so FPSCR stays exact.
4. **Idle loops first, then code maps and forms**, each measured with every set's hashes unchanged.
5. **AArch64 backend** with tiny routines. Timed on the Pi 5, the Nova and the RP5.
6. **The Mode option.** If the recompiler is exact, every mode may use it; otherwise only Balanced
   and Fast, as for the i960.

Each step ends with the 62-set sweep: every frame's picture, the sound and the end state, the same
as the interpreter's.

## What the games do (measured)

A counting build of `mdlrun` (in a scratch copy, nothing of it committed) ran all 62 complete Model
3 sets for 1800 frames each, from power-on, on 2026-12-16. Figures are min / median / max over the
sets.

| What | Min | Median | Max |
|---|---|---|---|
| PowerPC instructions per frame | 0.31 M | 1.66 M | 3.15 M |
| Cycles per slice (`ppcRun` call) | 2686 | 6626 | 6783 |
| Instructions run with translation on (MSR[IR]) | 15% | 99% | 99.7% |
| Instructions run from RAM (the rest from the program ROM) | 80% | 99.4% | 99.9% |
| Instructions in loops that branch back to their own start | 0.4% | 55% | 98% |
| Instructions per taken branch | 2.6 | 3.2 | 9.0 |
| The same, those loops aside | 2.3 | 7.3 | 15 |
| Distinct blocks run | 63 | 1573 | 12240 |
| Distinct code words run | 410 | 10040 | 49350 |
| Floating-point instructions, all kinds | 0% | 0.02% | 17% |
| FP arithmetic, single / double | | | 7.1% / 1.5% |
| `mftb` | 0.03% | 0.09% | 6.4% |
| `mtmsr`, `mfmsr` | 0.03% | 0.08% | 10% |
| `sc`, `rfi` | 0% | 0.04% | 0.39% |
| BAT and SDR1 writes per frame | 0.009 | 0.017 | 0.019 |
| Segment register writes per frame | 0.009 | 1.4 | 45000 |
| TLB loads and invalidates per frame | 0.04 | 3.8 | 940 |
| External interrupts per frame | 0 | 406 | 1316 |
| ITLB misses per frame | 0 | 0 | 8.3 |
| `icbi` per frame | 0 | 0 | 0.0006 |
| `isync` per frame | 0.006 | 415 | 1332 |

What follows from them:

- **Waiting dominates.** In 41 of 62 sets the hottest block is a loop branching to itself, and the
  median set spends 55% of its instructions in such loops (up to 98%). Idle-loop handling is likely
  worth more than anything else in the plan, so it moves up the order below.
- **Blocks are short.** Outside those loops a taken branch comes every 7 instructions or so, so
  linking and cheap block entry matter more than optimising long blocks.
- **Code is fetched untranslated in effect.** Every translated code fetch in all 62 sets has the
  same physical as effective address. In 58 sets code goes only through BATs, written about 30 times
  per run, all during boot. In the other 4 (two titles) code also goes through pages, still with
  EA = PA, with at most 8 ITLB misses a frame. Data translation is busier: up to 940 TLB loads and
  45000 segment register writes a frame.
- **Code is not rewritten.** No set runs `icbi` more than once in 1800 frames (14 sets
  once).
  Only one set stores to words it has run as code: 19310 stores, each to a different word, all after
  frame 600, and they turned out to be its error handler's stack (below), not code being changed.
- **Floating point is uneven.** The median set runs almost none, but the 3D sports and action titles
  run 5-17% FP instructions, a third to a half of them arithmetic.
- **Two families looked stuck rather than typical.** Four revisions of one title ran 85% of the
  time with translation off, in a storm of 45000 DTLB misses and as many segment register writes
  per frame: an emulation fault (they were given the wrong PCI bridge), fixed in f81e178, after
  which they play their attract. One other set (the only one rewriting code) takes 220000 program
  exceptions per frame after its own fatal-error screen, as in MAME; its stores to code are that
  error handler's stack running down over everything. The table above predates the fix; the rest
  of the conclusions hold without these sets.

## Questions for the maintainer (mechanisms arqGBA lacks)

1. **Address translation.** arqGBA has no MMU. The 603e translates through BATs and software-loaded
   TLBs. A generation number bumped on every BAT, segment register or TLB write would flush the
   block lookups up to tens of thousands of times a frame, so the numbers argue against the first
   draft's idea. They suggest instead: blocks keyed by physical address (EA = PA for all code in all
   sets), each block entry translating its address through the same fetch-page cache the interpreter
   uses, and lookups dropped only on instruction BAT writes or a change of MSR[IR]. Data accesses
   translate through a compiled-in check of the data BATs and fall back to the exact CPU's
   translation otherwise. Is that addition OK?
2. **Floating point.** arqGBA has no FPU. The plan compiles FP loads, stores and register moves, and
   calls the interpreter's routines for the arithmetic to keep FPSCR exact. Compiling the arithmetic
   inline would be faster but is new design. Calls out cost most in the FP-heavy titles (up to 7%
   single-precision arithmetic). Is calling out fine to start with?
3. **Instruction cache instructions.** The plan leaves arqGBA's code maps as the only way stale code
   is caught. `icbi` runs at most once per run, so it could also safely drop every block, at
   no measurable cost. `isync` runs hundreds of times a frame and stays a no-op. Should `icbi` drop
   blocks, which arqGBA has no equivalent of, or be a no-op?
4. **Backends.** arqGBA has x86-64, AArch64 and 32-bit ARM. The i960's has x86-64 and AArch64. Model
   3 on 32-bit ARM devices is unlikely to reach full speed. Skip the 32-bit ARM backend, as the i960
   did?
