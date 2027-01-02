/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * The ports and the lists follow MAME 0.289's namcos21_dsp_c67.cpp (BSD-3-Clause, copyright Phil
 * Stroffolino and David Haywood); see LICENSES/BSD-3-Clause-MAME.txt. */

// System 21's board of signal processors: five TMS320C25s with Namco's program in their ROM (the C67), all at
// 40 MHz. The master shares 32K words with the 68000s, reads the ROM of points, and gives the C317 (the
// "IDC") lists in that memory to send to the four slaves, which turn points into quads.

#ifndef ARQ_MDL_NAMCO21DSP_H
#define ARQ_MDL_NAMCO21DSP_H

#include "tms320c25.h"

enum { N21_SLAVES = 4, N21_QUEUE = 0x4000, N21_POINTS = 0x20000 };

struct Namco21Slave {
	struct Tms25 cpu;
	uint16_t program[0x1000];   // at 8000h
	uint16_t queue[N21_QUEUE];  // what the IDC has sent it
	uint32_t first, count;
};

struct Namco21Dsp {             // part of the board's state
	struct Tms25 master;
	uint16_t program[0x4000];   // the master's, at 8000h
	uint16_t ram[0x8000];       // its data at 8000h, and the 68000s'
	struct Namco21Slave slave[N21_SLAVES];
	uint32_t pointRom;          // the word of the point ROM the master reads next
	uint32_t pointWord;
	bool pointHigh;             // its upper byte waits to be read
	uint16_t list;              // the IDC's list: where it goes on, 0 for none
	uint8_t next;               // the slave the next packet is for
	uint16_t port[16];          // what the master last wrote to each
	uint16_t pointControl;
	uint32_t pointAt;
	uint8_t points[N21_POINTS];  // the "point RAM": quads' colors and corners
	uint8_t cue[2][0x400];      // the depth cue's
	bool reset, waits;          // held in reset; and the first frame since not started
	uint32_t lost;              // words sent to a full queue
};

void namco21DspPower(void);
bool namco21DspSane(const struct Namco21Dsp* saved);  // its places in the queues and memories are inside them
void namco21DspReset(bool on);
void namco21DspStart(void);
void namco21DspBlank(void);
void namco21DspRun(int64_t until);  // in the processors' cycles
void namco21DspRamWrite(uint16_t at, uint16_t data);
void namco21PointControl(uint16_t data);
uint8_t namco21PointRead(void);
void namco21PointWrite(uint8_t data);
uint8_t namco21CueRead(unsigned at);
void namco21CueWrite(unsigned at, uint8_t data);

const struct Tms25Bus* namco21MasterBus(void);  // for tests

// For tests: each word through a port: who is 0 for the master and 1 to 4 for the slaves. Or NULL.
extern void (*namco21Port)(unsigned who, bool out, unsigned port, uint16_t data);

#endif
