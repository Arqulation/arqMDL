/* Copyright (c) Farfetch'd, R. Belmont
 * Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * As MAME 0.285 (the MAME tools/i960fuzz.lua runs) has them in src/devices/cpu/i960/i960.cpp
 * (BSD-3-Clause, copyright Farfetch'd and R. Belmont; see LICENSES/BSD-3-Clause-MAME.txt), where arqMDL's
 * i960 follows Intel's manual instead (docs/OPEN-QUESTIONS.md; 0.289 has them as 0.285 does): addc,
 * subc, dmovt, modi, faultno, the rounding to the nearest, and the priority an interrupt sets. For
 * tools/i960fuzz.c built with -DI960FUZZ_MAME, which runs these in place of the port's so that what is
 * left different from MAME is something else. Where MAME's C is undefined (modi's product overflowing),
 * these do what its x86-64 build does. Included by src/cpu/i960/i960.inc (I960_EXTRA_OPS). */

#define I960_OP(op) op##Mame

// Added in 32 bits and widened after: the carry never set.
static void i960_addcMame(uint32_t opcode) {
	i960.icount -= 2;
	uint32_t const t1 = i960_get_1_ri(opcode);
	uint32_t const t2 = i960_get_2_ri(opcode);
	uint64_t const res = (uint32_t) (t2 + (t1 + ((i960.AC >> 1) & 1)));
	i960_set_ri(opcode, (uint32_t) res);
	i960.AC &= ~0x3u;
	i960.AC |= (res & ((uint64_t) 1 << 32)) ? 0x2 : 0;
	i960.AC |= ((res ^ t1) & (res ^ t2) & 0x80000000) ? 1 : 0;
}

// src2 - (src1 + the carry), in 32 bits: the carry never set.
static void i960_subcMame(uint32_t opcode) {
	i960.icount -= 2;
	uint32_t const t1 = i960_get_1_ri(opcode);
	uint32_t const t2 = i960_get_2_ri(opcode);
	uint64_t const res = (uint32_t) (t2 - (t1 + ((i960.AC >> 1) & 1)));
	i960_set_ri(opcode, (uint32_t) res);
	i960.AC &= ~0x3u;
	i960.AC |= (res & ((uint64_t) 1 << 32)) ? 0x2 : 0;
	i960.AC |= ((t2 ^ t1) & (t2 ^ res) & 0x80000000) ? 1 : 0;
}

// The arithmetic controls' upper half cleared too.
static void i960_dmovtMame(uint32_t opcode) {
	i960.icount -= 7;
	uint32_t const t1 = i960_get_1_ri(opcode);
	i960_set_ri(opcode, t1);
	i960.AC &= 0xfff8;
	if ((t1 & 0xff) < 0x30 || (t1 & 0xff) > 0x39) {
		i960.AC |= 2;
	}
}

// The sign of the operands' product, wrapped to 32 bits.
static void i960_modiMame(uint32_t opcode) {
	i960.icount -= 37;
	int32_t const src1 = (int32_t) i960_get_1_ri(opcode);
	int32_t const src2 = (int32_t) i960_get_2_ri(opcode);
	if (!src1 || (src1 == -1 && src2 == INT32_MIN)) {
		I960_FATAL("I960: %x: modi by %d\n", i960.PIP, src1);  // MAME's host would trap
		return;
	}
	int32_t dst = src2 - (src2 / src1) * src1;
	if ((int32_t) ((uint32_t) src2 * (uint32_t) src1) < 0 && dst != 0) {
		dst += src1;
	}
	i960_set_ri(opcode, (uint32_t) dst);
}

// A branch where the condition code is 000.
static void i960_faultnoMame(uint32_t opcode) {
	i960.icount--;
	if (!(i960.AC & 7)) {
		i960.IP += i960_get_disp(opcode);
	}
}

// Ties rounded away from 0.
static double i960_round_to_intMame(double val) {
	switch ((i960.AC >> 30) & 3) {
	case 0:
		return round(val);
	case 1:
		return floor(val);
	case 2:
		return ceil(val);
	default:
		return trunc(val);
	}
}

// The interrupt's priority or'd into the processor's; bits 8 to 12 cleared.
static uint32_t i960_interrupt_pcMame(uint32_t pc, int lvl) {
	pc &= ~0x1f00u;
	return pc | (uint32_t) lvl << 16 | 0x2002;
}
