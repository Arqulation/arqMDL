/* Copyright (c) Olivier Galibert
 * Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Ported from MAME 0.289's src/devices/cpu/mb86233/mb86233.cpp (BSD-3-Clause, copyright Olivier
 * Galibert); see LICENSES/BSD-3-Clause-MAME.txt. */

// The MB86233, MAME's (Olivier Galibert's, from ElSemi's work), in C, member function by member
// function with MAME's names kept so that each can be compared with its original.
//
// MAME's notes, in short: the chip has two RAM banks, 256 words at 0x000 and 512 at 0x200; a move or load
// names one side's bank by adding 0x200 to the address, which can then land anywhere, and the machine
// puts what it likes outside the RAM (Model 1 its FIFOs, at 0x100 and 0x400). It works in floating point
// (IEEE single) or fixed point; Sega's programs switch to floating point first thing and stay there, so
// fixed point isn't done. Its interrupts aren't done either. When an instruction's transfer and its ALU
// operation write the same register, the transfer wins over an integer operation and a floating-point
// one wins over the transfer, which writes its result a cycle later.
//
// Before including it, the machine defines:
//   tgp                          its struct MB86233 (an lvalue)
//   MB86233_FETCH(a)             the program bus (16-bit word addresses, 32-bit words), as instructions
//   MB86233_PROGRAM(a)           the program bus, as data ("mov mem (o)")
//   MB86233_DATA_READ(a), MB86233_DATA_WRITE(a, v)        the data bus (the RAM and what's around it)
//   MB86233_IO_READ(a), MB86233_IO_WRITE(a, v)            the external bus
// and may define:
//   MB86233_RF_READ(a), MB86233_RF_WRITE(a, v)            the register file's 16 words (nothing without)
//   MB86233_LOG(...)             what MAME logs (printf's arguments); nothing without it
//   MB86233_HOOK()               called before each instruction (a trace or a debugger)
// and gets mb86233Power, mb86233Run and mb86233Stall. A read the machine can't answer yet (an empty FIFO)
// calls mb86233Stall: the instruction then does nothing and is run again.
//
// Timing: an instruction takes a cycle, two when its ALU operation is a floating-point one (MAME's
// assumption). The chip runs at a third of its clock.
//
// Floating point is done in the host's single precision, which gives the same results on x86-64 and
// AArch64 as long as the compiler doesn't fuse a multiply and an add (-ffp-contract=off). A conversion
// to an integer of a value out of its range (or NaN) gives 0x80000000 on both, as MAME does on x86-64
// (AArch64's own conversion would saturate).

#include "mb86233.h"

#include <math.h>
#include <string.h>

#ifndef MB86233_LOG
#define MB86233_LOG(...) ((void) 0)
#endif
#ifndef MB86233_RF_READ
#define MB86233_RF_READ(a) 0u
#define MB86233_RF_WRITE(a, v) ((void) 0)
#endif

static inline float mb86233_u2f(uint32_t v) {
	float f;
	memcpy(&f, &v, sizeof(f));
	return f;
}

static inline uint32_t mb86233_f2u(float f) {
	uint32_t v;
	memcpy(&v, &f, sizeof(v));
	return v;
}

// A float to a 32-bit integer the way x86-64's conversion does it: out of range (or NaN) gives 0x80000000.
static inline uint32_t mb86233_f2s(float f) {
	if (!(f >= -2147483648.0f && f < 2147483648.0f)) {
		return 0x80000000u;
	}
	return (uint32_t) (int32_t) f;
}

static inline uint32_t mb86233_sext(uint32_t v, int bits) {
	uint32_t const m = 1u << (bits - 1);
	v &= (1u << bits) - 1;
	return (v ^ m) - m;
}

static void mb86233Power(void) {
	memset(&tgp, 0, sizeof(tgp));
	tgp.st = MB86233_ZRC | MB86233_ZRD | MB86233_ZX0 | MB86233_ZX1 | MB86233_ZX2 | MB86233_ZC0 | MB86233_ZC1;
	tgp.r = 1;
	tgp.rpc = 1;
	tgp.c0 = 1;
	tgp.c1 = 1;
	tgp.vsmr = 7;
	tgp.m = 1;
}

static inline void mb86233Stall(void) {
	tgp.stall = 1;
}

static inline uint32_t mb86233_set_exp(uint32_t val, uint32_t exp) {
	return (val & 0x807fffff) | ((exp & 0xff) << 23);
}

