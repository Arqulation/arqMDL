/* Copyright (c) Olivier Galibert
 * Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Ported from MAME 0.289's src/devices/cpu/mb86233 (BSD-3-Clause, copyright Olivier Galibert);
 * see LICENSES/BSD-3-Clause-MAME.txt. */

#ifndef ARQ_MDL_MB86233_H
#define ARQ_MDL_MB86233_H

#include <stdint.h>

// The Fujitsu MB86233 (and MB86234), the "TGP": Model 1's and Model 2's geometry processor, a DSP that
// does floating point in a cycle or two. Its state is this struct; its instructions are in mb86233.inc,
// which the machine includes after defining its buses (mb86233.inc lists the macros), so the compiler
// inlines the buses into the processor.

// The status register's bits (MAME's names, without its F_). The program can test ZRD, SGD, ZC0 and ZC1
// (and the four GPIO inputs); the rest are kept as MAME keeps them.
enum {
	MB86233_ZRC = 0x00000001, MB86233_ZRD = 0x00000002, MB86233_SGC = 0x00000004, MB86233_SGD = 0x00000008,
	MB86233_CPC = 0x00000010, MB86233_CPD = 0x00000020, MB86233_OVC = 0x00000040, MB86233_OVD = 0x00000080,
	MB86233_UNC = 0x00000100, MB86233_UND = 0x00000200, MB86233_DVZC = 0x00000400, MB86233_DVZD = 0x00000800,
	MB86233_ZX0 = 0x08000000, MB86233_ZX1 = 0x10000000, MB86233_ZX2 = 0x20000000,
	MB86233_ZC0 = 0x40000000, MB86233_ZC1 = 0x80000000,
};

struct MB86233 {
	uint32_t st, a, b, d, p;
	// What the instruction's ALU operation will write once its transfer is done (MAME's alu_*).
	uint32_t aluStmask, aluStset, aluR1, aluR2;
	uint16_t ppc, pc, sp, b0, b1, x0, x1, i0, i1, vsmr, pcs[4], mask, m;
	uint8_t r, rpc, c0, c1, sft, vsm;
	uint8_t gpio[4];  // the four inputs a branch can test
	uint8_t stall;    // a read found nothing (an empty FIFO): the instruction is run again
	int32_t icount;   // cycles left to run
};

#endif
