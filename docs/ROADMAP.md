# Roadmap

The order: Model 1, then Model 2 (the original board and 2A, then 2B, then 2C), then Model 3. Model 1
is the smallest whole machine, and everything on it but the V60 and its video is also on the
original Model 2. One libretro core and one app run all three families.

The hardware below is as MAME 0.289's drivers have it.

## Model 1 (10 sets, 5 parents)

- **Main processor:** NEC V60 (uPD70615) at 16 MHz. Ported (`src/cpu/v60`), tested on its own.
- **Geometry:** one Fujitsu MB86233 "TGP" at 40 MHz, running an 8 KB program ROM that comes with
  each set (three versions; MAME marks two of them as bad dumps). It takes the V60's commands through
  FIFOs and a shared RAM. Ported (`src/cpu/mb86233`), tested on its own and traced. The video board's
  two other MB86233s aren't run as processors in MAME, which does their work in C.
- **Video:** flat-shaded polygons over the System 24 tile layers; 496x384 of a 656x424 field at a
  16 MHz pixel clock, about 57.52 frames a second.
- **Sound board:** a 68000 at 10 MHz, two MultiPCMs (315-5560) and a YM3438, fed by the main board
  over a serial link at the MIDI rate. One set adds the DSB (a Z80 and MPEG audio), emulated too.
- **Also:** an I/O board with its own Z80 (two kinds, both emulated), a link board for linked
  cabinets, and one set with an i386SX tracker board (not run: in MAME it is connected to nothing).

Next, in this order:

1. Done: the V60 checked against MAME's own V60 in lockstep on random code (`tools/v60fuzz.*`, a
   test program only), each difference settled (`docs/OPEN-QUESTIONS.md`).
2. Done: the board's memory map, interrupts, timers and serial link, and the first kind of I/O board
   (its Z80, from Arqulators), traced against MAME 0.285 until a set waits for the geometry
   processor.
3. Done: the MB86233, ported from MAME's interpreter, with its tests, and the board scheduled as
   MAME schedules it.
4. Done: the tile layers and the polygons, drawn as MAME 0.289 draws them.
5. Done: the sound board: Arqulators' 68000, the MultiPCMs, the YM3438 (Arqulators' OPN) and both
   ends of the serial link, with the field timed as MAME's screen times it. The V60, the I/O board
   and the sound board trace as MAME 0.285's do for a set's first 10 fields.
6. Done: the second kind of I/O board (five sets), traced against MAME 0.285 with the V60 and the
   TGP into the 490th field of one of them.
7. Controls, options and save states for real play. Done so far: save states, the whole board,
   checked by running on from a loaded state (`mdlrun -statetest`) for every set; the controls,
   each set's from MAME's input ports, on the RetroPad; the battery-backed RAM and the EEPROM kept
   between sessions. No options yet: Model 1 has none a player needs (its DIP switches are unused).
8. Speed: the board at full speed on the slowest handhelds (Cortex-A55 and A510 cores), with
   headroom for the frontend. Profile first, then make the hot paths faster with every set's
   picture and sound unchanged wherever that can be had; any change that costs accuracy is written
   down in `docs/OPEN-QUESTIONS.md`. Timed on the test machines through arqlab. Model 1 so far, in a
   game on an RK3566 (Cortex-A55): 0.91-1.00x real time on one core, and 1.26-1.41x on two with the
   field drawn and the sound chips run on threads of their own, every set's picture and sound unchanged.

## Model 2 (90 sets, 36 parents; MAME marks 62 not working)

- **Main processor:** Intel i960KB at 25 MHz, with a floating-point unit.
- **Geometry**, by board (the i960 uploads its program at start):
  - the original Model 2: MB86234 TGP at 50 MHz, with Model 1's sound and I/O boards;
  - 2A-CRX: the MB86234; sound from a 68000 at 11.3 MHz and an SCSP; a 315-5649 I/O chip;
  - 2B-CRX: an Analog Devices ADSP-21062 SHARC at 32 MHz (MAME runs it through its recompiler unless
    told not to);
  - 2C-CRX: an MB86235 "TGPx4" at 20 MHz (MAME 0.289 builds its recompiler but runs its
    interpreter).