static inline uint32_t mb86233_set_mant(uint32_t val, uint32_t mant) {
	return (val & 0x07f800000) | ((mant & 0x00800000) << 8) | (mant & 0x007fffff);
}

static inline uint32_t mb86233_get_exp(uint32_t val) {
	return (val >> 23) & 0xff;
}

static inline uint32_t mb86233_get_mant(uint32_t val) {
	return val & 0x80000000 ? val | 0x7f800000 : val & 0x807fffff;
}

static inline void mb86233_pcs_push(void) {
	for (unsigned i = 3; i; i--) {
		tgp.pcs[i] = tgp.pcs[i - 1];
	}
	tgp.pcs[0] = tgp.pc;
}

static inline void mb86233_pcs_pop(void) {
	tgp.pc = tgp.pcs[0];
	for (unsigned i = 0; i != 3; i++) {
		tgp.pcs[i] = tgp.pcs[i + 1];
	}
}

static inline void mb86233_stset_set_sz_int(uint32_t val) {
	tgp.aluStset = val ? (val & 0x80000000 ? MB86233_SGD : 0) : MB86233_ZRD;
}

static inline void mb86233_stset_set_sz_fp(uint32_t val) {
	tgp.aluStset = (val & 0x7fffffff) ? (val & 0x80000000 ? MB86233_SGD : 0) : MB86233_ZRD;
}

enum { MB86233_DFLAGS = MB86233_ZRD | MB86233_SGD | MB86233_CPD | MB86233_OVD | MB86233_DVZD };

