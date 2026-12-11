/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
// Model 2A-CRX's and Model 3's sound: a 68000 at 45.1584 MHz / 4 running its own program, an SCSP at 45.1584 MHz / 2
// sharing its 512 KB of RAM, and the SCSP's MIDI port as its end of the serial link to the main board.
// Model 3's adds a second SCSP with its own 512 KB (at 0x200000 and 0x300000), mixed with the first. It
// follows MAME 0.289's model2.cpp and model3.cpp (BSD-3-Clause; see LICENSES/BSD-3-Clause-MAME.txt) for the
// maps and the banks. The 68000 is Arqulators' and the SCSP Arqulators' (Mednafen's, by way of arqSAT).
#ifndef ARQ_MDL_MODEL2SND_H
#define ARQ_MDL_MODEL2SND_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
// Powers the board on and resets it, with the set's sound ROMs in mdlGame. False if the set has no
// program for it, and the board then does nothing.
bool model2sndPower(void);
// Whether the 68000 runs, its clock in the main board's 80 MHz units since power-on, and one instruction
// of it (or an interrupt taken). Before each instruction on Model 2 it has the main board catch up
// (model1SyncEvents): the link's clock and the main board's end of it are the main board's. Model 3's
// board runs it up to each edge of the link instead.
bool model2sndRunning(void);
uint64_t model2sndTime(void);
void model2sndStep(void);
// The serial link at 31.25 kHz: an edge of the main board's 500 kHz clock (16 cycles a bit), on which the
// SCSP's MIDI port takes and sends its bits, and the main board's TxD, its MIDI in.
void model2sndEdge(int level);
void model2sndRxd(int state);
// The samples made since the last call, resampled to rate, into out (stereo pairs, at most max): how many.
unsigned model2sndAudio(int16_t* out, unsigned max, unsigned rate);
// The board's state, for save states: its size and a copy in or out.
size_t model2sndStateSize(void);
void model2sndStateSave(void* data);
void model2sndStateLoad(const void* data);
// A trace of the 68000 as model1snd.h's, NULL for none.
void model2sndTrace(FILE* file);
extern uint64_t model2sndInstructions;
#endif
