/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The original Model 2 board: its i960, its memory map, interrupts and timers, the TGP (an MB86234) with
// its FIFOs, and Model 1's I/O and sound boards, which it carries. Its picture is model2video.c's.

#ifndef ARQ_MDL_MODEL2_H
#define ARQ_MDL_MODEL2_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

enum {
	M2_UNIT_HZ = 400000000,  // the board's time: every clock on it is a whole number of these
	M2_I960_UNITS = 16,      // 25 MHz
	M2_SUB_UNITS = 5,        // Model 1's I/O and sound boards count in 80 MHz units
	M2_FINE_PER_UNIT = 25000000,  // the TGP's cycle in 1/M2_FINE_PER_UNIT of a unit (100 as)
	M2_TGP_FINE = 599999988,      // 50 MHz / 3 as MAME's scheduler has it: 59,999,998,800 as
	M2_SHARC_FINE = 312500000,    // 2B-CRX's SHARC at 32 MHz: 31,250,000,000 as
	M2_TGPX4_FINE = 500000000,    // 2C-CRX's MB86235 at 20 MHz: 20 units
	M2_EDGE_UNITS = 400,          // the serial link's 500 kHz clock changes every microsecond
	M2_LINE_TICKS = 656,
	M2_LINE_UNITS = M2_LINE_TICKS * 25,  // 16 MHz pixels
	M2_LINES = 424,
	M2_VBLANK_LINE = 384,
};

void model2Power(void);
// Frees what a game kept after it ends (the recompiler).
void model2Unload(void);
void model2RunFrame(void);
bool model2Stopped(void);

// For Model 1's I/O and sound boards, in their 80 MHz units (model1.c sends theirs here).
void model2SyncTo(uint64_t time);
void model2SyncEvents(uint64_t time);
void model2Rxd(int state);

enum { M2_NVRAM_BYTES = 0x4000 + 128 };
void model2NvramSave(uint8_t* data);
void model2NvramLoad(const uint8_t* data);

// Save states (as model1StateSize and the rest).
size_t model2StateSize(void);
void model2StateSave(void* data);
bool model2StateLoad(const void* data, size_t size);

void model2Trace(FILE* file);
void model2TraceTgp(FILE* file);

// The board running now (set by model2Power, cleared by model1Power).
extern bool model2Active;

// How frames end and where fields are drawn, as model1SetDrawing has them: a frame ends lines lines after
// its field is drawn (0: as it is), and with thread the field is drawn on a thread of its own, where the
// machine has a second core to give it, while the board runs on. Pictures and sound are the same
// either way: where a frame ends moves only where the frontend's input comes in. Kept over power and
// loads; set between frames.
void model2SetDrawing(int lines, bool thread);
// Balanced and Fast (mdlMode): the i960 runs on the recompiler, where the build has one, and the clock
// edges of the serial link to the sound board run in a batch at the end of each slice (at each line, or
// sooner) rather than each ending a slice of its own, so a byte between the boards can arrive up to a
// line later than on the hardware. Off for Exact. Kept over power and loads; set between frames.
void model2SetBatched(bool on);
// Fields drawn for a GPU renderer into scene (model2VideoScene), or pictures again with NULL. Kept over
// power and loads; set between frames.
struct Model2Scene;
void model2SetScene(struct Model2Scene* scene);
// The lines past the draw for a drawing thread: up to the line before the vertical blank, where the
// next list is taken in (which must wait for the drawing), so the drawing has as long as it can.
enum { M2_DRAW_LINES = M2_VBLANK_LINE - 1 };

struct Model2Counts {
	uint64_t instructions;
	uint32_t pc;               // the i960's at the end of the last field
	uint64_t fifoEmptyReads;   // the i960 read the TGP's empty output FIFO
	uint64_t fifoFullWrites;   // the i960 wrote its full input FIFO
	uint64_t fifoLost;         // words pushed past a full FIFO's room for more
	uint64_t tgpCycles;        // the TGP's cycles run
	uint64_t tgpHalted;        // and let pass while it was halted
	uint64_t i960Halted;       // the i960's cycles let pass while it was halted
	uint64_t soundBytes;       // bytes the i960 wrote to the link
	uint64_t geoWords;         // words the i960 gave the geometrizer
	uint64_t unmapped;         // accesses to nothing
	uint32_t unmappedAt;       // the last of them
	uint64_t fatal;
	char fatalText[160];
};
extern struct Model2Counts model2Counts;

#endif