- **Video:** textured polygons over the System 24 tile layers, Model 1's timing.
- **Also:** the 315-5881 decryption or 315-5838 decompression chip on some sets; link, drive and
  force-feedback boards.

The i960 is an interpreter, with a recompiler laid out as arqGBA's (`src/cpu/i960/jit.h`; x86-64 and
AArch64, built where there is a backend unless `-DARQMDL_JIT=OFF`). The SHARC and MB86235 are ported from MAME's interpreters,
then given recompilers with Arqulators' emit/, since the ARM machines need them.

Next, in this order (the original board and 2A first):

1. Done: the i960, ported from MAME's interpreter (`src/cpu/i960`), tested on its own against
   Intel's manual (`tests/i960test.c`) and checked against MAME's own i960 in lockstep on random code
   on an original Model 2 board (`tools/i960fuzz.*`, a test program only), each difference settled
   (`docs/OPEN-QUESTIONS.md`).
2. Done: the original board's memory map, interrupts and timers, the i960's FIFOs to the MB86234 (the
   MB86233 port's other variant in MAME), Model 1's sound and I/O boards, the link board (as MAME 0.285
   runs it with no other cabinet), and save states (`src/model2.c`), traced against MAME 0.285 until
   the sets hand their geometry over at each vertical blank (the geometrizer only reads: nothing it
   does comes back to the i960). The i960 agrees with MAME, clocks included, over the first frames of
   the original board's sets; later, after a wait on the TGP, it is a cycle late
   (`docs/OPEN-QUESTIONS.md`), and without the clocks it agrees for as long as traced.
3. Done: the picture (`src/model2video.c`): MAME 0.289's geometrizer, z-sort, clipping and textured
   rasterizer (`model2_v.cpp`, `model2rd.ipp` and its `poly.h` setup), between the drawings of the tile
   layers Model 1 already draws, with its save state. Drawing as 0.285 did (`mdlrun -mame285`), the
   frames compared match MAME 0.285's pixel for pixel (`docs/OPEN-QUESTIONS.md`).
4. Done: 2A-CRX: the board's map, the 315-5649 I/O chip with the 93C46 on it and the cabinet's
   controls, the sound board (`src/model2snd.c`: Arqulators' 68000 and its SCSP, Mednafen's by way of
   arqSAT, with the SCSP's MIDI port as its end of the serial link), the 315-5881
   (`src/crypt5881.c`), the 315-5838 as far as MAME has it, a set's default battery-backed RAM, Model
   1's sound board where a set has it beside its own, and light guns (on 2A-CRX and on the original
   board's second I/O board). Every 2A-CRX set whose files are all there runs; drawing as 0.285 did,
   eight of nine parents match MAME 0.285's picture pixel for pixel at frame 1200, and the ninth parts
   from it after frame 600, by a clock's wait on the TGP (`docs/OPEN-QUESTIONS.md`).
5. Controls, options and speed, as for Model 1, with the drive board (its Z80, for the steering
   wheel's force feedback, which nothing on the main board reads back) as rumble. Then 2B-CRX (the
   SHARC) and 2C-CRX (the MB86235). Done so far: the drive board runs its program, its I/O as MAME
   0.285's over 5000 frames on both sets that have one, and its motor is the first pad's rumble (the
   core's one option, Input: Wheel Rumble); every set's picture, sound and state test unchanged. Speed
   so far, on a Retroid Pocket Nova in attract mode: 2.4-5.2x real time on its Cortex-X3 alone, and
   on its A510s 0.47-0.73x on one core, 0.67-0.94x on three with the field drawn on a thread of its
   own (as Model 1's is; frames end at the line before the vertical blank, where the next list is
   taken in, so the drawing has as long as it can; every set's pictures and sound the same either
   way). On the A510s the drawing is then what limits most (up to about 22 ms a frame on one core,
   against a field's 17.4); what is left on the board's thread is mostly the i960's interpreter, the
   2A sound board's SCSP (not yet on a thread: its timers interrupt the 68000) and the slices'
   events. The i960's recompiler agrees with the interpreter run by run on every set (registers and
   cycles after each slice, the RAMs every 64 slices, over 1800 frames; pictures, sound and state
   tests too). It only pays where the serial link's 500 kHz clock doesn't end a slice every 25 of the
   i960's cycles, so the core's Mode option (System: Mode) chooses: Exact runs the interpreter and ends
   slices at those edges, as MAME does; Fast and Balanced (the same, for now) run the recompiler and
   take the edges at each slice's end, catching them up whenever the i960 reads or writes the link's
   UART. Fast is the default; every set runs in it with its state test the same, and all but one end
   their attract mode on Exact's picture (the other's demo drifts). Then the polygons are made ready
   for a field first and drawn in two bands of rows (even rows on a thread of their own, odd rows on
   the drawing's), and the tile layers likewise, with the same pictures. On the Nova's three A510s, in
   Fast with both: 0.89-1.90x real time in attract mode (from 0.64-1.59x before the bands), and 0.64-1.17x
   on the RG353M's A55s (from 0.41-0.84x).

   The GPU renderer (`src/gpu`, Arqulators' gfx: Vulkan, or GL and GLES 3.0; Video: Renderer and
   Resolution, 1x to 8x) takes Model 2's polygons off the CPU. The board hands each field over as a
   scene (`struct Model2Scene`): the tile layers drawn by the CPU behind and in front of the polygons,
   and the polygons as triangles in the order the rasterizer draws them, with each color's shades.
   The GPU draws a pixel as `drawTex` does (the level from 1/z, bilinear 4-bit texels with the sheets'
   layout, wrap, mirror and clamp, the next level or micro texture blended in, the luma table), keeps
   the first polygon drawn on each pixel with the stencil, and puts the three pictures together. Its
   pictures are the CPU's but for rounding: on the sets checked, 0-20% of pixels differ, nearly all by
   a few levels of one channel (a texel's position or a level's edge a fraction apart), a few along
   polygons' edges and the edges of see-through texels. Model 1 stays on the CPU. On the Nova's A510s
   (three of them, Fast) it gives 1.58-2.38x real time on the four sets timed (0.90-1.93x drawing on
   the CPU), and 1.02-1.49x on the RG353M (0.62-1.19x). `mdlrun -gpu gl` checks it headless (EGL with
   no window); the core's GL path is checked with lrshot, its Vulkan path not yet.

   2B-CRX runs, with the SHARC (`src/cpu/sharc`: MAME 0.289's interpreter in C, checked against
   MAME's own source in lockstep on random code by `tools/sharcfuzz.cpp`), its FIFOs and flags and
   its program's upload as MAME's, its texture and luma RAM, the 8251 link to its sound board, and
   twin sticks (the right one on the face buttons, or the right analog stick past half way). Against
   MAME 0.289 at frame 1200 of attract mode, five of the fifteen parents match pixel for pixel, eight
   show the same scene a frame or more apart, and two run their attract mode where MAME stops on the
   coprocessor's error screen (`docs/OPEN-QUESTIONS.md`); Fast's pictures are Exact's. On three of
   the Nova's middle cores (its A715s and an A710), Fast with the drawing and sound on threads of their
   own: 0.96-1.56x real time on the four sets timed; on its three A510s, 0.27-0.41x (a 2A set, by
   the same measure, 0.66x). The SHARC is an interpreter, which spends much of its 32 MHz testing its
   FIFO's flags. The eighteen clones show their parents' scenes, three of them on MAME's coprocessor
   error screen where arqMDL runs on. The GPU renderer's pictures differ from the software renderer's
   in 0-3% of their pixels, scattered rounding at the edges of texels, as on 2A.

   2C-CRX runs, with the MB86235 (`src/cpu/mb86235`: MAME 0.289's interpreter in C, checked against
   MAME's own source in lockstep on random code by `tools/mb86235fuzz.cpp`), its FIFOs as the TGP's,
   its program's upload in 64-bit words, the map it shares with 2B, and the two digital sound boards
   its sets carry: the Z80 one (`src/dsb.c`, Model 1's) and the 68000 one (`src/dsb2.c`). Against MAME
   0.289, all ten parents and eight clones show MAME's picture at frame 600 or 1200 or the frame
   before it, to within 100 scattered pixels (`docs/OPEN-QUESTIONS.md`); state tests pass, and Fast's
   pictures are Exact's. On the Nova in Fast with the drawing and sound on threads, five sets timed:
   1.01-1.40x real time on its three A510s and 4.0-5.5x on three middle cores. Unlike the SHARC, the
   MB86235 halts while it waits on its FIFO, so its interpreter costs little.

## Model 3 (62 sets, 23 parents; MAME marks all of them not working)

- **Main processor:** PowerPC 603e at 66 MHz (Step 1.0) or 100 MHz (Step 1.5), and a 603e-class chip
  at 166 MHz (Steps 2.0 and 2.1), with an MPC105 or MPC106 bridge and a 53C810 used for DMA.
- **Graphics:** the Real3D Pro-1000 and a 2D tile generator.
- **Sound:** a 68000 at 11.3 MHz and two SCSPs; some sets add a DSB.
- **Also:** the 315-5881 on most Step 2.x sets, a JTAG check on the Real3D, a link board.

MAME's PowerPC has no interpreter (only its recompiler), so arqMDL's is written from IBM's and
Motorola's manuals, then given a recompiler (AArch64 and x86-64). Supermodel, the fullest record of
the Real3D, is GPL-3.0-or-later: it is read for behaviour only, never copied or translated.

1. **The PowerPC 603e** (done): an interpreter written from Motorola's PEM and 603e manual
   (`src/cpu/ppc`), with the 603e's software-loaded TLBs, BATs, exceptions, time base and decrementer
   and the power-saving modes, cycles counted as MAME's front end counts them. `tools/ppcfuzz` checks
   it against qemu-ppc on random user code (100,000 programs of up to 12 instructions, no
   differences left but qemu's own, `docs/OPEN-QUESTIONS.md`); `ppctest` checks what qemu-ppc can't.
2. **The board, to the BIOS's own screens** (done): the memory map, the MPC105 or MPC106 bridge, the
   53C810's DMA, the interrupt controller, the real-time clock and EEPROM, the inputs; the tile
   generator's layers and palette. A Step 1.0 set matches MAME's frames pixel for pixel through its
   title; sets on every Step reach their own screens, apart from a Step 2.0 and a Step 2.1 set (with
   their clones) that wait on a JTAG check of the Real3D (MAME patches it out). The link sets wait for a network, as in MAME.
3. **The sound board** (done): the 68000 and two of Arqulators' SCSPs (Model 2A-CRX's board,
   `src/model2snd.c`, with its second SCSP), the MIDI link from the PowerPC, and the DSB or DSB2 on the
   sets that have one. The sets that play in their first 30 seconds follow MAME's loudness from the
   same half-second.
4. **The Real3D Pro-1000:** its display lists, matrices, textures and polygons, from MAME's driver
   and Supermodel's behaviour; drawn in software first, then on the GPU as Model 2 is. Done in
   software (`src/model3real3d.c`): MAME 0.289's renderer, matching its pictures but for MAME's
   compiler's fused rounding (`docs/OPEN-QUESTIONS.md`). Done on the GPU (`src/gpu/m3gpu.c`), as
   Model 2's: the same picture but for rounding, a level or a few on many pixels.
5. **Protection and checks:** the 315-5881 (`src/crypt5881.c`), the Real3D's JTAG check.
6. **The PowerPC recompiler** (`src/cpu/ppc/jit.h`, `docs/PPC-RECOMPILER-PLAN.md`), laid out as
   arqGBA's, x86-64 and AArch64: every set's runs, pictures, sound and end states are the
   interpreter's, so it runs in every mode. With arqGBA's idle loops it runs Model 3 1.2-8.5x as
   fast as the interpreter.

## Namco System 21, 22 and 23 (85 sets in MAME 0.289)

After the Sega boards: System 21, then System 22 and Super System 22, then System 22.5, 23 and Super
System 23, each played and checked before the next. Accuracy first, with no hacks by game. Speed comes
once a board is right, and leaves the accurate mode's results as they are. MAME's hardware model is
adapted where it is known to be right, in our own code and credited. Models 1, 2 and 3 keep their
pictures, sound, speed and save states.

### System 21, the later board (7 sets)

Two 68000s at 12.288 MHz, a 6809 with a YM2151 and a C140, a C68 for the controls, two C148 interrupt
controllers, a C139 link, C355 sprites, and a board of five C67s (TMS320C25s with a program inside) that
works out the 3D: one master and four slaves. The polygons are flat quads with a depth per quad. The
picture is 496x480, interlaced.

- **There already:** the 68000, the 6809 and the YM2151, in Arqulators.
- **In arqCADE, to share through Arqulators with its agreement:** the C140 and the C355.
- **New:** the TMS320C25, the C68's processor (a 6502 relative with multiply and bit instructions), the
  C148, the C139, and the 3D board.

Steps:

1. The TMS320C25, with a test of its own for every instruction, flag and addressing mode, from TI's
   manual. Done (`src/cpu/tms320c25`).
2. The two 68000s, the C148s and the memory: the program boots as far as its checks of the other parts.
   Done (`src/namco21.c`, `src/c148.c`), with the signal processors' board as far as the slaves' input.
3. The C68 and the controls, then the sound.
4. The 3D board and its quads, then the sprites and how the two mix.
5. Save states, the seven sets in play, and the pictures beside MAME's and the real machine's.

MAME takes shortcuts here that the board doesn't, and each needs its own answer:

- one slave runs at four times the speed in place of four sharing the work;
- the protection's answers are given by game and program address;
- where the sprites meet the polygons in depth is a guess, and it shows as faults in MAME.

### System 21, the first board (3 sets), and the three-screen one (1 set)

The same 68000s and sound with one TMS320C25, a 68000 of its own for a bitmap layer, and a C65 in the
C68's place. MAME has the three-screen set as not working.

### After System 21

- **System 22 and Super System 22 (42 sets):** a 68020, TMS320C25s again (C71s), an M37702, a C352, and
  textured polygons with fog and gamma.
- **System 22.5, 23 and Super System 23 (31 sets):** a MIPS processor, an H8, a C352, and a new 3D
  board. The plan for each comes when it starts.
- **A six-player relative of System 21 (1 set):** only if it can be made playable.

## On ARM handhelds

Estimates from the clock rates, not measured yet:

- Model 1 (measured, step 8): interpreters run it at full speed on an RK3566 handheld's A55 cores,
  using two of them; no recompiler is needed.
- Model 2's original board and 2A (measured, step 5): full speed on the Nova's A510s in Fast with the
  GPU renderer, and about full speed on the RK3566. 2C (measured): full speed on the Nova's A510s
  with its interpreter. 2B: 0.27-0.41x there, so it needs the SHARC's idle loop skipped or a
  recompiler.
- Model 3 (measured, with the PowerPC recompiler and the CPU renderer): faster than full speed on
  one of the RP5's A77 cores in seven of eight sets tried, Step 1.0 to 2.1; the eighth runs at
  0.8x, its floating-point arithmetic going through the interpreter.

## Shared with the other Arqulation emulators

- **68000:** Arqulators' `cpu/m68k`, for every board's sound processor.
- **SCSP:** arqSAT's, moved into Arqulators as a chip with its bus as macros so that Model 3 can have
  two (arqSAT keeps its own until the shared one is at least as fast there). Its MIDI input, how the
  Model 2 and 3 boards talk to their sound board, needs work.
- **YM3438 and Z80:** arqGEN's, in Arqulators (`snd/opn`, `cpu/z80`); the OPN takes the YM3438's
  differences as a macro.
- **The 315-5881 and MAME-style set loading:** arqDC needs both too; one copy in Arqulators, agreed
  with it.
