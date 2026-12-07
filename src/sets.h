/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The sets arqMDL knows, and a set loaded from its zip (and its parent's) into the regions its board
// reads. The table is src/sets.inc, made by tools/mksets.py from MAME's ROM lists.

#ifndef ARQ_MDL_SETS_H
#define ARQ_MDL_SETS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum MdlBoard {
	MDL_MODEL1 = 1,
};

// What a set's board has beside the board itself.
enum {
	MDL_LINK = 1 << 0,     // a link board, for linked cabinets
	MDL_DSB = 1 << 1,      // the digital sound board (a Z80 and MPEG audio)
	MDL_IO2 = 1 << 2,      // the second kind of I/O board (Model 1)
	MDL_TRACKER = 1 << 3,  // a position tracker board with its own i386SX
	MDL_NOT_WORKING = 1 << 15,  // MAME 0.289 marks it not working
};

enum MdlStepOp {
	MDL_STEP_REGION,  // a region of `length` bytes, filled with `flags`
	MDL_STEP_LOAD,    // a file into the last region made
	MDL_STEP_ZIP,     // the files after it are a board's own (its I/O board's BIOS): looked for in that
	                  // board's zip too, mdlDeviceZips[region], whose name's CRC-32 is `name`
};

enum {
	MDL_ROM_SWAP = 1 << 0,     // each group's bytes reversed
	MDL_ROM_NODUMP = 1 << 1,   // never read out of a board: nothing to load
	MDL_ROM_BADDUMP = 1 << 2,  // MAME marks the dump as known to be bad
	MDL_ROM_RELOAD = 1 << 3,   // the file before it again, all of it or its start, somewhere else
};

// A step of a set's loading, as MAME lists its ROMs. A file's `length` bytes go to `offset` in the
// region, `group` bytes at a time with `skip` bytes passed over after each group.
struct MdlStep {
	uint8_t op, region;
	uint32_t name;  // the CRC-32 of the file's name, in lower case
	uint32_t crc;
	uint32_t offset, length;
	uint8_t group, skip;
	uint8_t flags;
};

struct MdlSet {
	uint32_t name;    // the CRC-32 of the set's name, in lower case
	uint32_t parent;  // the same of its parent's, 0 for none
	uint8_t board;
	uint16_t features;
	uint16_t first, count;  // its steps
	// What the I/O board's inputs read with nothing pressed or moved, as MAME 0.289 has them: its three
	// digital ports and its eight analog ones (0xff where the set's cabinet has none).
	uint8_t digital[3];
	uint8_t analog[8];
};

#include "sets.inc"

// A region's bytes, in the order its processor sees them at rising addresses (a big-endian board's
// words high byte first): MAME's layout before its loader swaps regions to the host's byte order.
struct MdlRegionData {
	uint8_t* data;
	uint32_t size;
};

struct MdlGame {
	const struct MdlSet* set;
	struct MdlRegionData region[MDL_REGIONS];
	int badDumps;  // files loaded that MAME marks as bad dumps
	int renamed;   // files found by their name whose CRC differs from MAME's
	char problem[512];  // why it didn't load, or what was odd about it
};

// Loads the set whose zip is at path, finding its parent's zip in the same folder. False with the
// reason in g->problem.
bool mdlGameLoad(struct MdlGame* g, const char* path);
void mdlGameFree(struct MdlGame* g);
// The set whose zip has this name (a path; the folders and .zip are dropped), NULL for none.
const struct MdlSet* mdlSetByName(const char* path);
const char* mdlBoardName(int board);

#endif
