/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// Sega's Model 1 board: the V60 and what it sees (memory map, interrupts, the coprocessor's FIFOs and
// RAM, the serial link to the sound board, the I/O board's shared RAM). The memory map, interrupts and
// the coprocessor interface follow MAME 0.289's model1.cpp and model1_m.cpp (BSD-3-Clause, Olivier
// Galibert); see LICENSES/BSD-3-Clause-MAME.txt.

#ifndef ARQ_MDL_MODEL1_H
#define ARQ_MDL_MODEL1_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

// The board's timing: the V60 at 16 MHz, and a 656x424 field at a 16 MHz pixel clock, so one line is
// 656 of the V60's clock ticks.
enum {
	M1_V60_CLOCK = 16000000,
	M1_LINE_TICKS = 656,
	M1_LINES = 424,
	M1_VBLANK_LINE = 384,
};

// Powers the board on with the set in mdlGame.
void model1Power(void);

// Runs one field (424 lines).
void model1RunFrame(void);

// For the I/O board: runs the board's slices until the V60 has run past ticks (the I/O board's Z80's
// clock, in the V60's ticks), before the Z80 makes an access the V60 can see at that time.
void model1SyncTo(uint64_t ticks);

// A trace of the V60, one line per instruction in the format tools/mametrace.lua writes from MAME, to
// compare the two; NULL for none.
void model1Trace(FILE* file);

// Where MAME 0.285 (the MAME installed here for traces) does other than the board does (where 0.289,
// which the board follows, changed it, or where the board follows the hardware's documents over MAME),
// does what 0.285 does, so that traces can be compared: only for that.
extern bool model1Mame285;

// What the board has done that it doesn't emulate yet, for the runner to report.
struct Model1Counts {
	uint64_t instructions;
	uint32_t pc;              // the V60's at the end of the last field
	uint64_t fifoEmptyReads;  // the V60 read the coprocessor's empty output FIFO
	uint64_t fifoFullWrites;  // the V60 wrote its full input FIFO
	uint64_t soundBytes;      // bytes sent to the sound board
	uint64_t fatal;           // stops at an instruction the V60 doesn't have
	char fatalText[160];
};
extern struct Model1Counts model1Counts;

#endif
