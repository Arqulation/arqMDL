/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// Sega's Model 1 board: the V60 and what it sees (memory map, interrupts, its end of the serial link to
// the sound board, the I/O board's shared RAM), and the coprocessor, the TGP (an MB86233), with its FIFOs, its RAM
// and its tables. The memory map, interrupts and the coprocessor's glue follow MAME 0.289's model1.cpp
// and model1_m.cpp (BSD-3-Clause, Olivier Galibert); see LICENSES/BSD-3-Clause-MAME.txt.

#ifndef ARQ_MDL_MODEL1_H
#define ARQ_MDL_MODEL1_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

// The board's timing: the V60 at 16 MHz, the TGP at 40 MHz (a cycle every three clocks), and a 656x424
// field at a 16 MHz pixel clock, so one line is 656 of the V60's clock ticks. The board keeps time in
// units of 80 MHz: a V60 tick is 5, (on the I/O board) a Z80 clock 20. A TGP cycle would be 6, but
// MAME's scheduler rounds the TGP's 13.33 MHz up to 13,333,334 cycles a second, and its cycle down to a
// whole number of attoseconds, 74,999,996,250 (75 ns less 3.75 fs): 5.9999997 units,
// M1_TGP_FINE / M1_FINE_PER_UNIT, which the board keeps, so its cycle count gains on 6 units a cycle
// as MAME's does (5 cycles in 10^8: about six by the 490th field).
enum {
	M1_V60_CLOCK = 16000000,
	M1_UNIT_HZ = 80000000,
	M1_V60_UNITS = 5,
	M1_FINE_PER_UNIT = 10000000,  // 1.25 fs
	M1_TGP_FINE = 59999997,
	M1_EDGE_UNITS = 80,  // the serial link's 500 kHz clock changes every 80
	M1_LINE_TICKS = 656,
	M1_LINE_UNITS = M1_LINE_TICKS * M1_V60_UNITS,
	M1_LINES = 424,
	M1_VBLANK_LINE = 384,
};

// Powers the board on with the set in mdlGame.
void model1Power(void);

// Runs one field (424 lines).
void model1RunFrame(void);

// How frames end and where the field is drawn: a frame ends `lines` lines after its field is drawn (0, the
// default: as it is drawn), and with `thread` the drawing is done on a thread of its own (where the
// machine has a second core) while the board runs those lines, and is waited for at the frame's end. The
// pictures and the sound are the same either way: where the frame ends moves only where the frontend's
// input comes in (and where the last frame's sound stops). Set between frames.
void model1SetDrawing(int lines, bool thread);
// The lines past the draw for a drawing thread: half a field, time enough for the drawing, and well before
// the next vertical blank (M1_VBLANK_LINE).
enum { M1_DRAW_LINES = 212 };

// Whether the board has stopped for good (the V60 met an instruction it doesn't have): frames then run
// nothing.
bool model1Stopped(void);

// For the I/O board: runs the board's slices until the V60 has run the one that holds time (in 80 MHz
// units), before the Z80 makes an access the V60 can see at that time.
void model1SyncTo(uint64_t time);

// For the sound board: does the board's events up to time (and none after), before the 68000's
// instruction or access at that time. The serial link's clock and the main board's end of the link are
// the board's.
void model1SyncEvents(uint64_t time);

// The sound board's TxD, the main board's RxD.
void model1Rxd(int state);

// What the boards keep with their power off, for the frontend to save between sessions: the main
// board's battery-backed RAM (64 KB, as the V60 sees it) then the I/O board's EEPROM
// (model1ioEepromSave), out and in.
enum { M1_NVRAM_BYTES = 0x10000 + 128 };
void model1NvramSave(uint8_t* data);
void model1NvramLoad(const uint8_t* data);

// Save states, between frames: the board's whole state (its processors, RAM and time, and the video's,
// the I/O board's and the sound board's), as copies of their structures with the size of each first.
// A state from a build whose structures differ in size is refused (false), and one whose structures
// differ otherwise isn't caught: mdl.c's header carries a version for that.
size_t model1StateSize(void);
void model1StateSave(void* data);
bool model1StateLoad(const void* data, size_t size);

// A trace of the V60, or of the TGP, one line per instruction in the format tools/mametrace.lua writes
// from MAME, to compare the two; NULL for none.
void model1Trace(FILE* file);
void model1TraceTgp(FILE* file);

// Where MAME 0.285 (the MAME installed here for traces) does other than the board does (where 0.289,
// which the board follows, changed it, or where the board follows the hardware's documents over MAME),
// does what 0.285 does, so that traces can be compared: only for that.
extern bool model1Mame285;

// The headset's look, for the one set with a tracker board (MDL_TRACKER): its yaw and its pitch, 0x00 to
// 0xff, 0x80 looking ahead. The tracker isn't run: at the start of each field the look goes into the RAM
// the main board shares with the I/O board, where the tracker's pose would be, as MAME's pull request
// 17027 has it (not with -mame285).
extern uint8_t model1Headset[2];

// What the board has done that it doesn't emulate yet, for the runner to report.
struct Model1Counts {
	uint64_t instructions;
	uint32_t pc;              // the V60's at the end of the last field
	uint64_t fifoEmptyReads;  // the V60 read the coprocessor's empty output FIFO
	uint64_t fifoFullWrites;  // the V60 wrote its full input FIFO
	uint64_t tgpCycles;       // the TGP's cycles run
	uint64_t tgpHalted;       // and let pass while it was halted (waiting on a FIFO)
	uint64_t v60Halted;       // the V60's ticks let pass while it was halted
	uint64_t soundBytes;      // bytes the V60 wrote to the link
	uint64_t fatal;           // stops at an instruction the V60 doesn't have
	char fatalText[160];
};
extern struct Model1Counts model1Counts;

#endif
