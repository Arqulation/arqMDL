# arqMDL

An emulator for Sega's Model 1, Model 2 and Model 3 arcade boards, for ARM and x86 handhelds and
desktops. It is at its start: it loads Model 1 sets and runs the boards' first processor, the NEC
V60, on its own in tests. No board runs yet (`docs/ROADMAP.md` has the order and what each board
needs).

## Status

| Part | State |
|---|---|
| Set loading | Model 1's 10 sets, as MAME 0.289 names and lays them out: the set's zip, and a clone's parent zip beside it, searched by CRC first and by file name after. All 10 load from a full split set. |
| NEC V60 (Model 1's main processor) | Ported from MAME 0.289's to C (`src/cpu/v60`). `v60test` runs hand-assembled programs written from NEC's manual: the flags of arithmetic, logic and shifts, every branch condition, the addressing modes, calls and returns, I/O and interrupts. Where the manual and MAME differ, the port follows the manual (`docs/OPEN-QUESTIONS.md`). Every instruction takes MAME's 8 clocks. |
| Model 1 board | Not started: the core shows a black screen and says the board isn't emulated yet. |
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
its size and CRC-32, then runs the frames and prints the picture's and the sound's hashes.

## Building

```sh
git submodule update --init
cmake -S . -B build
cmake --build build
ctest --test-dir build
```

`-DARQ_MDL_APP=ON` adds the standalone app (it needs SDL2). The `arqulators` submodule is
Arqulators, the code the Arqulation emulators share: here the libretro core's pieces, the
standalone app, `retrorun` (which runs any libretro core headless) and miniz, which reads the zips.

`src/sets.inc`, the table of sets, is made from MAME's source by `tools/mksets.py`:

```sh
python3 tools/mksets.py <MAME 0.289 source folder> > src/sets.inc
```

It holds no names: sets and files are known by the CRC-32 of their names.

## Licence

GPL-2.0-or-later (`LICENSE`). The V60 is ported from MAME 0.289, and the table of sets is made from
MAME's drivers; the MAME files they come from are BSD-3-Clause (`LICENSES/BSD-3-Clause-MAME.txt`).
miniz, in Arqulators' `deps/libchdr/deps/miniz-3.1.1`, is MIT.
