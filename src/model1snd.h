/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// Model 1's sound board: a 68000 at 10 MHz running its own program, two MultiPCMs, a YM3438
// and its end of the serial link to the main board, a T82C51. It follows MAME 0.289's segam1audio.cpp
// (BSD-3-Clause, R. Belmont); see LICENSES/BSD-3-Clause-MAME.txt. The 68000 is Arqulators' and the
// YM3438 Arqulators' OPN.

#ifndef ARQ_MDL_MODEL1SND_H
#define ARQ_MDL_MODEL1SND_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

// The 68000 runs at 20 MHz / 2: a clock is 8 of the main board's 80 MHz units.
enum { M1SND_UNITS_PER_CLOCK = 8 };

// Powers the board on and resets it, with the set's sound ROMs in mdlGame. False if the set has no
// program for it, and the board then does nothing.
bool model1sndPower(void);

// Whether the 68000 runs, its clock in the main board's units since power-on, and one instruction of it
// (or an interrupt taken). Before each instruction and each access to its serial chip, it has the main
// board catch up (model1SyncEvents): the link's clock and the main board's end of it are the main board's.
bool model1sndRunning(void);
uint64_t model1sndTime(void);
void model1sndStep(void);

// The serial link: an edge of the board's 500 kHz clock (its TxC and RxC, which the main board's events
// keep), and the main board's TxD, which is its RxD.
void model1sndEdge(int level);
void model1sndRxd(int state);

// The samples made since the last call, mixed as MAME mixes them and resampled to rate, into out (stereo
// pairs, at most max of them): how many.
unsigned model1sndAudio(int16_t* out, unsigned max, unsigned rate);

// Makes the sound chips' samples on a thread of their own, where the machine has a second core (the same
// samples); off until asked for.
void model1sndThread(bool on);

// The board's state, for save states: its size and a copy in or out.
size_t model1sndStateSize(void);
void model1sndStateSave(void* data);
void model1sndStateLoad(const void* data);

// A trace of the 68000, one line per instruction ("S", then PC, SR, D0 to D7, A0 to A7 and its clocks
// since power-on), as tools/mametrace.lua has MAME write them; NULL for none.
void model1sndTrace(FILE* file);

extern uint64_t model1sndInstructions;

#endif