static void mb86233_alu_pre(uint32_t alu) {
	switch (alu) {
	case 0x00:  // no alu
		break;
	case 0x01:  // andd
		tgp.aluStmask = MB86233_DFLAGS;
		tgp.aluR1 = tgp.d & tgp.a;
		mb86233_stset_set_sz_int(tgp.aluR1);
		break;
	case 0x02:  // orad
		tgp.aluStmask = MB86233_DFLAGS;
		tgp.aluR1 = tgp.d | tgp.a;
		mb86233_stset_set_sz_int(tgp.aluR1);
		break;
	case 0x03:  // eord
		tgp.aluStmask = MB86233_DFLAGS;
		tgp.aluR1 = tgp.d ^ tgp.a;
		mb86233_stset_set_sz_int(tgp.aluR1);
		break;
	case 0x04:  // notd
		tgp.aluStmask = MB86233_DFLAGS;
		tgp.aluR1 = ~tgp.d;
		mb86233_stset_set_sz_int(tgp.aluR1);
		break;
	case 0x05: {  // fcpd
		tgp.aluStmask = MB86233_DFLAGS;
		uint32_t const r = mb86233_f2u(mb86233_u2f(tgp.d) - mb86233_u2f(tgp.a));
		mb86233_stset_set_sz_fp(r);
		break;
	}
	case 0x06:  // fadd
		tgp.aluStmask = MB86233_DFLAGS;
		tgp.aluR1 = mb86233_f2u(mb86233_u2f(tgp.d) + mb86233_u2f(tgp.a));
		mb86233_stset_set_sz_fp(tgp.aluR1);
		break;
	case 0x07:  // fsbd
		tgp.aluStmask = MB86233_DFLAGS;
		tgp.aluR1 = mb86233_f2u(mb86233_u2f(tgp.d) - mb86233_u2f(tgp.a));
		mb86233_stset_set_sz_fp(tgp.aluR1);
		break;
	case 0x08:  // fml
		tgp.aluStmask = 0;
		tgp.aluR1 = mb86233_f2u(mb86233_u2f(tgp.a) * mb86233_u2f(tgp.b));
		tgp.aluStset = 0;
		break;
	case 0x09:  // fmsd
		tgp.aluStmask = MB86233_DFLAGS;
		tgp.aluR1 = mb86233_f2u(mb86233_u2f(tgp.d) + mb86233_u2f(tgp.p));
		tgp.aluR2 = mb86233_f2u(mb86233_u2f(tgp.a) * mb86233_u2f(tgp.b));
		mb86233_stset_set_sz_fp(tgp.aluR1);
		break;
	case 0x0a:  // fmrd
		tgp.aluStmask = MB86233_DFLAGS;
		tgp.aluR1 = mb86233_f2u(mb86233_u2f(tgp.d) - mb86233_u2f(tgp.p));
		tgp.aluR2 = mb86233_f2u(mb86233_u2f(tgp.a) * mb86233_u2f(tgp.b));
		mb86233_stset_set_sz_fp(tgp.aluR1);
		break;
	case 0x0b:  // fabd
		tgp.aluStmask = MB86233_DFLAGS;
		tgp.aluR1 = tgp.d & 0x7fffffff;
		mb86233_stset_set_sz_fp(tgp.aluR1);
		break;
	case 0x0c:  // fsmd
		tgp.aluStmask = MB86233_DFLAGS;
		tgp.aluR1 = mb86233_f2u(mb86233_u2f(tgp.d) + mb86233_u2f(tgp.p));
		mb86233_stset_set_sz_fp(tgp.aluR1);
		break;
	case 0x0d:  // fspd
		tgp.aluStmask = MB86233_DFLAGS;
		tgp.aluR1 = tgp.p;
		tgp.aluR2 = mb86233_f2u(mb86233_u2f(tgp.a) * mb86233_u2f(tgp.b));
		mb86233_stset_set_sz_fp(tgp.aluR1);
		break;
	case 0x0e:  // cxfd
		tgp.aluStmask = MB86233_DFLAGS;
		tgp.aluR1 = mb86233_f2u((float) (int32_t) tgp.d);
		mb86233_stset_set_sz_int(tgp.aluR1);
		break;
	case 0x0f:  // cfxd
		tgp.aluStmask = MB86233_DFLAGS;
		switch ((tgp.m >> 1) & 3) {
		case 0:
			tgp.aluR1 = mb86233_f2s(roundf(mb86233_u2f(tgp.d)));
			break;
		case 1:
			tgp.aluR1 = mb86233_f2s(ceilf(mb86233_u2f(tgp.d)));
			break;
		case 2:
			tgp.aluR1 = mb86233_f2s(floorf(mb86233_u2f(tgp.d)));
			break;
		case 3:
			tgp.aluR1 = mb86233_f2s(mb86233_u2f(tgp.d));
			break;
		}
		mb86233_stset_set_sz_int(tgp.aluR1);
		break;
	case 0x10:  // fdvd
		tgp.aluStmask = MB86233_DFLAGS;
		tgp.aluR1 = mb86233_f2u(mb86233_u2f(tgp.d) / mb86233_u2f(tgp.a));
		mb86233_stset_set_sz_fp(tgp.aluR1);
		break;
	case 0x11:  // fned
		tgp.aluStmask = MB86233_DFLAGS;
		tgp.aluR1 = tgp.d ? tgp.d ^ 0x80000000 : 0;
		mb86233_stset_set_sz_fp(tgp.aluR1);
		break;
	case 0x13:  // d = b + a
		tgp.aluStmask = MB86233_DFLAGS;
		tgp.aluR1 = mb86233_f2u(mb86233_u2f(tgp.b) + mb86233_u2f(tgp.a));
		mb86233_stset_set_sz_fp(tgp.aluR1);
		break;
	case 0x14:  // d = b - a
		tgp.aluStmask = MB86233_DFLAGS;
		tgp.aluR1 = mb86233_f2u(mb86233_u2f(tgp.b) - mb86233_u2f(tgp.a));
		mb86233_stset_set_sz_fp(tgp.aluR1);
		break;
	// The shifts: MAME shifts by sft as x86-64 does, by its low five bits.
	case 0x16:  // lsrd
		tgp.aluStmask = MB86233_DFLAGS;
		tgp.aluR1 = tgp.d >> (tgp.sft & 31);
		mb86233_stset_set_sz_int(tgp.aluR1);
		break;
	case 0x17:  // lsld
		tgp.aluStmask = MB86233_DFLAGS;
		tgp.aluR1 = tgp.d << (tgp.sft & 31);
		mb86233_stset_set_sz_int(tgp.aluR1);
		break;
	case 0x18:  // asrd
		tgp.aluStmask = MB86233_DFLAGS;
		tgp.aluR1 = (uint32_t) ((int32_t) tgp.d >> (tgp.sft & 31));
		mb86233_stset_set_sz_int(tgp.aluR1);
		break;
	case 0x19:  // asld
		tgp.aluStmask = MB86233_DFLAGS;
		tgp.aluR1 = tgp.d << (tgp.sft & 31);
		mb86233_stset_set_sz_int(tgp.aluR1);
		break;
	case 0x1a:  // addd
		tgp.aluStmask = MB86233_DFLAGS;
		tgp.aluR1 = tgp.d + tgp.a;
		mb86233_stset_set_sz_int(tgp.aluR1);
		break;
	case 0x1b:  // subd
		tgp.aluStmask = MB86233_DFLAGS;
		tgp.aluR1 = tgp.d - tgp.a;
		mb86233_stset_set_sz_int(tgp.aluR1);
		break;
	default:
		MB86233_LOG("unhandled alu pre %02x\n", alu);
		break;
	}
}

