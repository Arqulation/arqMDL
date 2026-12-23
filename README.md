# arqMDL

An emulator for Sega's Model 1, Model 2 and Model 3 arcade boards, for ARM and x86 handhelds and
desktops. It runs all three: every set MAME 0.289 lists for them loads, and 151 of the 162 reach
their attract modes and play (below). `docs/ROADMAP.md` has what each board needed and what is left.

## What runs

Checked on 1.0 by running every set in MAME 0.289's split sets for 4500 frames (75 seconds) and
looking at its pictures, and by timing one or two sets of each board on a handheld's four Cortex-A55
cores (an RK3566's), in Fast mode with the software renderer and the threads the core uses.

| Board | Sets | Reach their attract mode | Sets timed | Speed on four A55 cores |
|---|---|---|---|---|
| Model 1 | 10 | all 10 | 2 | 1.5-1.7x full speed |
| Model 2, original board | 90 across the four boards | 81 | 2 | 1.1-1.5x |
| Model 2A-CRX | | | 2 | 1.2-2.0x |
| Model 2B-CRX | | | 1 | 1.6x |
| Model 2C-CRX | | | 2 | 1.2x |
| Model 3, Steps 1.0 to 2.1 | 62 | 60 | 6 | 0.3-1.0x |

On the GPU renderer (Vulkan or OpenGL) a Model 2 or Model 3 board leaves the drawing to the GPU,
which on most sets is the larger part of the work; it can't be timed fairly without a screen, and
these numbers leave it out. On an x86 laptop's four cores, the four
slowest Model 3 sets ran at 1.1-2.4x full speed with the software renderer.

Model 1's and Model 2's pictures are drawn as MAME 0.289 draws them (the Status table below has how
closely they were compared). Model 3's 3D is MAME's renderer with Supermodel's reading of the Real3D where
MAME's falls short: fog measured in true distance and its fog layer, lighting and spotlights, levels
of detail, a texture's mipmap levels, and translucency by a polygon's mode bits and transparency.
The racers built for linked cabinets start set to a single cabinet, and the cabinets' drive,
force-feedback and ski boards answer as the games expect.

Known not to work:

- **Model 2, waiting on a cabinet's hardware:** three sets of a sled racer, waiting as the slave
  machine of a link; a set built only to relay linked cabinets' races; a network game waiting for its
  network board (pressing Shot 1 skips the wait); and two motorbike sets checking a motion seat.
- **Model 2, not looked into yet:** a racing clone that leaves the factory set as a linked master and
  stops on its settings screen (Model 3's linked racers start set to a single cabinet; this one doesn't
  yet), and a deluxe set whose drive board doesn't answer.
- **Model 3:** two prototypes of the second rally game, which stop at boot (out of memory, or a black
  screen) as they do in MAME.
- **Picture:** the fog Supermodel draws over Model 3's 2D layers isn't drawn yet, and one fighter's
  later edition draws striped bars at the sides of some of its scenes.

## Status

| Part | State |
|---|---|
| Set loading | Every Model 1, 2 and 3 set, as MAME 0.289 names and lays them out: the set's zip, a clone's parent zip beside it, and Model 1's and the original Model 2's I/O board BIOS from its own zip beside them (`model1io.zip` or `model1io2.zip`), searched by CRC first and by file name after. All 162 load from a full split set. A clone without its cabinet's drive or force-feedback board program takes its parent's. |
| NEC V60 (Model 1's main processor) | Ported from MAME 0.289's to C (`src/cpu/v60`). `v60test` runs hand-assembled programs written from NEC's manual: the flags of arithmetic, logic and shifts, every branch condition, the addressing modes, calls and returns, I/O and interrupts. Where the manual and MAME differ, the port follows the manual (`docs/OPEN-QUESTIONS.md`). `tools/v60fuzz` runs random code on it and on MAME's V60 in lockstep, comparing every register after every instruction. Every instruction takes MAME's 8 clocks. |
| Fujitsu MB86233 (the TGP, Model 1's geometry processor) | Ported from MAME 0.289's to C (`src/cpu/mb86233`). `mb86233test` runs hand-assembled programs: the floating-point and integer operations, the flags and branches, counted loops, repeats, the addressing modes and a stall on an empty FIFO, with their cycle counts. Floating point only and no interrupts, as in MAME. |
| Intel 80960KB (Model 2's main processor) | Ported from MAME 0.289's to C (`src/cpu/i960`), on the original and 2A-CRX boards. `i960test` runs hand-assembled programs written from Intel's manual: arithmetic, logic, shifts, carries, compares and every kind of branch, the addressing modes, loads and stores, calls six deep through the on-chip register sets and flushreg, calls through the system procedure table, interrupts pending and nested, stalls part way through loads and stores at a FIFO, floating point by every rounding mode, and cycle counts. Where the manual and MAME differ, the port follows the manual (`docs/OPEN-QUESTIONS.md`). `tools/i960fuzz` runs random code on it and on MAME's i960 in lockstep, on an original Model 2 board. |
| Model 1 board | The V60's memory map, interrupts, timers, the TGP with its FIFOs, RAM and table lookups, the serial link to the sound board (both ends MAME's i8251, bit by bit) and the RAM shared with the I/O board, scheduled as MAME schedules them, with the field timed as MAME's screen times it. Traced against MAME 0.285 (`-mame285`), the V60, the I/O board's Z80 and the sound board's 68000 agree instruction for instruction, registers and clocks, for the first 10 fields of a set's start-up, and the V60 again for fields 262 to 271 of one set and, in a second-board set, from power-on to field 490 wherever traced (fields 256 to 261, 440 to 442 and 466 to 489, where MAME's scheduler first parts from the board's; `docs/OPEN-QUESTIONS.md`), and in a third set to field 209 wherever traced (eleven places from power-on, the last fields 206 and 208), where it parts the same way. The TGP does the same work as MAME's, register for register, for all 5.7 million instructions of the first 600 fields compared (`tracecmp.py -l`). |
| Model 1 video | The System 24 tile layers (Sega's 315-5292: four maps with window masks, line scroll and split modes) and the flat-shaded polygons the display lists describe, as MAME 0.289 draws them (`src/model1video.c`): transformed, culled, lit through the board's shading tables, clipped, sorted and filled. Against MAME 0.285's picture of the same field, the same but for a checkerboard's phase and a few shades, where 0.289 changed them. |
| Model 1 sound board | Its 68000 (Arqulators' `cpu/m68k`, a port of ares's), two MultiPCMs (Sega's 315-5560, ported from MAME 0.289's), the YM3438 (Arqulators' `snd/opn`, arqGEN's YM2612) and its end of the serial link, as MAME 0.289's board has them, mixed as MAME mixes them and resampled to the frontend's rate. Against MAME 0.285's recording of the same seconds, the loudness of each second agrees (`-mame285`): to within 1% over one set's first 20 seconds, and over another's first 41 to within 5% from the second after its music begins (MAME's resampler differs, so the samples themselves can't be compared). |
| Model 1 digital sound board | The DSB one set adds: its Z80 (Arqulators' `cpu/z80`) listening in on the sound board's serial line through its own i8251, and MPEG audio layer II out of its ROMs, decoded as MAME 0.289's decoder does (`src/mpeg.c`, ported: the same samples, bit for bit, over all of the set's data). Against MAME 0.285 over a minute of a game coined up and started (`-mame285`), the Z80 writes the same to the stream's ports, to within 45 microseconds, and the music's loudness agrees to within 4% each half second, its waveform correlating at 0.99 (`docs/OPEN-QUESTIONS.md`). |
| Model 1 I/O board | Both kinds, with the cabinet's controls. The first (837-8950): its Z80 (Arqulators' `cpu/z80`, a port of ares's), the 315-5338A I/O controller, the MSM6253 for analog controls and the 93C46 EEPROM. The second (837-10859, or 837-11659 for one set; five sets), as MAME 0.289's: a TMPZ84C015 (the same Z80 at 9.8304 MHz, with its CTC's timers and interrupts and its SIO's transmitters), the same I/O controller, ADC and EEPROM, a DIP switch bank and the light-gun FPGA as MAME has it. Traced against MAME 0.285, its Z80 and the V60 agree instruction for instruction for two sets' first 10 fields. |
| Controls | Each set's, as MAME 0.289's input ports have them (`tools/mksets.py`), on the RetroPad or a light gun (below), through Model 1's I/O boards or 2A-CRX's 315-5649. Checked by coining up and starting three sets, on both kinds of I/O board, two of them on into play with a stick, a wheel, pedals and buttons, and two 2A-CRX sets coined up and started as in MAME 0.285, pixel for pixel. |
| Save states | The whole of every board, so rewind and run-ahead work too. A state loads only into the set and the build that saved it, in any Mode. `mdlrun -statetest` checks that a set runs on from a loaded state exactly as it ran on from where it was saved: it does for every Model 1 and Model 3 set and the Model 2 sets checked. |
| Model 2 board | Every board: the original, 2A-CRX, 2B-CRX and 2C-CRX (`src/model2.c`): the i960's memory map, interrupts and timers, the TGP (an MB86234) with its FIFOs, the link board as MAME runs it with no other cabinet, and save states. The original board carries Model 1's I/O and sound boards; 2A-CRX has its 315-5649 I/O chip with a 93C46 and the cabinet's controls, its own sound board (`src/model2snd.c`: Arqulators' 68000 and SCSP; one set has Model 1's beside it, as in MAME) and, on some sets, the 315-5881 (`src/crypt5881.c`) or the 315-5838 as far as MAME has it. Traced against MAME 0.285 (`docs/OPEN-QUESTIONS.md`). The drive board (`src/driveboard.c`: its Z80 runs its program, and its wheel motor is the pad's rumble). In Balanced and Fast the i960 runs on a recompiler (x86-64 and AArch64). 2B-CRX's SHARC is MAME's interpreter in C (`src/cpu/sharc`), checked against MAME's own in lockstep (`tools/sharcfuzz.cpp`); 2C-CRX's MB86235 likewise (`src/cpu/mb86235`, `tools/mb86235fuzz.cpp`), with the digital sound boards its sets add (`src/dsb.c`, `src/dsb2.c`). 2C-CRX's packed object command (0x11), which MAME reads as the unpacked one, is read packed. |
| Model 2 video | MAME 0.289's geometrizer, z-sort, clipping and textured rasterizer between the tile layers (`src/model2video.c`). With `mdlrun -mame285` it draws as MAME 0.285 did, and then the frames compared match MAME 0.285's pixel for pixel. The polygons can be drawn on the GPU instead (`src/gpu`, Arqulators' gfx: Vulkan or GL/GLES 3.0, at 1x to 8x the boards' resolution; the core's Video: Renderer and Resolution options), the same picture but for rounding: a few levels of a channel on some pixels, and polygons' edges a fraction apart. Its GL path is checked headless (`mdlrun -gpu gl`, lrshot); its Vulkan path not yet. |
| PowerPC 603e (Model 3's main processor) | Written from Motorola's manuals (`src/cpu/ppc`; MAME has only a recompiler for it): every instruction the 603e has, its BATs and software-loaded TLBs, its exceptions, the time base and decrementer, and the doze, nap and sleep modes, with MAME's cycle counts. `tools/ppcfuzz` writes random programs as Linux programs for qemu-ppc, runs them on both and compares the registers, the FPSCR and memory: over 100,000 programs, no differences but where qemu itself parts from Motorola's manual (`docs/OPEN-QUESTIONS.md`). `ppctest` checks what qemu-ppc can't: exceptions and their registers, BATs, page tables walked by TLB-miss handlers like the 603e manual's, the decrementer, the input lines, tracing and doze. A recompiler laid out as arqGBA's (`src/cpu/ppc/jit.h`, x86-64 and AArch64) runs it in every mode: every set's pictures, sound and end states are the interpreter's, with waiting loops skipped. In Balanced and Fast its floating-point arithmetic is the host's, the last bit of a result at times different (`tests/ppcfptest`); in Exact it is Motorola's to the bit. |
| Model 3 board | Every Step, 1.0 to 2.1 (`src/model3.c`): the PowerPC's memory map, the MPC105 and MPC106 bridges, the 53C810's DMA to the Real3D, the interrupts and scan-line ticks, the Real3D's JTAG chain as Supermodel reads it, the 315-5649 I/O with the cabinets' controls, the EEPROM, the RTC-72421, the 315-5881, the comm board with its 68000 and nothing linked, the drive and force-feedback boards' Z80 and the ski board, and the save states, from MAME 0.289's driver and Supermodel's behaviour. The tile generator's four layers and palette are drawn (`src/model3video.c`), and the Real3D's 3D in software (`src/model3real3d.c`), MAME 0.289's renderer with Supermodel's reading of fog, the fog layer, lighting, spotlights, levels of detail, mipmaps and translucency, between the layers; or on the GPU as Model 2's polygons are (`src/gpu/m3gpu.c`, the same options): the same picture but for rounding, a level or a few of a channel on many pixels and polygons' edges a fraction apart. Its GL path is checked headless (`mdlrun -gpu gl`, lrshot), and its Vulkan path on an Adreno 740 (Turnip), where it draws the same pictures as GL. The sound board is Model 2A-CRX's with its second SCSP (whose DSP runs on Arqulators' recompiler), on the serial link with the digital sound boards (the Z80 one and the 68000 one) of the sets that have them. 60 of the 62 sets reach their attract modes; the linked racers start from EEPROMs set to a single cabinet. |

## Sets

arqMDL knows the sets by their MAME 0.289 names, one zip per set. A clone needs its parent's zip in
the same folder. A file found by its name but not its CRC is used, and the core says how many there
were; the files MAME marks as bad dumps are counted the same way.

## The libretro core

`build/arq_mdl_libretro.so`, with `libretro/arq_mdl_libretro.info` beside it in the frontend's info
folder. The content is the set's zip as it is: the core reads the zip itself (and its parent's), so
the frontend must not unpack it. Save states work, and the frontend keeps what the boards keep with
their power off (the battery-backed RAM and the I/O board's EEPROM) as the core's save RAM. Its options:

- **System: Mode.** Exact runs the boards clock for clock. Balanced and Fast (the default) run Model
  2's i960 on its recompiler and its link to the sound board in batches, and Model 3's floating point
  on the host's own arithmetic: no difference that shows, and Model 1 runs the same in every mode.
- **Video: Renderer.** Auto (the default) draws Model 2's and Model 3's polygons on the GPU with
  whatever the frontend draws with, Vulkan or OpenGL, else on the CPU; Software, Vulkan and OpenGL pick
  one. Model 1 is drawn on the CPU.
- **Video: Resolution.** 1x to 8x the boards' 496x384, for the GPU renderer.
- **Input: Wheel Rumble.** What a drive board's steering wheel motor does to the first player's pad:
  Jolts (the default) shakes it as the motor's force changes, Torque as hard as the motor pushes, or Off.

Where the machine has a second core, the core draws each field on a thread of its own while the boards
run on, Model 3's with a second drawing thread and the waiting board sharing its rows. On Model 1 and
2 a frame ends half a field after its field is drawn rather than as it is drawn: the pictures and the
sound are the same, and the frontend's input comes in half a field before the next vertical blank
rather than a whole field before it. No frame is added to the lag. The sound board's chips make their
samples on another thread, from a log of what its 68000 writes to them and when: the same samples, no
later. Threaded or not, every board gives the same pictures, sound and save states.

Each player's pad has the coin on Select and the start on Start, the set's buttons on B, A, Y, X, L,
R, L2 and R2 in MAME's order (leaving out a trigger that has a pedal), a joystick on the d-pad, and an
analog stick or a wheel on the left stick (or the d-pad, pushed all the way). A pedal is on a trigger,
the accelerator or throttle on R2 and a brake on L2, analog where the pad's triggers are; a third (one
set's hand brake) is on the next button left, pushed all the way while it is held. A gearbox has Gear
Down on L and Gear Up on R, a gear at a press from neutral to fourth (MAME has a button for each gear).
A light gun is on the left stick, its range the screen's, and its trigger on B; each port can be a
libretro light gun instead, whose reload (or a shot off the screen) reloads. The first pad has the
test switch on R3 and the service coin on L3. The frontend shows each set's names for its buttons
(MAME's). The one set with a headset has its look on the first pad's right stick. With two pads, the
one set for four players has players 3 and 4 at rest.

## Running without a frontend

`build/mdlrun [-f frames] set.zip` says which board the set is for, lists each memory region with
its size and CRC-32, then runs the frames and prints the picture's and the sound's hashes and what
the board did that isn't emulated yet. `-shot file.png` saves the last frame's picture.

`-wav file` saves the sound. `-t file`, `-tio file`, `-ttgp file` and `-tsnd file` write a trace of the
V60, the I/O board's Z80, the TGP or the sound board's 68000, one line per instruction (`-ts frame`
starts them at a frame), and `tools/mametrace.sh` has MAME write the same from its debugger;
`tools/tracecmp.py` shows where two traces first part (with `-l`, comparing the work without the
timing, `-a` lining up traces started at a frame, and `-o` leaving out the V60's OV flag, which
MAME's MUL sets as the manual doesn't). `-mame285` has the board do what the MAME 0.285 used for traces does where it
differs (`docs/OPEN-QUESTIONS.md`), for comparing with it only.

`-input file` plays the pads from a file, a line for each change: the frame, the pad (0 or 1), its
buttons in hex as libretro numbers them (bit 0 B, 2 Select, 3 Start, 4 to 7 the d-pad, 8 A ...), then
optionally the left stick's x and y, the triggers' L2 and R2 and the right stick's x and y, each held from
that frame on.

`-mode exact|balanced|fast` picks the core's Mode (Exact by default). `-gpu gl` or `-gpu vulkan`
draws Model 2's and Model 3's polygons on the GPU, at `-scale n` times the boards' resolution. `-q`
leaves out the list of regions. `-picturelog file` writes each frame's picture
hash to a file.

`-state file` saves a state once the frames are run, and `-from file` loads one before the first
frame, so a long run can be taken in pieces.

`-save file` keeps the battery-backed RAM and the EEPROM in a file: read before the first frame if it
is there, written once the frames are run.

`-drawthread` draws each field on a thread of its own, as the core does, and with it a frame ends half
a field after its field is drawn; `-frameline lines` sets where a frame ends (lines after the draw, 0
by default) with or without it, so that `-frameline 212` without the thread must give what
`-drawthread` gives. `-soundthread` makes the sound chips' samples on a thread of their own, as the
core does, with the same sound. `-pictures` also prints a hash of every frame's picture, one after another.

`-statetest frame` saves a state before that frame, and once the frames are run powers the board on
again, runs a few frames, loads the state and runs the same frames from it: it says whether the
state saved again straight after the load is the same bytes, whether the picture and the sound came
out the same, and how many bytes of the whole state differ at the end, and exits with 1 if anything
does.

## Building

```sh
git submodule update --init
cmake -S . -B build
cmake --build build
ctest --test-dir build
```

`-DARQ_MDL_APP=ON` adds the standalone app (it needs SDL2). The `arqulators` submodule is
Arqulators, the code the Arqulation emulators share: here the I/O board's Z80, the sound board's
68000 and YM3438, the libretro core's pieces, the standalone app, `retrorun` (which runs any libretro core headless) and miniz, which reads
the zips.

`src/sets.inc`, the table of sets, is made from MAME's source by `tools/mksets.py`:

```sh
python3 tools/mksets.py <MAME 0.289 source folder> > src/sets.inc
```

It holds no names: sets and files are known by the CRC-32 of their names.

## Licence

GPL-2.0-or-later (`LICENSE`). The V60, the i960, the MB86233, the MultiPCM, the i8251, the 93C46, the
315-5881 and the MPEG audio decoder are ported from MAME 0.289, the Model 1 and Model 2 boards, their I/O
and sound boards and Model 2's picture follow MAME 0.289's, and the table of sets is made from MAME's
drivers; the MAME files they come from are BSD-3-Clause (`LICENSES/BSD-3-Clause-MAME.txt`). The Z80, the
68000 and the YM3438 are Arqulators', ported from ares, which is ISC (Arqulators' `LICENSES/ISC-ares.txt`),
and the SCSP is Arqulators', ported from Mednafen, which is GPL-2.0-or-later. miniz, in Arqulators'
`deps/libchdr/deps/miniz-3.1.1`, is MIT. The PowerPC is written from Motorola's manuals.
