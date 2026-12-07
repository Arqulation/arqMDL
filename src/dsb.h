/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The digital sound board (Sega's DSB, the Z80 one), which one Model 1 set adds beside its sound board:
// a Z80 at 4 MHz that listens in on the sound board's serial line to the main board through its own
// i8251, and plays MPEG audio (layer II, 32 kHz) out of its ROMs where the Z80 says. As MAME 0.289's
// dsbz80.cpp has it (BSD-3-Clause, R. Belmont and Olivier Galibert; see LICENSES/BSD-3-Clause-MAME.txt).

#ifndef ARQ_MDL_DSB_H
#define ARQ_MDL_DSB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The board's samples, as they leave it, are its decoder's times its volume (0 to 127): this much is 1.
enum { DSB_OUT_SCALE = 128 };

// Powers the board on and resets it, with its ROMs in mdlGame. False (and the board does nothing) if the
// set has none.
bool dsbPower(void);
bool dsbPresent(void);

// The Z80, and the samples it has the board play, up to time (in the main board's units): the board's
// part of a slice, before the events at its end. The serial link's clock (an edge of the 500 kHz clock
// its i8251 shares with the link: its RxC, then its TxC), and the line it listens to (the sound board's
// TxD).
void dsbRunTo(uint64_t time);
void dsbEdge(int level);
void dsbRxd(int state);

// The samples made so far, resampled to rate (stereo pairs, not yet taken): how many, the pair i places
// on, and taking n.
unsigned dsbAudioCount(unsigned rate);
const int32_t* dsbAudioPeek(unsigned i);
void dsbAudioDrop(unsigned n);

// The board's state, for save states: its size and a copy in or out.
size_t dsbStateSize(void);
void dsbStateSave(void* data);
void dsbStateLoad(const void* data);

#endif