static inline void mb86233_alu_update_st(void) {
	tgp.st = (tgp.st & ~tgp.aluStmask) | tgp.aluStset;
}

// The integer operations' results.
static inline void mb86233_alu_post_1(uint32_t alu) {
	switch (alu) {
	case 0x01: case 0x02: case 0x03: case 0x04:
	case 0x0e: case 0x0f: case 0x16: case 0x17:
	case 0x18: case 0x19: case 0x1a: case 0x1b:
		tgp.d = tgp.aluR1;
		mb86233_alu_update_st();
		break;
	default:
		break;
	}
}

// The floating-point operations' results, a cycle later.
static inline void mb86233_alu_post_2(uint32_t alu) {
	switch (alu) {
	case 0x05:  // flags only
		mb86233_alu_update_st();
		tgp.icount--;
		break;
	case 0x06: case 0x07: case 0x0b: case 0x0c:
	case 0x10: case 0x11: case 0x13: case 0x14:
		tgp.d = tgp.aluR1;
		mb86233_alu_update_st();
		tgp.icount--;
		break;
	case 0x08:
		tgp.p = tgp.aluR1;
		tgp.icount--;
		break;
	case 0x09: case 0x0a: case 0x0d:
		tgp.d = tgp.aluR1;
		tgp.p = tgp.aluR2;
		mb86233_alu_update_st();
		tgp.icount--;
		break;
	default:
		break;
	}
}

static inline uint16_t mb86233_ea_pre_0(uint32_t r) {
	switch (r & 0x180) {
	case 0x000:
		return (uint16_t) (r & 0x7f);
	case 0x080:
	case 0x100:
		return (uint16_t) ((r & 0x7f) + tgp.b0 + tgp.x0);
	case 0x180:
		switch (r & 0x60) {
		case 0x00: return (uint16_t) (tgp.b0 + tgp.x0);
		case 0x20: return tgp.x0;
		case 0x40: return (uint16_t) (tgp.b0 + (tgp.x0 & tgp.vsmr));
		case 0x60: return (uint16_t) (tgp.x0 & tgp.vsmr);
		}
	}
	return 0;
}

static inline void mb86233_ea_post_0(uint32_t r) {
	if (!(r & 0x100)) {
		return;
	}
	if (!(r & 0x080)) {
		tgp.x0 = (uint16_t) (tgp.x0 + tgp.i0);
	} else {
		tgp.x0 = (uint16_t) (tgp.x0 + mb86233_sext(r, 5));
	}
}

static inline uint16_t mb86233_ea_pre_1(uint32_t r) {
	switch (r & 0x180) {
	case 0x000:
		return (uint16_t) (r & 0x7f);
	case 0x080:
	case 0x100:
		return (uint16_t) ((r & 0x7f) + tgp.b1 + tgp.x1);
	case 0x180:
		switch (r & 0x60) {
		case 0x00: return (uint16_t) (tgp.b1 + tgp.x1);
		case 0x20: return tgp.x1;
		case 0x40: return (uint16_t) (tgp.b1 + (tgp.x1 & tgp.vsmr));
		case 0x60: return (uint16_t) (tgp.x1 & tgp.vsmr);
		}
	}
	return 0;
}

static inline void mb86233_ea_post_1(uint32_t r) {
	if (!(r & 0x100)) {
		return;
	}
	if (!(r & 0x080)) {
		tgp.x1 = (uint16_t) (tgp.x1 + tgp.i1);
	} else {
		tgp.x1 = (uint16_t) (tgp.x1 + mb86233_sext(r, 5));
	}
}

static uint32_t mb86233_read_reg(uint32_t r) {
	r &= 0x3f;
	if (r >= 0x20 && r < 0x30) {
		return MB86233_RF_READ(r & 0xf);
	}
	switch (r) {
	case 0x00: return tgp.b0;
	case 0x01: return tgp.b1;
	case 0x02: return tgp.x0;
	case 0x03: return tgp.x1;
	case 0x0c: return tgp.c0;
	case 0x0d: return tgp.c1;
	case 0x10: return tgp.a;
	case 0x11: return mb86233_get_exp(tgp.a);
	case 0x12: return mb86233_get_mant(tgp.a);
	case 0x13: return tgp.b;
	case 0x14: return mb86233_get_exp(tgp.b);
	case 0x15: return mb86233_get_mant(tgp.b);
	case 0x19: return tgp.d;
	case 0x1a: return mb86233_get_exp(tgp.d);
	case 0x1b: return mb86233_get_mant(tgp.d);
	case 0x1c: return tgp.p;
	case 0x1d: return mb86233_get_exp(tgp.p);
	case 0x1e: return mb86233_get_mant(tgp.p);
	case 0x1f: return tgp.sft;
	case 0x34: return tgp.rpc;
	default:
		MB86233_LOG("unimplemented read_reg(%02x) (%x)\n", r, tgp.ppc);
		return 0;
	}
}

