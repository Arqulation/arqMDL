/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// One of System 21's two 68000s (namco21cpu.inc, built twice: namco21main.c and namco21sub.c, each its own
// file for m68k.inc's names), with its clock, in the processor's own clocks from power-on.

#ifndef ARQ_MDL_NAMCO21CPU_H
#define ARQ_MDL_NAMCO21CPU_H

#include "c148.h"
#include "m68k.h"

struct Namco21Cpu {
	struct M68000 cpu;
	struct C148 intc;
	int64_t clock;
	uint64_t instructions;
	bool reset;  // held in reset
};

void namco21MainReset(void);  // let out of reset: the vectors read
void namco21SubReset(void);
void namco21MainRun(int64_t until);
void namco21SubRun(int64_t until);
void namco21MainLoaded(void);
void namco21SubLoaded(void);

#endif
