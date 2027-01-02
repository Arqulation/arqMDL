/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * The memory map follows MAME 0.289's namcos21_c67.cpp (BSD-3-Clause, copyright Phil Stroffolino); see
 * LICENSES/BSD-3-Clause-MAME.txt. */

// Namco's System 21, the later board: two 68000s at 12.288 MHz that share memory, each with a C148, and a
// board of five TMS320C25s (namco21dsp.h) for the 3D. Of the rest, the sound's 6809, the C68 that reads the
// controls, the sprites and the picture are still to come (docs/ROADMAP.md).

#ifndef ARQ_MDL_NAMCO21_H
#define ARQ_MDL_NAMCO21_H

#include "namco21cpu.h"
#include "namco21dsp.h"

#include <stddef.h>

enum { N21_CPU_HZ = 12288000, N21_LINES = 525, N21_PICTURE_LINES = 480, N21_NVRAM_BYTES = 0x2000 };

// The board's state: no pointers, so that a save state is a copy of it. The 68000s' memory is kept in their
// byte order.
struct Namco21 {
	struct Namco21Cpu cpu[2];  // the master, the slave
	struct Namco21Dsp dsp;
	int64_t frameStart;        // the master's clock as the frame began, and what is left over of a clock
	uint32_t frameRest;
	uint64_t frames;
	uint8_t ram[2][0x40000];   // each 68000's own (the master has 64 KB)
	uint8_t shared[0x10000];
	uint8_t sprites[0x20000], spritePlace[8];
	uint8_t palette[0x20000];  // 0x8000 words, then 0x8000 more for the third color
	uint8_t link[0x4000];      // the C139's
	uint8_t linkRegs[16];
	uint8_t dpram[0x800];      // shared with the 6809 and the C68
	uint8_t nvram[N21_NVRAM_BYTES];
	uint16_t videoEnable;
	bool soundReset, othersReset;
};
extern struct Namco21 n21;

void namco21Power(void);     // from mdlGame's regions
void namco21RunFrame(void);  // up to the next vertical blank's end

// A saved copy of n21 put back; false, with nothing changed, for one this board can't have saved.
bool namco21StateLoad(const void* data);

uint16_t namco21Read(bool sub, uint32_t address, uint16_t mask);  // the 68000s' bus
void namco21Write(bool sub, uint32_t address, uint16_t data, uint16_t mask);

// For tests: called for an access nothing on the board answers, or NULL.
extern void (*namco21Unknown)(bool sub, bool write, uint32_t address, uint16_t data);

#endif