static void mb86233_write_reg(uint32_t r, uint32_t v) {
	r &= 0x3f;
	if (r >= 0x20 && r < 0x30) {
		MB86233_RF_WRITE(r & 0xf, v);
		return;
	}
	switch (r) {
	case 0x00: tgp.b0 = (uint16_t) v; break;
	case 0x01: tgp.b1 = (uint16_t) v; break;
	case 0x02: tgp.x0 = (uint16_t) v; break;
	case 0x03: tgp.x1 = (uint16_t) v; break;
	case 0x05: tgp.i0 = (uint16_t) v; break;
	case 0x06: tgp.i1 = (uint16_t) v; break;
	case 0x08: tgp.sp = (uint16_t) v; break;
	case 0x0a:
		tgp.vsm = v & 7;
		tgp.vsmr = (uint16_t) ((8 << tgp.vsm) - 1);
		break;
	case 0x0c:
		tgp.c0 = (uint8_t) v;
		if (tgp.c0 == 1) {
			tgp.st |= MB86233_ZC0;
		} else {
			tgp.st &= ~(uint32_t) MB86233_ZC0;
		}
		break;
	case 0x0d:
		tgp.c1 = (uint8_t) v;
		if (tgp.c1 == 1) {
			tgp.st |= MB86233_ZC1;
		} else {
			tgp.st &= ~(uint32_t) MB86233_ZC1;
		}
		break;
	case 0x0f: break;
	case 0x10: tgp.a = v; break;
	case 0x11: tgp.a = mb86233_set_exp(tgp.a, v); break;
	case 0x12: tgp.a = mb86233_set_mant(tgp.a, v); break;
	case 0x13: tgp.b = v; break;
	case 0x14: tgp.b = mb86233_set_exp(tgp.b, v); break;
	case 0x15: tgp.b = mb86233_set_mant(tgp.b, v); break;
	case 0x19: tgp.d = v; break;
	case 0x1a: tgp.d = mb86233_set_exp(tgp.d, v); break;
	case 0x1b: tgp.d = mb86233_set_mant(tgp.d, v); break;
	case 0x1c: tgp.p = v; break;
	case 0x1d: tgp.p = mb86233_set_exp(tgp.p, v); break;
	case 0x1e: tgp.p = mb86233_set_mant(tgp.p, v); break;
	case 0x1f: tgp.sft = (uint8_t) v; break;
	case 0x34: tgp.rpc = (uint8_t) v; break;
	case 0x3c: tgp.mask = (uint16_t) v; break;
	default:
		MB86233_LOG("unimplemented write_reg(%02x, %08x) (%x)\n", r, v, tgp.ppc);
		break;
	}
}

static inline void mb86233_write_mem_internal_1(uint32_t r, uint32_t v, int bank) {
	uint16_t ea = mb86233_ea_pre_1(r);
	if (bank) {
		ea = (uint16_t) (ea + 0x200);
	}
	MB86233_DATA_WRITE(ea, v);
	mb86233_ea_post_1(r);
}

static inline void mb86233_write_mem_io_1(uint32_t r, uint32_t v) {
	uint16_t const ea = mb86233_ea_pre_1(r);
	MB86233_IO_WRITE(ea, v);
	mb86233_ea_post_1(r);
}

