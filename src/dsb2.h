/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The second digital sound board (Sega's DSB2), which some Model 2C-CRX sets add beside their sound board: a
// 68000 that listens in on the main board's serial line to the sound board through its own i8251 (clocked
// at the same 500 kHz), and plays MPEG audio (layer II, 32 kHz) out of its ROMs where the 68000 says. As
// MAME 0.289's dsb2.cpp has it (BSD-3-Clause; see LICENSES/BSD-3-Clause-MAME.txt), whose clocks for it are
// guesses: the 68000 at 8 MHz, and an interrupt at 1 kHz.

#ifndef ARQ_MDL_DSB2_H
#define ARQ_MDL_DSB2_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Powers the board on and resets it, with its ROMs in mdlGame. False (and the board does nothing) if the
// set has none.
bool dsb2Power(void);
bool dsb2Present(void);

// The 68000, and the samples it has the board play, up to time (in the main board's units); an edge of the
// 500 kHz clock its i8251 runs on (its RxC, then its TxC); and the line it listens to.
void dsb2RunTo(uint64_t time);
void dsb2Edge(int level);
void dsb2Rxd(int state);

// The samples made so far, resampled to rate (stereo pairs, not yet taken), at DSB_OUT_SCALE (dsb.h): how
// many, the pair i places on, and taking n.
unsigned dsb2AudioCount(unsigned rate);
const int32_t* dsb2AudioPeek(unsigned i);
void dsb2AudioDrop(unsigned n);

size_t dsb2StateSize(void);
void dsb2StateSave(void* data);
void dsb2StateLoad(const void* data);

#endif
