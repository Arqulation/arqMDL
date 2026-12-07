/* Copyright (c) Farfetch'd, R. Belmont
 * Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Ported from MAME 0.289's src/devices/cpu/v60 (BSD-3-Clause, copyright Farfetch'd and R. Belmont);
 * see LICENSES/BSD-3-Clause-MAME.txt. */

#ifndef ARQ_MDL_V60_H
#define ARQ_MDL_V60_H

#include <stdbool.h>
#include <stdint.h>

// The NEC V60 (uPD70615/uPD70616): Model 1's main processor. Its state is this struct; its instructions
// are in v60.inc, which the machine includes after defining its bus (v60.inc lists the macros), so the
// compiler inlines the bus into the processor.
//
// The registers are kept as MAME numbers them: 0 to 28 the general registers, 29 AP, 30 FP, 31 SP,
// 32 PC, 33 PSW (its low four bits, the flags, live in `flags` while an instruction runs), then the
// privileged registers (V60_ISP and on, below).

enum {
	V60_AP = 29, V60_FP = 30, V60_SP = 31, V60_PC = 32, V60_PSW = 33,
	V60_ISP = 36, V60_L0SP = 37, V60_L1SP = 38, V60_L2SP = 39, V60_L3SP = 40,
	V60_SBR = 41, V60_TR = 42, V60_SYCW = 43, V60_TKCW = 44, V60_PIR = 45,
	V60_PSW2 = 51, V60_ATBR0 = 52, V60_ATLR0 = 53, V60_ATBR1 = 54, V60_ATLR1 = 55,
	V60_ATBR2 = 56, V60_ATLR2 = 57, V60_ATBR3 = 58, V60_ATLR3 = 59, V60_TRMODE = 60,
	V60_ADTR0 = 61, V60_ADTR1 = 62, V60_ADTMR0 = 63, V60_ADTMR1 = 64,
	V60_REGS = 68,
};

// The interrupt line's states, as MAME has them: a held line is let go when the interrupt is taken.
enum { V60_LINE_CLEAR = 0, V60_LINE_ASSERT = 1, V60_LINE_HOLD = 2 };

struct V60 {
	uint32_t reg[V60_REGS];
	struct {
		uint8_t CY, OV, S, Z;
	} flags;
	uint8_t irq_line, nmi_line;
	uint32_t PPC;      // the address of the instruction being executed
	int32_t icount;    // clock ticks left to run
	int32_t stall_io;  // an IN instruction is to be tried again (the machine's port wasn't ready)
	// The instruction being executed's working values (MAME's), here so that the state is the one struct.
	uint32_t op1, op2;
	uint8_t flag1, flag2;
	uint8_t instflags;
	uint32_t lenop1, lenop2;
	uint8_t subop;
	uint32_t bamoffset1, bamoffset2;
	uint8_t amflag;
	uint32_t amout;
	uint32_t bamoffset;
	uint32_t amlength1, amlength2;
	uint32_t modadd;
	uint8_t modm;
	uint8_t modval;
	uint8_t modval2;
	uint8_t modwritevalb;
	uint16_t modwritevalh;
	uint32_t modwritevalw;
	uint8_t moddim;
};

#endif
