/* Copyright (c) Farfetch'd, R. Belmont
 * Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Ported from MAME 0.289's src/devices/cpu/i960 (BSD-3-Clause, copyright Farfetch'd and R. Belmont);
 * see LICENSES/BSD-3-Clause-MAME.txt. */

#ifndef ARQ_MDL_I960_H
#define ARQ_MDL_I960_H

#include <stdbool.h>
#include <stdint.h>

// The Intel 80960KB: Model 2's main processor, a 32-bit RISC with a floating-point unit. Its state is
// this struct; its instructions are in i960.inc, which the machine includes after defining its bus
// (i960.inc lists the macros), so the compiler inlines the bus into the processor.
//
// The registers are kept as MAME numbers them: r[0] to r[15] the local registers (r0 PFP, r1 SP, r2 RIP),
// r[16] to r[31] the global ones (g0 to g15, g15 being FP).

enum { I960_PFP = 0, I960_SP = 1, I960_RIP = 2, I960_FP = 31 };

// The four interrupt lines, and how many register sets the chip keeps on board for calls (MAME's four).
enum { I960_IRQ0, I960_IRQ1, I960_IRQ2, I960_IRQ3, I960_RCACHE_SIZE = 4 };

struct I960 {
	uint32_t r[0x20];
	uint32_t rcache[I960_RCACHE_SIZE][0x10];
	uint32_t rcacheFrameAddr[I960_RCACHE_SIZE];
	// How deep in calls the chip is: 0 to I960_RCACHE_SIZE - 1 have the caller's registers on board,
	// beyond that in memory.
	int32_t rcachePos;
	double fp[4];  // the floating-point registers, as MAME keeps them (in double precision)
	uint32_t SAT, PRCB, PC, AC, IP, PIP, ICR;
	// The PRCB's interrupt table and interrupt stack pointers, which the chip reads at initialization
	// and at a reinitialize IAC and keeps (Intel's manual: it "reads the pointers from the IMI in
	// memory and caches them"); MAME reads them from the PRCB at each interrupt.
	uint32_t intTable, intStack;
	int32_t immediateIrq, immediateVector, immediatePri;
	int8_t irqLineState[4];
	// A load or store of several words that the machine stalled part way (Model 2's FIFOs): it goes on
	// from the word given when the instruction is run again.
	struct {
		uint32_t t1, t2;
		int32_t index, size;
		bool burstMode, isWriteOp;
	} stallState;
	bool stalled;    // the machine stalled the instruction being run (i960Stall)
	int32_t icount;  // cycles left to run
};

#endif
