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
	MDL_MODEL2O,  // the original Model 2 board
	MDL_MODEL2A,  // Model 2A-CRX
	MDL_MODEL2B,  // Model 2B-CRX
	MDL_MODEL2C,  // Model 2C-CRX
	MDL_MODEL3_10,  // Model 3 Step 1.0
	MDL_MODEL3_15,  // Model 3 Step 1.5
	MDL_MODEL3_20,  // Model 3 Step 2.0
	MDL_MODEL3_21,  // Model 3 Step 2.1
	MDL_NAMCO21,  // Namco's System 21, the later board with five signal processors
};

// What a set's board has beside the board itself.
enum {
	MDL_LINK = 1 << 0,     // a link board, for linked cabinets
	MDL_DSB = 1 << 1,      // the digital sound board (a Z80 and MPEG audio)
	MDL_IO2 = 1 << 2,      // the second kind of I/O board (Model 1)
	MDL_TRACKER = 1 << 3,  // a position tracker board with its own i386SX
	MDL_R360 = 1 << 4,     // an R360 cabinet, whose controller is on the I/O board's drive port
	MDL_COMP5838 = 1 << 5,  // the 315-5838 (317-0229) compression chip
	MDL_FOUR_PLAYERS = 1 << 6,  // four players' controls, two at a time, picked by the 315-5649's port F
	MDL_SERIAL_GUNS = 1 << 7,   // light guns, read through the 315-5649's second serial channel
	MDL_DRIVE_ECHO = 1 << 8,    // a cabinet's motion board on ports D and E, as MAME stands in for it
	MDL_DSB2 = 1 << 9,          // the second digital sound board (a 68000 and MPEG audio)
	MDL_M3_SCSI_C0 = 1 << 10,     // Model 3: the 53C810 at 0xc0000000
	MDL_M3_SCSI_C1 = 1 << 11,     // at 0xc1000000
	MDL_M3_SCSI_F9 = 1 << 12,     // at 0xf9000000
	MDL_M3_OLD_REAL3D = 1 << 14,  // a Step 2.x board whose Real3D gives Step 1.x's PCI ID
	MDL_NOT_WORKING = 1 << 15,  // MAME 0.289 marks it not working
	MDL_M3_ROM_BANK2 = 1 << 16,   // a second bank of the CROMs at 0xc3000000
	MDL_BOOT_PIC = 1 << 17,       // a modified set's own protection chip, a PIC with its program ROMs
};

enum MdlStepOp {
	MDL_STEP_REGION,  // a region of `length` bytes, filled with `flags`
	MDL_STEP_LOAD,    // a file into the last region made
	MDL_STEP_COPY,    // `length` bytes of region `name` from `crc` to `offset` in the last region made
	MDL_STEP_KEY,     // the 315-5881 protection chip's key, in `crc`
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

// One of a set's controls, as MAME 0.289's input ports have it: a bit of one of the I/O board's digital
// ports, or one of its analog inputs (or, on an R360 cabinet, the throttle its controller reports:
// MDL_INPUT_THROTTLE).
enum MdlControlKind {
	MDL_CTL_COIN, MDL_CTL_START, MDL_CTL_TEST, MDL_CTL_SERVICE, MDL_CTL_BUTTON,
	MDL_CTL_UP, MDL_CTL_DOWN, MDL_CTL_LEFT, MDL_CTL_RIGHT,
	MDL_CTL_STICK_X, MDL_CTL_STICK_Y, MDL_CTL_PADDLE, MDL_CTL_PEDAL, MDL_CTL_PEDAL2, MDL_CTL_PEDAL3,
	MDL_CTL_GUN_X, MDL_CTL_GUN_Y,          // a light gun's axes, on the board's gun input `input`
	MDL_CTL_GEAR_DOWN, MDL_CTL_GEAR_UP,    // a gearbox (MAME's gear buttons), on bits `bit` to `bit` + 2
	MDL_CTL_UP2, MDL_CTL_DOWN2, MDL_CTL_LEFT2, MDL_CTL_RIGHT2,  // twin sticks' right one
	MDL_CTL_PADDLE_V,  // a paddle's up and down (on the right stick)
};
// Where an analog control is read when it isn't one of the eight analog inputs: an R360 cabinet's
// throttle, or a whole digital port (MDL_INPUT_DIGITAL plus the port).
enum { MDL_INPUT_THROTTLE = 8, MDL_INPUT_DIGITAL = 16 };
struct MdlControl {
	uint8_t kind;
	uint8_t player;      // from 1 (a coin's, a start's and a service coin's is its number)
	uint8_t number;      // a coin's, a start's, a service coin's or a button's number (from 1)
	uint8_t input, bit;  // the digital port (0 to 2) and its bit, or the analog input (0 to 7, or 8)
	uint8_t on;          // a digital one's bit when pressed
	uint16_t low, high, center;  // an analog one's range and default (a pedal's released is low)
	bool reverse;        // MAME reverses the axis
	const char* name;    // MAME's name for it, or NULL
};

struct MdlSet {
	uint32_t name;    // the CRC-32 of the set's name, in lower case
	uint32_t parent;  // the same of its parent's, 0 for none
	uint8_t board;
	uint32_t features;
	uint16_t first, count;  // its steps
	// What the I/O board's inputs read with nothing pressed or moved, as MAME 0.289 has them: its three
	// digital ports and its eight analog ones (0xff where the set's cabinet has none).
	uint8_t digital[3];
	uint8_t analog[8];
	uint16_t firstControl;  // its controls in mdlControls
	uint8_t controls;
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
	uint32_t key5881;  // the 315-5881's key, 0 for none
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