// Runs instructions until icount (the cycles to run, which the machine adds to) is used up.
static void mb86233Run(void) {
	while (tgp.icount > 0) {
		tgp.ppc = tgp.pc;
#ifdef MB86233_HOOK
		MB86233_HOOK();
#endif
		uint32_t const opcode = MB86233_FETCH(tgp.pc);
		tgp.pc++;
		switch ((opcode >> 26) & 0x3f) {
		case 0x00: {  // lab
			uint32_t const r1 = opcode & 0x1ff;
			uint32_t const r2 = (opcode >> 9) & 0x1ff;
			uint32_t const alu = (opcode >> 21) & 0x1f;
			uint32_t const op = (opcode >> 18) & 0x7;
			mb86233_alu_pre(alu);
			switch (op) {
			case 0:
			case 1: {  // lab mem, mem (e)
				uint32_t const v1 = MB86233_DATA_READ(mb86233_ea_pre_0(r1));
				if (tgp.stall) goto do_stall;
				uint32_t const v2 = MB86233_IO_READ(mb86233_ea_pre_1(r2));
				if (tgp.stall) goto do_stall;
				mb86233_ea_post_0(r1);
				mb86233_ea_post_1(r2);
				tgp.a = v1;
				tgp.b = v2;
				break;
			}
			case 3: {  // lab mem, mem + 0x200
				uint32_t const v1 = MB86233_DATA_READ(mb86233_ea_pre_0(r1));
				if (tgp.stall) goto do_stall;
				uint32_t const v2 = MB86233_DATA_READ((uint16_t) (mb86233_ea_pre_1(r2) + 0x200));
				if (tgp.stall) goto do_stall;
				mb86233_ea_post_0(r1);
				mb86233_ea_post_1(r2);
				tgp.a = v1;
				tgp.b = v2;
				break;
			}
			case 4: {  // lab mem + 0x200, mem
				uint32_t const v1 = MB86233_DATA_READ((uint16_t) (mb86233_ea_pre_0(r1) + 0x200));
				if (tgp.stall) goto do_stall;
				uint32_t const v2 = MB86233_DATA_READ(mb86233_ea_pre_1(r2));
				if (tgp.stall) goto do_stall;
				mb86233_ea_post_0(r1);
				mb86233_ea_post_1(r2);
				tgp.a = v1;
				tgp.b = v2;
				break;
			}
			default:
				MB86233_LOG("unhandled lab subop %x (%x)\n", op, tgp.ppc);
				break;
			}
			mb86233_alu_post_1(alu);
			mb86233_alu_post_2(alu);
			break;
		}

		case 0x07: {  // ld / mov
			uint32_t const r1 = opcode & 0x1ff;
			uint32_t const r2 = (opcode >> 9) & 0x1ff;
			uint32_t const alu = (opcode >> 21) & 0x1f;
			uint32_t const op = (opcode >> 18) & 0x7;
			mb86233_alu_pre(alu);
			switch (op) {
			case 0:
			case 1: {  // mov mem, mem (e)
				uint32_t const v = MB86233_DATA_READ(mb86233_ea_pre_0(r1));
				if (tgp.stall) goto do_stall;
				mb86233_ea_post_0(r1);
				mb86233_alu_post_1(alu);
				mb86233_write_mem_io_1(r2, v);
				break;
			}
			case 2: {  // mov mem (e), mem
				uint32_t const v = MB86233_IO_READ(mb86233_ea_pre_0(r1));
				if (tgp.stall) goto do_stall;
				mb86233_ea_post_0(r1);
				mb86233_alu_post_1(alu);
				mb86233_write_mem_internal_1(r2, v, 0);
				break;
			}
			case 3: {  // mov mem, mem + 0x200
				uint32_t const v = MB86233_DATA_READ(mb86233_ea_pre_0(r1));
				if (tgp.stall) goto do_stall;
				mb86233_ea_post_0(r1);
				mb86233_alu_post_1(alu);
				mb86233_write_mem_internal_1(r2, v, 1);
				break;
			}
			case 4: {  // mov mem + 0x200, mem
				uint32_t const v = MB86233_DATA_READ((uint16_t) (mb86233_ea_pre_0(r1) + 0x200));
				if (tgp.stall) goto do_stall;
				mb86233_ea_post_0(r1);
				mb86233_alu_post_1(alu);
				mb86233_write_mem_internal_1(r2, v, 0);
				break;
			}
			case 5: {  // mov mem (o), mem
				uint32_t const v = MB86233_PROGRAM(mb86233_ea_pre_0(r1));
				if (tgp.stall) goto do_stall;
				mb86233_ea_post_0(r1);
				mb86233_alu_post_1(alu);
				mb86233_write_mem_internal_1(r2, v, 0);
				break;
			}
			case 7:
				switch (r2 >> 6) {
				case 0: {  // mov reg, mem
					uint32_t const v = mb86233_read_reg(r2);
					if (tgp.stall) goto do_stall;
					mb86233_alu_post_1(alu);
					mb86233_write_mem_internal_1(r1, v, 0);
					break;
				}
				case 1: {  // mov reg, mem (e)
					uint32_t const v = mb86233_read_reg(r2);
					if (tgp.stall) goto do_stall;
					mb86233_alu_post_1(alu);
					mb86233_write_mem_io_1(r1, v);
					break;
				}
				case 2: {  // mov mem + 0x200, reg
					uint32_t const v = MB86233_DATA_READ((uint16_t) (mb86233_ea_pre_1(r1) + 0x200));
					if (tgp.stall) goto do_stall;
					mb86233_ea_post_1(r1);
					mb86233_alu_post_1(alu);
					mb86233_write_reg(r2, v);
					break;
				}
				case 3: {  // mov mem, reg
					uint32_t const v = MB86233_DATA_READ(mb86233_ea_pre_1(r1));
					if (tgp.stall) goto do_stall;
					mb86233_ea_post_1(r1);
					mb86233_alu_post_1(alu);
					mb86233_write_reg(r2, v);
					break;
				}
				case 4: {  // mov mem (e), reg
					uint32_t const v = MB86233_IO_READ(mb86233_ea_pre_1(r1));
					if (tgp.stall) goto do_stall;
					mb86233_ea_post_1(r1);
					mb86233_alu_post_1(alu);
					mb86233_write_reg(r2, v);
					break;
				}
				case 5: {  // mov mem (o), reg
					uint32_t const v = MB86233_PROGRAM(mb86233_ea_pre_0(r1));
					if (tgp.stall) goto do_stall;
					mb86233_ea_post_0(r1);
					mb86233_alu_post_1(alu);
					mb86233_write_reg(r2, v);
					break;
				}
				case 6: {  // mov reg, reg
					uint32_t const v = mb86233_read_reg(r1);
					if (tgp.stall) goto do_stall;
					mb86233_alu_post_1(alu);
					mb86233_write_reg(r2, v);
					break;
				}
				default:
					mb86233_alu_post_1(alu);
					MB86233_LOG("unhandled ld/mov subop 7/%x (%x)\n", r2 >> 6, tgp.ppc);
					break;
				}
				break;
			default:
				mb86233_alu_post_1(alu);
				MB86233_LOG("unhandled ld/mov subop %x (%x)\n", op, tgp.ppc);
				break;
			}
			// A floating-point operation's result is written after the transfer.
			mb86233_alu_post_2(alu);
			break;
		}

		case 0x0d: {  // stm/clm
			uint32_t const sub2 = (opcode >> 17) & 7;
			switch (sub2) {
			case 5:  // stmh: bit 0 floating point, bits 1-2 the rounding
				tgp.m = (uint16_t) opcode;
				break;
			default:
				MB86233_LOG("unimplemented opcode 0d/%x (%x)\n", sub2, tgp.ppc);
				break;
			}
			break;
		}

		case 0x0e:  // lipl / lia / lib / lid
			switch ((opcode >> 24) & 0x3) {
			case 0:
				tgp.p = (tgp.p & 0xff000000) | (opcode & 0xffffff);
				break;
			case 1:
				tgp.a = mb86233_sext(opcode, 24);
				break;
			case 2:
				tgp.b = mb86233_sext(opcode, 24);
				break;
			case 3:
				tgp.d = mb86233_sext(opcode, 24);
				break;
			}
			break;

		case 0x0f: {  // rep/clr0/clr1/set
			uint32_t const alu = (opcode >> 20) & 0x1f;
			uint32_t const sub2 = (opcode >> 17) & 7;
			mb86233_alu_pre(alu);
			switch (sub2) {
			case 0:  // clr0
				if (opcode & 0x0004) tgp.a = 0;
				if (opcode & 0x0008) tgp.b = 0;
				if (opcode & 0x0010) tgp.d = 0;
				break;
			case 1:  // clr1: which flags, unknown
				break;
			case 2: {  // rep
				uint8_t const r = (uint8_t) (opcode & 0x8000 ? mb86233_read_reg(opcode) : opcode);
				if (tgp.stall) goto do_stall;
				tgp.r = r;
				goto rep_start;
			}
			case 3:  // set: which flags, unknown (0800 enables the interrupt)
				break;
			default:
				MB86233_LOG("unimplemented opcode 0f/%x (%x)\n", sub2, tgp.ppc);
				break;
			}
			mb86233_alu_post_1(alu);
			break;
		}

		case 0x10: case 0x11: case 0x12: case 0x13: case 0x14: case 0x15: case 0x16: case 0x17:
		case 0x18: case 0x19: case 0x1a: case 0x1b: case 0x1c: case 0x1d: case 0x1e: case 0x1f:  // ldi
			mb86233_write_reg(opcode >> 24, mb86233_sext(opcode, 24));
			break;

		case 0x2f:
		case 0x3f: {  // the branches, conditional or not
			uint32_t const cond = (opcode >> 20) & 0x1f;
			uint32_t const subtype = (opcode >> 17) & 7;
			uint32_t const data = opcode & 0xffff;
			int const invert = (opcode & 0x40000000) != 0;
			int cond_passed = 0;
			switch (cond) {
			case 0x00:  // zrd: d zero
				cond_passed = (tgp.st & MB86233_ZRD) != 0;
				break;
			case 0x01:  // ged: d >= 0
				cond_passed = !(tgp.st & MB86233_SGD);
				break;
			case 0x02:  // led: d <= 0
				cond_passed = (tgp.st & (MB86233_ZRD | MB86233_SGD)) != 0;
				break;
			case 0x0a:  // gpio0
				cond_passed = tgp.gpio[0];
				break;
			case 0x0b:  // gpio1
				cond_passed = tgp.gpio[1];
				break;
			case 0x0c:  // gpio2
				cond_passed = tgp.gpio[2];
				break;
			case 0x10:  // zc0: c0 == 1
				cond_passed = !(tgp.st & MB86233_ZC0);
				break;
			case 0x11:  // zc1: c1 == 1
				cond_passed = !(tgp.st & MB86233_ZC1);
				break;
			case 0x12:  // gpio3
				cond_passed = tgp.gpio[3];
				break;
			case 0x16:  // alw: always
				cond_passed = 1;
				break;
			default:
				MB86233_LOG("unimplemented condition %x (%x)\n", cond, tgp.ppc);
				break;
			}
			if (invert) {
				cond_passed = !cond_passed;
			}
			if (cond_passed) {
				switch (subtype) {
				case 0:  // brif #adr
					tgp.pc = (uint16_t) data;
					break;
				case 1:  // brul
					if (opcode & 0x4000) {  // brul reg
						uint32_t const v = mb86233_read_reg(opcode);
						if (tgp.stall) goto do_stall;
						tgp.pc = (uint16_t) v;
					} else {  // brul adr
						uint32_t const v = MB86233_DATA_READ(mb86233_ea_pre_0(opcode));
						if (tgp.stall) goto do_stall;
						mb86233_ea_post_0(opcode);
						tgp.pc = (uint16_t) v;
					}
					break;
				case 2:  // bsif #adr
					mb86233_pcs_push();
					tgp.pc = (uint16_t) data;
					break;
				case 3:  // bsul
					if (opcode & 0x4000) {  // bsul reg
						uint32_t const v = mb86233_read_reg(opcode);
						if (tgp.stall) goto do_stall;
						mb86233_pcs_push();
						tgp.pc = (uint16_t) v;
					} else {  // bsul adr
						uint32_t const v = MB86233_DATA_READ(mb86233_ea_pre_0(opcode));
						if (tgp.stall) goto do_stall;
						mb86233_ea_post_0(opcode);
						mb86233_pcs_push();
						tgp.pc = (uint16_t) v;
					}
					break;
				case 5:  // rtif #adr
					mb86233_pcs_pop();
					break;
				case 6: {  // ldif adr, rn
					uint32_t const v = MB86233_DATA_READ(mb86233_ea_pre_0(opcode));
					if (tgp.stall) goto do_stall;
					mb86233_ea_post_0(opcode);
					mb86233_write_reg(opcode >> 9, v);
					break;
				}
				default:
					MB86233_LOG("unimplemented branch subtype %x (%x)\n", subtype, tgp.ppc);
					break;
				}
			}
			// A branch on a counter counts it down, taken or not.
			if (subtype < 2) {
				switch (cond) {
				case 0x10:
					if (tgp.c0 != 1) {
						tgp.c0--;
						if (tgp.c0 == 1) {
							tgp.st |= MB86233_ZC0;
						}
					}
					break;
				case 0x11:
					if (tgp.c1 != 1) {
						tgp.c1--;
						if (tgp.c1 == 1) {
							tgp.st |= MB86233_ZC1;
						}
					}
					break;
				}
			}
			break;
		}

		default:
			MB86233_LOG("unimplemented opcode type %02x (%x)\n", (opcode >> 26) & 0x3f, tgp.ppc);
			break;
		}

		// A repeat runs the instruction after it r times.
		if (tgp.r != 1) {
			tgp.pc = tgp.ppc;
			tgp.r--;
		}
		goto rep_start;
	do_stall:
		tgp.pc = tgp.ppc;
		tgp.stall = 0;
	rep_start:
		tgp.icount--;
	}
}
