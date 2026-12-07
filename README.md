# arqMDL

An emulator for Sega's Model 1, Model 2 and Model 3 arcade boards, for ARM and x86 handhelds and
desktops. It is at its start: it loads Model 1 sets and runs Model 1's main board, its geometry
processor and its I/O board, and draws its picture. Nothing is heard yet (`docs/ROADMAP.md` has the
order and what each board needs).

## Status

| Part | State |
|---|---|
| Set loading | Model 1's 10 sets, as MAME 0.289 names and lays them out: the set's zip, a clone's parent zip beside it, and the I/O board's BIOS from its own zip beside them (`model1io.zip` or `model1io2.zip`), searched by CRC first and by file name after. All 10 load from a full split set. |
| NEC V60 (Model 1's main processor) | Ported from MAME 0.289's to C (`src/cpu/v60`). `v60test` runs hand-assembled programs written from NEC's manual: the flags of arithmetic, logic and shifts, every branch condition, the addressing modes, calls and returns, I/O and interrupts. Where the manual and MAME differ, the port follows the manual (`docs/OPEN-QUESTIONS.md`). Every instruction takes MAME's 8 clocks. |
| Fujitsu MB86233 (the TGP, Model 1's geometry processor) | Ported from MAME 0.289's to C (`src/cpu/mb86233`). `mb86233test` runs hand-assembled programs: the floating-point and integer operations, the flags and branches, counted loops, repeats, the addressing modes and a stall on an empty FIFO, with their cycle counts. Floating point only and no interrupts, as in MAME. |
| Model 1 board | The V60's memory map, interrupts, timers, the TGP with its FIFOs, RAM and table lookups, the serial link to the sound board (its bytes go nowhere yet) and the RAM shared with the I/O board, scheduled as MAME schedules them. Traced against MAME 0.285, the V60, the TGP and the I/O board's Z80 agree instruction for instruction, registers and clocks, for the first 327,364 V60 instructions of a set's start-up: there MAME's sound board answers over the serial link. Past that point the TGP still does the same work as MAME's, register for register, for all 5.7 million instructions of the first 600 fields compared (`tracecmp.py -l`). |
| Model 1 video | The System 24 tile layers (Sega's 315-5292: four maps with window masks, line scroll and split modes) and the flat-shaded polygons the display lists describe, as MAME 0.289 draws them (`src/model1video.c`): transformed, culled, lit through the board's shading tables, clipped, sorted and filled. Against MAME 0.285's picture of the same field, the same but for a checkerboard's phase and a few shades, where 0.289 changed them. |
| Model 1 I/O board | The first kind (837-8950): its Z80 (Arqulators' `cpu/z80`, a port of ares's), the 315-5338A I/O controller, the MSM6253 for analog controls and the 93C46 EEPROM, with the cabinet's controls at rest. The second kind (five sets) isn't emulated yet, so those sets stop early. |
| Model 2, Model 3 | Not started. |

## Sets

arqMDL knows the sets by their MAME 0.289 names, one zip per set. A clone needs its parent's zip in
the same folder. A file found by its name but not its CRC is used, and the core says how many there
were; the files MAME marks as bad dumps are counted the same way.

## The libretro core

`build/arq_mdl_libretro.so`, with `libretro/arq_mdl_libretro.info` beside it in the frontend's info
folder. The content is the set's zip as it is: the core reads the zip itself (and its parent's), so
the frontend must not unpack it. There are no options or controls yet.

## Running without a frontend

`build/mdlrun [-f frames] set.zip` says which board the set is for, lists each memory region with
its size and CRC-32, then runs the frames and prints the picture's and the sound's hashes and what
the board did that isn't emulated yet. `-shot file.png` saves the last frame's picture.

`-t file`, `-tio file` and `-ttgp file` write a trace of the V60, the I/O board's Z80 or the TGP, one
line per instruction, and `tools/mametrace.sh` has MAME write the same from its debugger;
`tools/tracecmp.py` shows where two traces first part (with `-l`, comparing the work without the
timing). `-mame285` has the board do what the MAME 0.285 used for traces does where it
differs (`docs/OPEN-QUESTIONS.md`), for comparing with it only.

## Building

```sh
git submodule update --init
cmake -S . -B build
cmake --build build
ctest --test-dir build
```

`-DARQ_MDL_APP=ON` adds the standalone app (it needs SDL2). The `arqulators` submodule is
Arqulators, the code the Arqulation emulators share: here the I/O board's Z80, the libretro core's
pieces, the standalone app, `retrorun` (which runs any libretro core headless) and miniz, which reads
the zips.

`src/sets.inc`, the table of sets, is made from MAME's source by `tools/mksets.py`:

```sh
python3 tools/mksets.py <MAME 0.289 source folder> > src/sets.inc
```

It holds no names: sets and files are known by the CRC-32 of their names.

## Licence

GPL-2.0-or-later (`LICENSE`). The V60 is ported from MAME 0.289, the Model 1 board and I/O board
follow MAME 0.289's, and the table of sets is made from MAME's drivers; the MAME files they come from
are BSD-3-Clause (`LICENSES/BSD-3-Clause-MAME.txt`). The Z80 is Arqulators', ported from ares, which
is ISC (Arqulators' `LICENSES/ISC-ares.txt`). miniz, in Arqulators' `deps/libchdr/deps/miniz-3.1.1`,
is MIT.
