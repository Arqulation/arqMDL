/* Copyright (c) Farfetch'd, R. Belmont
 * Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Ported from MAME 0.289's src/devices/cpu/i960/i960.cpp (BSD-3-Clause, copyright Farfetch'd and
 * R. Belmont); see LICENSES/BSD-3-Clause-MAME.txt. */

// The 80960KB, MAME's, in C, member function by member function with MAME's names kept (with i960_ in
// front) so that each can be compared with its original.
//
// What MAME does and doesn't do, in short: the four interrupt lines in the "normal" mode only, through
// the interrupt control register's vectors and the pending-interrupt table in memory; four register sets
// cached on board for calls (MAME's choice of four); no faults (an instruction that would raise one does
// what MAME's does, or stops the machine where MAME's would stop); no supervisor calls; floating point in
// the host's double precision rather than the chip's 80-bit extended. Interrupts are taken only as a run
// begins (i960Run), as MAME's are at the start of each of its time slices. Its own word accesses
// (instruction fetches, calls' frames, the interrupt table) drop the address's low two bits, as MAME's
// bus does; loads and stores not aligned are split into bytes, as MAME's are. Where MAME's reads or
// writes past its registers (a pair of registers from g15, which the manual leaves undefined), this one
// reads 0 and writes nothing. In seven places it follows Intel's 80960KB Programmer's Reference Manual
// rather than MAME (docs/OPEN-QUESTIONS.md).
//
// Before including it, the machine defines:
//   i960                          its struct I960 (an lvalue)
//   I960_FETCH(a)                 an instruction word (a word-aligned address)
//   I960_READ8(a), I960_READ16(a), I960_READ32(a)            its bus, at addresses aligned to the size
//   I960_WRITE8(a, v), I960_WRITE16(a, v), I960_WRITE32(a, v)
//   I960_BURST(a)                 whether a load or store of several words at a goes on to the next word
//                                 for each (MAME's BURST flag), or puts them all at a (a FIFO)
//   I960_FATAL(...)               an instruction MAME doesn't have, or one MAME's would stop the machine
//                                 on (printf's arguments); it must not return to the instruction
// and may define:
//   I960_LOG(...)                 what MAME logs (printf's arguments); nothing without it
//   I960_HOOK()                   called before each instruction (a trace or a debugger)
//   I960_IRQ_ACK(line)            an interrupt line's request taken in (queued or pending)
//   I960_UB()                     where MAME's C is undefined: it reads or writes past its registers
//                                 (this one reads 0 and writes nothing), or copies registers onto
//                                 themselves with memcpy. For tools/i960fuzz.c
// and gets i960Reset, i960Run, i960SetInput and i960Stall. An access the machine can't make yet (a full
// or empty FIFO) calls i960Stall from within it: the instruction then has no effect and is run again (a
// load or store of several words goes on from the word that stalled).
//
// Floating point is done in the host's double precision, which gives the same results on x86-64 and
// AArch64 as long as the compiler doesn't fuse a multiply and an add (-ffp-contract=off); a conversion to
// an integer of a value out of its range (or NaN) gives the lowest integer on both, as MAME does on x86-64.
// The transcendental instructions (sinr, logr and the rest) are the C library's, which another library
// may round differently in the last bit.

#include "i960.h"

#include <math.h>
#include <string.h>

#ifndef I960_LOG
#define I960_LOG(...) ((void) 0)
#endif
#ifndef I960_HOOK
#define I960_HOOK() ((void) 0)
#endif
#ifndef I960_IRQ_ACK
#define I960_IRQ_ACK(line) ((void) 0)
#endif
#ifndef I960_UB
#define I960_UB() ((void) 0)
#endif
// The instruction switch is compiled into i960Run's loop, its one hot caller, rather than called for each
// instruction (a call, its frame and its stack check): faster, the same results.
#if defined(__GNUC__)
#define I960_INLINE inline __attribute__((always_inline))
#else
#define I960_INLINE inline
#endif

static inline float i960_u2f(uint32_t v) {
	float f;
	memcpy(&f, &v, sizeof(f));
	return f;
}

static inline uint32_t i960_f2u(float f) {
	uint32_t v;
	memcpy(&v, &f, sizeof(v));
	return v;
}

static inline double i960_u2d(uint64_t v) {
	double d;
	memcpy(&d, &v, sizeof(d));
	return d;
}

static inline uint64_t i960_d2u(double d) {
	uint64_t v;
	memcpy(&v, &d, sizeof(v));
	return v;
}

// A conversion to an integer as x86-64's (MAME's host): out of range or NaN gives the lowest integer.
static inline int32_t i960_toInt32(double d) {
	return d > -2147483649.0 && d < 2147483648.0 ? (int32_t) d : INT32_MIN;
}

static inline int64_t i960_toInt64(double d) {
	return d >= -9223372036854775808.0 && d < 9223372036854775808.0 ? (int64_t) d : INT64_MIN;
}

static inline uint32_t i960_sext(uint32_t v, int bits) {
	return (uint32_t) ((int32_t) (v << (32 - bits)) >> (32 - bits));
}

static inline uint32_t i960_rotl(uint32_t v, unsigned n) {
	n &= 31;
	return n ? v << n | v >> (32 - n) : v;
}

// ---- The bus

static inline uint32_t i960_read_dword_unaligned(uint32_t address) {
	if (address & 3) {
		return (uint32_t) I960_READ8(address) | (uint32_t) I960_READ8(address + 1) << 8 |
			(uint32_t) I960_READ8(address + 2) << 16 | (uint32_t) I960_READ8(address + 3) << 24;
	}
	return I960_READ32(address);
}

static inline uint16_t i960_read_word_unaligned(uint32_t address) {
	if (address & 1) {
		return (uint16_t) (I960_READ8(address) | I960_READ8(address + 1) << 8);
	}
	return I960_READ16(address);
}

static inline void i960_write_dword_unaligned(uint32_t address, uint32_t data) {
	if (address & 3) {
		I960_WRITE8(address, data & 0xff);
		I960_WRITE8(address + 1, (data >> 8) & 0xff);
		I960_WRITE8(address + 2, (data >> 16) & 0xff);
		I960_WRITE8(address + 3, (data >> 24) & 0xff);
	} else {
		I960_WRITE32(address, data);
	}
}

static inline void i960_write_word_unaligned(uint32_t address, uint16_t data) {
	if (address & 1) {
		I960_WRITE8(address, data & 0xff);
		I960_WRITE8(address + 1, (data >> 8) & 0xff);
	} else {
		I960_WRITE16(address, data);
	}
}

// MAME's own word accesses (not its unaligned ones), instruction words among them: at the word, the
// address's low two bits dropped, as MAME's bus does them.
static inline uint32_t i960_read_dword(uint32_t address) {
	return I960_READ32(address & ~3u);
}

static inline void i960_write_dword(uint32_t address, uint32_t data) {
	I960_WRITE32(address & ~3u, data);
}

static inline uint32_t i960_fetch(uint32_t address) {
	return I960_FETCH(address & ~3u);
}

static inline void i960Stall(void) {
	i960.stalled = true;
	i960.IP = i960.PIP;
}

static void i960_check_pending_irqs(void);

static void i960_send_iac(uint32_t adr) {
	uint32_t iac[4];
	iac[0] = i960_read_dword(adr);
	iac[1] = i960_read_dword(adr + 4);
	iac[2] = i960_read_dword(adr + 8);
	iac[3] = i960_read_dword(adr + 12);

	switch (iac[0] >> 24) {
	case 0x40:  // generate irq
		I960_LOG("I960: %x: IAC %08x %08x %08x %08x (generate IRQ)\n", i960.PIP, iac[0], iac[1], iac[2], iac[3]);
		break;
	case 0x41:  // test for pending interrupts
		I960_LOG("I960: %x: IAC %08x %08x %08x %08x (test for pending interrupts)\n", i960.PIP, iac[0], iac[1], iac[2], iac[3]);
		i960_check_pending_irqs();
		break;
	case 0x80:  // store SAT & PRCB in memory
		i960_write_dword(iac[1], i960.SAT);
		i960_write_dword(iac[1] + 4, i960.PRCB);
		break;
	case 0x89:  // invalidate internal instruction cache (not emulated)
		I960_LOG("I960: %x: IAC %08x %08x %08x %08x (invalidate internal instruction cache)\n", i960.PIP, iac[0], iac[1], iac[2], iac[3]);
		break;
	case 0x8f:  // enable/disable breakpoints (not emulated)
		I960_LOG("I960: %x: IAC %08x %08x %08x %08x (enable/disable breakpoints)\n", i960.PIP, iac[0], iac[1], iac[2], iac[3]);
		break;
	case 0x91:  // stop processor
		I960_LOG("I960: %x: IAC %08x %08x %08x %08x (stop processor)\n", i960.PIP, iac[0], iac[1], iac[2], iac[3]);
		break;
	case 0x92:  // continue initialization
		I960_LOG("I960: %x: IAC %08x %08x %08x %08x (continue initialization)\n", i960.PIP, iac[0], iac[1], iac[2], iac[3]);
		break;
	case 0x93:  // reinit
		i960.SAT = iac[1];
		i960.PRCB = iac[2];
		i960.IP = iac[3];
		i960.intTable = i960_read_dword(i960.PRCB + 20);
		i960.intStack = i960_read_dword(i960.PRCB + 24);
		break;
	default:
		I960_FATAL("I960: %x: IAC %08x %08x %08x %08x\n", i960.PIP, iac[0], iac[1], iac[2], iac[3]);
	}
}

// ---- Operands

static uint32_t i960_get_ea(uint32_t opcode) {
	int abase = (opcode >> 14) & 0x1f;
	if (!(opcode & 0x00001000)) {  // MEMA
		uint32_t offset = opcode & 0x1fff;
		if (!(opcode & 0x2000)) {
			return offset;
		}
		return i960.r[abase] + offset;
	}
	// MEMB
	int index = opcode & 0x1f;
	int scale = (opcode >> 7) & 0x7;
	int mode = (opcode >> 10) & 0xf;
	uint32_t ret;

	switch (mode) {
	case 0x4:
		return i960.r[abase];

	case 0x5:  // the address of the next instruction plus the offset word
		ret = i960_fetch(i960.IP);
		i960.IP += 4;
		ret += i960.IP;
		return ret;

	case 0x7:
		return i960.r[abase] + (i960.r[index] << scale);

	case 0xc:
		ret = i960_fetch(i960.IP);
		i960.IP += 4;
		return ret;

	case 0xd:
		ret = i960_fetch(i960.IP) + i960.r[abase];
		i960.IP += 4;
		return ret;

	case 0xe:
		ret = i960_fetch(i960.IP) + (i960.r[index] << scale);
		i960.IP += 4;
		return ret;

	case 0xf:
		ret = i960_fetch(i960.IP) + i960.r[abase] + (i960.r[index] << scale);
		i960.IP += 4;
		return ret;

	default:
		I960_FATAL("I960: %x: unhandled MEMB mode %x\n", i960.PIP, mode);
		return 0;
	}
}

static inline uint32_t i960_get_1_ri(uint32_t opcode) {
	if (!(opcode & 0x00000800)) {
		return i960.r[opcode & 0x1f];
	}
	return opcode & 0x1f;
}

static inline uint32_t i960_get_2_ri(uint32_t opcode) {
	if (!(opcode & 0x00001000)) {
		return i960.r[(opcode >> 14) & 0x1f];
	}
	return (opcode >> 14) & 0x1f;
}

static inline uint64_t i960_get_2_ri64(uint32_t opcode) {
	if (!(opcode & 0x00001000)) {
		uint32_t const reg = (opcode >> 14) & 0x1f;
		if (reg == 0x1f) {
			I960_UB();
		}
		return i960.r[reg] | (uint64_t) (reg < 0x1f ? i960.r[reg + 1] : 0) << 32;
	}
	return (opcode >> 14) & 0x1f;
}

static inline void i960_set_ri(uint32_t opcode, uint32_t val) {
	if (!(opcode & 0x00002000)) {
		i960.r[(opcode >> 19) & 0x1f] = val;
	} else {
		I960_FATAL("I960: %x: set_ri on literal?\n", i960.PIP);
	}
}

static inline void i960_set_ri2(uint32_t opcode, uint32_t val, uint32_t val2) {
	if (!(opcode & 0x00002000)) {
		uint32_t const reg = (opcode >> 19) & 0x1f;
		i960.r[reg] = val;
		if (reg < 0x1f) {
			i960.r[reg + 1] = val2;
		} else {
			I960_UB();
		}
	} else {
		I960_FATAL("I960: %x: set_ri2 on literal?\n", i960.PIP);
	}
}

static inline void i960_set_ri64(uint32_t opcode, uint64_t val) {
	if (!(opcode & 0x00002000)) {
		uint32_t const reg = (opcode >> 19) & 0x1f;
		i960.r[reg] = (uint32_t) val;
		if (reg < 0x1f) {
			i960.r[reg + 1] = (uint32_t) (val >> 32);
		} else {
			I960_UB();
		}
	} else {
		I960_FATAL("I960: %x: set_ri64 on literal?\n", i960.PIP);
	}
}

// A floating-point literal: fp0 to fp3, +1.0 (0x16) or +0.0.
static inline double i960_fliteral(int idx) {
	if (idx < 4) {
		return i960.fp[idx];
	}
	return idx == 0x16 ? 1.0 : 0.0;
}

static inline double i960_get_1_rif(uint32_t opcode) {
	if (!(opcode & 0x00000800)) {
		return i960_u2f(i960.r[opcode & 0x1f]);
	}
	return i960_fliteral(opcode & 0x1f);
}

static inline double i960_get_2_rif(uint32_t opcode) {
	if (!(opcode & 0x00001000)) {
		return i960_u2f(i960.r[(opcode >> 14) & 0x1f]);
	}
	return i960_fliteral((opcode >> 14) & 0x1f);
}

static inline void i960_set_rif(uint32_t opcode, double val) {
	if (!(opcode & 0x00002000)) {
		i960.r[(opcode >> 19) & 0x1f] = i960_f2u((float) val);
	} else if (!(opcode & 0x00e00000)) {
		i960.fp[(opcode >> 19) & 3] = val;
	} else {
		I960_FATAL("I960: %x: set_rif on literal?\n", i960.PIP);
	}
}

static inline double i960_get_1_rifl(uint32_t opcode) {
	if (!(opcode & 0x00000800)) {
		uint64_t v = i960.r[opcode & 0x1e];
		v |= (uint64_t) i960.r[(opcode & 0x1e) + 1] << 32;
		return i960_u2d(v);
	}
	return i960_fliteral(opcode & 0x1f);
}

static inline double i960_get_2_rifl(uint32_t opcode) {
	if (!(opcode & 0x00001000)) {
		uint64_t v = i960.r[(opcode >> 14) & 0x1e];
		v |= (uint64_t) i960.r[((opcode >> 14) & 0x1e) + 1] << 32;
		return i960_u2d(v);
	}
	return i960_fliteral((opcode >> 14) & 0x1f);
}

static inline void i960_set_rifl(uint32_t opcode, double val) {
	if (!(opcode & 0x00002000)) {
		uint64_t v = i960_d2u(val);
		i960.r[(opcode >> 19) & 0x1e] = (uint32_t) v;
		i960.r[((opcode >> 19) & 0x1e) + 1] = (uint32_t) (v >> 32);
	} else if (!(opcode & 0x00e00000)) {
		i960.fp[(opcode >> 19) & 3] = val;
	} else {
		I960_FATAL("I960: %x: set_rifl on literal?\n", i960.PIP);
	}
}

static inline uint32_t i960_get_1_ci(uint32_t opcode) {
	if (!(opcode & 0x00002000)) {
		return i960.r[(opcode >> 19) & 0x1f];
	}
	return (opcode >> 19) & 0x1f;
}

static inline uint32_t i960_get_2_ci(uint32_t opcode) {
	return i960.r[(opcode >> 14) & 0x1f];
}

static inline uint32_t i960_get_disp(uint32_t opcode) {
	return i960_sext(opcode, 24) - 4;
}

static inline uint32_t i960_get_disp_s(uint32_t opcode) {
	return i960_sext(opcode, 13) - 4;
}

// ---- Conditions

static inline void i960_cmp_s(int32_t v1, int32_t v2) {
	i960.AC &= ~7u;
	if (v1 < v2) {
		i960.AC |= 4;
	} else if (v1 == v2) {
		i960.AC |= 2;
	} else {
		i960.AC |= 1;
	}
}

static inline void i960_cmp_u(uint32_t v1, uint32_t v2) {
	i960.AC &= ~7u;
	if (v1 < v2) {
		i960.AC |= 4;
	} else if (v1 == v2) {
		i960.AC |= 2;
	} else {
		i960.AC |= 1;
	}
}

static inline void i960_concmp_s(int32_t v1, int32_t v2) {
	i960.AC &= ~7u;
	i960.AC |= v1 <= v2 ? 2 : 1;
}

static inline void i960_concmp_u(uint32_t v1, uint32_t v2) {
	i960.AC &= ~7u;
	i960.AC |= v1 <= v2 ? 2 : 1;
}

// Unordered (a NaN) leaves the condition code 0.
static inline void i960_cmp_d(double v1, double v2) {
	i960.AC &= ~7u;
	if (v1 < v2) {
		i960.AC |= 4;
	} else if (v1 == v2) {
		i960.AC |= 2;
	} else if (v1 > v2) {
		i960.AC |= 1;
	}
}

static inline void i960_bxx(uint32_t opcode, unsigned mask) {
	if (i960.AC & mask) {
		i960.IP += i960_get_disp(opcode);
		i960.IP &= ~3u;
	}
}

static inline void i960_fxx(uint32_t opcode, unsigned mask) {
	(void) opcode;
	if (i960.AC & mask) {
		I960_FATAL("Taking the fault on a FAULT insn not yet supported\n");
	}
}

static inline void i960_bxx_s(uint32_t opcode, unsigned mask) {
	if (i960.AC & mask) {
		i960.IP += i960_get_disp_s(opcode);
		i960.IP &= ~3u;
	}
}

static inline void i960_test(uint32_t opcode, unsigned mask) {
	i960.r[(opcode >> 19) & 0x1f] = (i960.AC & mask) ? 1 : 0;
}

// ---- Where the port follows Intel's 80960KB Programmer's Reference Manual rather than MAME
// (docs/OPEN-QUESTIONS.md). Built with I960_EXTRA_OPS (tools/i960fuzz-mame.inc), MAME's own are run in
// their place.

// The carry out of the ordinal sum (MAME's adds in 32 bits, so never sets it).
static void i960_addc(uint32_t opcode) {
	i960.icount -= 2;
	uint32_t const t1 = i960_get_1_ri(opcode);
	uint32_t const t2 = i960_get_2_ri(opcode);
	uint64_t const res = (uint64_t) t2 + t1 + ((i960.AC >> 1) & 1);
	i960_set_ri(opcode, (uint32_t) res);
	i960.AC &= ~3u;  // the carry and the overflow
	i960.AC |= (res >> 32) ? 2 : 0;
	i960.AC |= ((res ^ t1) & (res ^ t2) & 0x80000000) ? 1 : 0;
}

// src2 - src1 - 1 + the carry, the carry the ordinal sum's (src2 + ~src1 + carry): a carry set is no
// borrow, as for the i960's compares. (MAME's subtracts src1 + the carry, a borrow, and never sets it.)
static void i960_subc(uint32_t opcode) {
	i960.icount -= 2;
	uint32_t const t1 = i960_get_1_ri(opcode);
	uint32_t const t2 = i960_get_2_ri(opcode);
	uint64_t const res = (uint64_t) t2 + (uint32_t) ~t1 + ((i960.AC >> 1) & 1);
	i960_set_ri(opcode, (uint32_t) res);
	i960.AC &= ~3u;
	i960.AC |= (res >> 32) ? 2 : 0;
	i960.AC |= ((t2 ^ t1) & (t2 ^ (uint32_t) res) & 0x80000000) ? 1 : 0;
}

// The word moved, and its low byte tested for an ASCII digit: the condition code 000 for one, 010
// otherwise. (MAME's clears the arithmetic controls' upper half as well.)
static void i960_dmovt(uint32_t opcode) {
	i960.icount -= 7;
	uint32_t const t1 = i960_get_1_ri(opcode);
	i960_set_ri(opcode, t1);
	i960.AC &= ~7u;
	if ((t1 & 0xff) < 0x30 || (t1 & 0xff) > 0x39) {
		i960.AC |= 2;
	}
}

// A remainder that isn't 0 takes the divisor's sign: the operands' signs differ (MAME's tests the sign of
// their product, which wraps).
static void i960_modi(uint32_t opcode) {
	i960.icount -= 37;
	int32_t const src1 = (int32_t) i960_get_1_ri(opcode);
	int32_t const src2 = (int32_t) i960_get_2_ri(opcode);
	if (!src1 || (src1 == -1 && src2 == INT32_MIN)) {
		I960_FATAL("I960: %x: modi by %d\n", i960.PIP, src1);  // MAME's host would trap
		return;
	}
	int32_t dst = src2 % src1;
	if (dst != 0 && (src2 < 0) != (src1 < 0)) {
		dst += src1;
	}
	i960_set_ri(opcode, (uint32_t) dst);
}

// A constraint-range fault if the condition code is 000, as for the other fault-ifs: not emulated (MAME's
// branches instead).
static void i960_faultno(uint32_t opcode) {
	(void) opcode;
	i960.icount--;
	if (!(i960.AC & 7)) {
		I960_FATAL("Taking the fault on a FAULT insn not yet supported\n");
	}
}

// To an integer by the rounding mode: to the nearest, ties to even (MAME's rounds them away from 0), down,
// up, toward 0.
static double i960_round_to_int(double val) {
	switch ((i960.AC >> 30) & 3) {
	case 0:
		return nearbyint(val);  // (the host's rounding mode is its default, to the nearest even)
	case 1:
		return floor(val);
	case 2:
		return ceil(val);
	default:
		return trunc(val);
	}
}

// The process controls as an interrupt is taken: the priority the interrupt's, the state interrupted,
// the mode supervisor, trace enable and trace-fault pending clear (and the resume flag, which isn't
// emulated). MAME's leaves the priority that was there, the interrupt's or'd into it, and the trace
// enable.
static uint32_t i960_interrupt_pc(uint32_t pc, int lvl) {
	pc &= ~0x001f1f01u;
	return pc | (uint32_t) lvl << 16 | 0x2002;
}

#ifdef I960_EXTRA_OPS
#include I960_EXTRA_OPS
#endif
#ifndef I960_OP
#define I960_OP(op) op
#endif

// ---- Interrupts, calls and returns

static void i960_do_call(uint32_t adr, int type, uint32_t stack);

static void i960_take_interrupt(int vector, int lvl) {
	uint32_t int_tab = i960.intTable;  // the interrupt table
	uint32_t int_SP = i960.intStack;   // the interrupt stack
	uint32_t SP;
	uint32_t IRQV = i960_read_dword(int_tab + 36 + (uint32_t) (vector - 8) * 4);

	// A nested interrupt keeps the stack it's on.
	SP = (i960.PC & 0x2000) ? i960.r[I960_SP] : int_SP;
	SP = (SP + 63) & ~63u;
	SP += 64;  // padding, so that saving the processor's state doesn't go below the frame

	i960_do_call(IRQV, 7, SP);

	// the processor's state and the vector
	i960_write_dword(i960.r[I960_FP] - 16, i960.PC);
	i960_write_dword(i960.r[I960_FP] - 12, i960.AC);
	i960_write_dword(i960.r[I960_FP] - 8, (uint32_t) (vector - 8));

	i960.PC = I960_OP(i960_interrupt_pc)(i960.PC, lvl);
}

static void i960_check_immediate_irqs(void) {
	int cpu_pri = (i960.PC >> 16) & 0x1f;
	if (i960.immediateIrq && (cpu_pri < i960.immediatePri || i960.immediatePri == 31)) {
		i960_take_interrupt(i960.immediateVector, i960.immediatePri);
		i960.immediateIrq = 0;
	}
}

static void i960_check_pending_irqs(void) {
	static const uint32_t lvlmask[4] = {0x000000ff, 0x0000ff00, 0x00ff0000, 0xff000000};
	uint32_t int_tab = i960.intTable;  // the interrupt table
	int cpu_pri = (i960.PC >> 16) & 0x1f;
	uint32_t pending_pri = i960_read_dword(int_tab);  // the pending priorities
	int take = -1;

	for (int lvl = 31; lvl >= 0; lvl--) {
		if ((pending_pri & (1u << lvl)) && (cpu_pri < lvl || lvl == 31)) {
			// the word holding this level's vectors
			uint32_t word = (uint32_t) ((lvl / 4) * 4) + 4;
			int wordl = (lvl % 4) * 8;
			int wordh = (wordl + 8) - 1;
			uint32_t vword = i960_read_dword(int_tab + word);

			// the first vector found for this level
			for (int irq = wordh; irq >= wordl; irq--) {
				if (vword & (1u << irq)) {
					vword &= ~(1u << irq);
					i960_write_dword(int_tab + word, vword);
					take = irq;
					break;
				}
			}

			// none: an error, recovered from by clearing the level
			if (take == -1) {
				I960_LOG("i960: ERROR! no vector found for pending level %d\n", lvl);
				pending_pri &= ~(1u << lvl);
				i960_write_dword(int_tab, pending_pri);
				return;
			}

			// no more vectors waiting at this level: its bit cleared
			if (!(vword & lvlmask[lvl % 4])) {
				pending_pri &= ~(1u << lvl);
				i960_write_dword(int_tab, pending_pri);
			}

			take += (lvl / 4) * 32;
			i960_take_interrupt(take, lvl);
			return;
		}
	}
}

static void i960_do_call(uint32_t adr, int type, uint32_t stack) {
	// call and callx take 9 cycles to begin with
	i960.icount -= 9;

	i960.r[I960_RIP] = i960.IP;

	if (i960.rcachePos >= I960_RCACHE_SIZE) {
		// no register set left on board: the current one goes to its frame
		uint32_t FP = i960.r[I960_FP] & ~0x3fu;
		for (int i = 0; i < 16; i++) {
			i960_write_dword(FP + (uint32_t) i * 4, i960.r[i]);
		}
	} else {
		memcpy(i960.rcache[i960.rcachePos], i960.r, 0x10 * sizeof(uint32_t));
		i960.rcacheFrameAddr[i960.rcachePos] = i960.r[I960_FP] & ~0x3fu;
	}
	i960.rcachePos++;

	i960.IP = adr;
	i960.r[I960_PFP] = i960.r[I960_FP] & ~7u;
	i960.r[I960_PFP] |= (uint32_t) type;

	if (type == 7) {
		// an interrupt: the stack it was given (nested interrupts)
		i960.r[I960_SP] = stack;
	}

	i960.r[I960_FP] = (i960.r[I960_SP] + 63) & ~63u;
	i960.r[I960_SP] = i960.r[I960_FP] + 64;
}

static void i960_do_ret_0(void) {
	i960.r[I960_FP] = i960.r[I960_PFP] & ~0x3fu;

	i960.rcachePos--;

	// Out of the cache, or (after a flushreg) at 0 coming in: the registers from memory.
	if (i960.rcachePos >= I960_RCACHE_SIZE || i960.rcachePos < 0) {
		for (int i = 0; i < 0x10; i++) {
			i960.r[i] = i960_read_dword(i960.r[I960_FP] + 4 * (uint32_t) i);
		}
		if (i960.rcachePos < 0) {
			i960.rcachePos = 0;
		}
	} else {
		memcpy(i960.r, i960.rcache[i960.rcachePos], 0x10 * sizeof(uint32_t));
	}

	i960.IP = i960.r[I960_RIP];
}

static void i960_do_ret(void) {
	uint32_t x, y;
	i960.icount -= 7;
	switch (i960.r[I960_PFP] & 7) {
	case 0:
		i960_do_ret_0();
		break;

	case 7:
		x = i960_read_dword(i960.r[I960_FP] - 16);
		y = i960_read_dword(i960.r[I960_FP] - 12);
		i960_do_ret_0();
		i960.AC = y;
		i960.PC = x;  // (MAME: "test supervisor")
		// another interrupt, now that this one is done
		i960_check_pending_irqs();
		break;

	default:
		I960_FATAL("I960: %x: Unsupported return mode %d\n", i960.PIP, i960.r[I960_PFP] & 7);
	}
}

// A load or store of several words that stalled: where it got to (Model 2's FIFO reads with ldl, ldt
// and ldq).
static void i960_burst_stall_save(uint32_t t1, uint32_t t2, int index, int size, bool iswriteop) {
	i960.stallState.t1 = t1;
	i960.stallState.t2 = t2;
	i960.stallState.index = index;
	i960.stallState.size = size;
	i960.stallState.isWriteOp = iswriteop;
	i960.stallState.burstMode = true;
}

// It goes on.
static void i960_execute_burst_stall_op(uint32_t opcode) {
	// the operand's address again, for the instruction pointer to step over its displacement word
	(void) i960_get_ea(opcode);

	for (int i = i960.stallState.index; i < i960.stallState.size; i++) {
		i960.icount--;
		if (i960.stallState.isWriteOp) {
			i960_write_dword_unaligned(i960.stallState.t1, i960.r[(i960.stallState.t2 + (uint32_t) i) & 0x1f]);
		} else {
			i960.r[(i960.stallState.t2 + (uint32_t) i) & 0x1f] = i960_read_dword_unaligned(i960.stallState.t1);
		}
		// stalled again: tried again later from this word
		if (i960.stalled) {
			i960.stallState.index = i;
			return;
		}
	}

	i960.stallState.burstMode = false;
	i960_check_immediate_irqs();
}

// ---- The instructions

// movl, movt and movq: n registers from src (as MAME's, not aligned) to dst, as if read before any is
// written (MAME's memcpy, where they overlap, is undefined). Past g15, MAME's reads beyond its
// registers: 0 here.
static inline void i960_move_regs(uint32_t dst, uint32_t src, uint32_t n) {
	uint32_t v[4] = {0, 0, 0, 0};
	if (src != dst && src < dst + n && dst < src + n) {
		I960_UB();  // MAME's memcpy of overlapping registers
	}
	for (uint32_t i = 0; i < n; i++) {
		if (src + i < 0x20) {
			v[i] = i960.r[src + i];
		} else {
			I960_UB();
		}
	}
	memcpy(i960.r + dst, v, n * sizeof(uint32_t));
}

// A load of n words into the registers from t2 (ldl, ldt, ldq) and a store of them (stl, stt, stq).
static inline void i960_load_n(uint32_t opcode, uint32_t regmask, int n) {
	uint32_t t1 = i960_get_ea(opcode);
	uint32_t t2 = (opcode >> 19) & regmask;
	for (int i = 0; i < n; i++) {
		bool const burst = I960_BURST(t1);
		uint32_t const v = i960_read_dword_unaligned(t1);
		if (i960.stalled) {
			i960_burst_stall_save(t1, t2, i, n, false);
			return;
		}
		i960.r[t2 + (uint32_t) i] = v;
		if (burst) {
			t1 += 4;
		}
	}
}

static inline void i960_store_n(uint32_t opcode, uint32_t regmask, int n) {
	uint32_t t1 = i960_get_ea(opcode);
	uint32_t t2 = (opcode >> 19) & regmask;
	for (int i = 0; i < n; i++) {
		bool const burst = I960_BURST(t1);
		i960_write_dword_unaligned(t1, i960.r[t2 + (uint32_t) i]);
		if (i960.stalled) {
			i960_burst_stall_save(t1, t2, i, n, true);
			return;
		}
		if (burst) {
			t1 += 4;
		}
	}
}

#define I960_UNHANDLED(group) I960_FATAL("I960: %x: Unhandled " group ".%x\n", i960.PIP, (opcode >> 7) & 0xf)

static I960_INLINE void i960_execute_op(uint32_t opcode) {
	uint32_t t1, t2;
	double t1f, t2f;

	switch (opcode >> 24) {
	case 0x08:  // b
		i960.icount--;
		i960.IP += i960_get_disp(opcode);
		break;

	case 0x09:  // call
		i960_do_call(i960.IP + i960_get_disp(opcode), 0, i960.r[I960_SP]);
		break;

	case 0x0a:  // ret
		i960_do_ret();
		break;

	case 0x0b:  // bal
		i960.icount -= 5;
		i960.r[0x1e] = i960.IP;
		i960.IP += i960_get_disp(opcode);
		break;

	case 0x10:  // bno
		i960.icount--;
		if (!(i960.AC & 7)) {
			i960.IP += i960_get_disp(opcode);
		}
		break;

	case 0x11: i960.icount--; i960_bxx(opcode, 1); break;  // bg
	case 0x12: i960.icount--; i960_bxx(opcode, 2); break;  // be
	case 0x13: i960.icount--; i960_bxx(opcode, 3); break;  // bge
	case 0x14: i960.icount--; i960_bxx(opcode, 4); break;  // bl
	case 0x15: i960.icount--; i960_bxx(opcode, 5); break;  // bne
	case 0x16: i960.icount--; i960_bxx(opcode, 6); break;  // ble
	case 0x17: i960.icount--; i960_bxx(opcode, 7); break;  // bo

	case 0x18:  // faultno
		I960_OP(i960_faultno)(opcode);
		break;

	case 0x19: i960.icount--; i960_fxx(opcode, 1); break;  // faultg
	case 0x1a: i960.icount--; i960_fxx(opcode, 2); break;  // faulte
	case 0x1b: i960.icount--; i960_fxx(opcode, 3); break;  // faultge
	case 0x1c: i960.icount--; i960_fxx(opcode, 4); break;  // faultl
	case 0x1d: i960.icount--; i960_fxx(opcode, 5); break;  // faultne
	case 0x1e: i960.icount--; i960_fxx(opcode, 6); break;  // faultle
	case 0x1f: i960.icount--; i960_fxx(opcode, 7); break;  // faulto

	case 0x20:  // testno
		i960.icount--;
		i960.r[(opcode >> 19) & 0x1f] = !(i960.AC & 7) ? 1 : 0;
		break;

	case 0x21: i960.icount--; i960_test(opcode, 1); break;  // testg
	case 0x22: i960.icount--; i960_test(opcode, 2); break;  // teste
	case 0x23: i960.icount--; i960_test(opcode, 3); break;  // testge
	case 0x24: i960.icount--; i960_test(opcode, 4); break;  // testl
	case 0x25: i960.icount--; i960_test(opcode, 5); break;  // testne
	case 0x26: i960.icount--; i960_test(opcode, 6); break;  // testle
	case 0x27: i960.icount--; i960_test(opcode, 7); break;  // testo

	case 0x30:  // bbc
		i960.icount -= 4;
		t1 = i960_get_1_ci(opcode) & 0x1f;
		t2 = i960_get_2_ci(opcode);
		if (!(t2 & (1u << t1))) {
			i960.AC = (i960.AC & ~7u) | 2;
			i960.IP += i960_get_disp_s(opcode);
		} else {
			i960.AC &= ~7u;
		}
		break;

	case 0x31: case 0x32: case 0x33: case 0x34: case 0x35: case 0x36:  // cmpobg, e, ge, l, ne, le
		i960.icount -= 4;
		t1 = i960_get_1_ci(opcode);
		t2 = i960_get_2_ci(opcode);
		i960_cmp_u(t1, t2);
		i960_bxx_s(opcode, (opcode >> 24) & 7);
		break;

	case 0x37:  // bbs
		i960.icount -= 4;
		t1 = i960_get_1_ci(opcode) & 0x1f;
		t2 = i960_get_2_ci(opcode);
		if (t2 & (1u << t1)) {
			i960.AC = (i960.AC & ~7u) | 2;
			i960.IP += i960_get_disp_s(opcode);
		} else {
			i960.AC &= ~7u;
		}
		break;

	case 0x39: case 0x3a: case 0x3b: case 0x3c: case 0x3d: case 0x3e:  // cmpibg, e, ge, l, ne, le
		i960.icount -= 4;
		t1 = i960_get_1_ci(opcode);
		t2 = i960_get_2_ci(opcode);
		i960_cmp_s((int32_t) t1, (int32_t) t2);
		i960_bxx_s(opcode, (opcode >> 24) & 7);
		break;

	case 0x58:
		switch ((opcode >> 7) & 0xf) {
		case 0x0:  // notbit
			i960.icount -= 2;
			t1 = i960_get_1_ri(opcode);
			t2 = i960_get_2_ri(opcode);
			i960_set_ri(opcode, t2 ^ (1u << (t1 & 31)));
			break;
		case 0x1:  // and
			i960.icount--;
			t1 = i960_get_1_ri(opcode);
			t2 = i960_get_2_ri(opcode);
			i960_set_ri(opcode, t2 & t1);
			break;
		case 0x2:  // andnot
			i960.icount--;
			t1 = i960_get_1_ri(opcode);
			t2 = i960_get_2_ri(opcode);
			i960_set_ri(opcode, t2 & ~t1);
			break;
		case 0x3:  // setbit
			i960.icount -= 2;
			t1 = i960_get_1_ri(opcode);
			t2 = i960_get_2_ri(opcode);
			i960_set_ri(opcode, t2 | (1u << (t1 & 31)));
			break;
		case 0x4:  // notand
			i960.icount--;
			t1 = i960_get_1_ri(opcode);
			t2 = i960_get_2_ri(opcode);
			i960_set_ri(opcode, (~t2) & t1);
			break;
		case 0x6:  // xor
			i960.icount--;
			t1 = i960_get_1_ri(opcode);
			t2 = i960_get_2_ri(opcode);
			i960_set_ri(opcode, t2 ^ t1);
			break;
		case 0x7:  // or
			i960.icount--;
			t1 = i960_get_1_ri(opcode);
			t2 = i960_get_2_ri(opcode);
			i960_set_ri(opcode, t2 | t1);
			break;
		case 0x8:  // nor
			i960.icount--;
			t1 = i960_get_1_ri(opcode);
			t2 = i960_get_2_ri(opcode);
			i960_set_ri(opcode, (~t2) & (~t1));
			break;
		case 0x9:  // xnor
			i960.icount--;
			t1 = i960_get_1_ri(opcode);
			t2 = i960_get_2_ri(opcode);
			i960_set_ri(opcode, ~(t2 ^ t1));
			break;
		case 0xa:  // not
			i960.icount--;
			t1 = i960_get_1_ri(opcode);
			i960_set_ri(opcode, ~t1);
			break;
		case 0xb:  // ornot
			i960.icount--;
			t1 = i960_get_1_ri(opcode);
			t2 = i960_get_2_ri(opcode);
			i960_set_ri(opcode, t2 | ~t1);
			break;
		case 0xc:  // clrbit
			i960.icount -= 2;
			t1 = i960_get_1_ri(opcode);
			t2 = i960_get_2_ri(opcode);
			i960_set_ri(opcode, t2 & ~(1u << (t1 & 31)));
			break;
		case 0xd:  // notor
			i960.icount--;
			t1 = i960_get_1_ri(opcode);
			t2 = i960_get_2_ri(opcode);
			i960_set_ri(opcode, (~t2) | t1);
			break;
		case 0xe:  // nand
			i960.icount -= 2;
			t1 = i960_get_1_ri(opcode);
			t2 = i960_get_2_ri(opcode);
			i960_set_ri(opcode, ~t2 | ~t1);
			break;
		case 0xf:  // alterbit
			i960.icount -= 2;
			t1 = i960_get_1_ri(opcode);
			t2 = i960_get_2_ri(opcode);
			if (i960.AC & 2) {
				i960_set_ri(opcode, t2 | (1u << (t1 & 31)));
			} else {
				i960_set_ri(opcode, t2 & ~(1u << (t1 & 31)));
			}
			break;
		default:
			I960_UNHANDLED("58");
		}
		break;

	case 0x59:
		switch ((opcode >> 7) & 0xf) {
		case 0x0:  // addo
		case 0x1:  // addi (MAME: no overflow)
			i960.icount--;
			t1 = i960_get_1_ri(opcode);
			t2 = i960_get_2_ri(opcode);
			i960_set_ri(opcode, t2 + t1);
			break;
		case 0x2:  // subo
		case 0x3:  // subi (MAME: no overflow)
			i960.icount--;
			t1 = i960_get_1_ri(opcode);
			t2 = i960_get_2_ri(opcode);
			i960_set_ri(opcode, t2 - t1);
			break;
		case 0x8:  // shro
			i960.icount--;
			t1 = i960_get_1_ri(opcode);
			t2 = i960_get_2_ri(opcode);
			i960_set_ri(opcode, t1 >= 32 ? 0 : t2 >> t1);
			break;
		case 0xa:  // shrdi
			i960.icount--;
			t1 = i960_get_1_ri(opcode);
			t2 = i960_get_2_ri(opcode);
			if (t1 >= 32) {
				i960_set_ri(opcode, 0);
			} else if ((int32_t) t2 < 0) {
				if (t2 & ((1u << t1) - 1)) {
					i960_set_ri(opcode, (uint32_t) (((int32_t) t2 >> t1) + 1));
				} else {
					i960_set_ri(opcode, (uint32_t) ((int32_t) t2 >> t1));
				}
			} else {
				i960_set_ri(opcode, t2 >> t1);
			}
			break;
		case 0xb:  // shri
			i960.icount--;
			t1 = i960_get_1_ri(opcode);
			t2 = i960_get_2_ri(opcode);
			if (t1 >= 32) {
				i960_set_ri(opcode, (int32_t) t2 < 0 ? 0xffffffffu : 0);
			} else {
				i960_set_ri(opcode, (uint32_t) ((int32_t) t2 >> t1));
			}
			break;
		case 0xc:  // shlo
			i960.icount--;
			t1 = i960_get_1_ri(opcode);
			t2 = i960_get_2_ri(opcode);
			i960_set_ri(opcode, t1 >= 32 ? 0 : t2 << t1);
			break;
		case 0xd:  // rotate
			i960.icount--;
			t1 = i960_get_1_ri(opcode) & 0x1f;
			t2 = i960_get_2_ri(opcode);
			i960_set_ri(opcode, i960_rotl(t2, t1));
			break;
		case 0xe:  // shli (MAME: no overflow; later models keep the sign)
			i960.icount--;
			t1 = i960_get_1_ri(opcode);
			t2 = i960_get_2_ri(opcode);
			i960_set_ri(opcode, t1 >= 32 ? 0 : t2 << t1);
			break;
		default:
			I960_UNHANDLED("59");
		}
		break;

	case 0x5a:
		switch ((opcode >> 7) & 0xf) {
		case 0x0:  // cmpo
			i960.icount--;
			t1 = i960_get_1_ri(opcode);
			t2 = i960_get_2_ri(opcode);
			i960_cmp_u(t1, t2);
			break;
		case 0x1:  // cmpi
			i960.icount--;
			t1 = i960_get_1_ri(opcode);
			t2 = i960_get_2_ri(opcode);
			i960_cmp_s((int32_t) t1, (int32_t) t2);
			break;
		case 0x2:  // concmpo
			i960.icount--;
			if (!(i960.AC & 0x4)) {
				t1 = i960_get_1_ri(opcode);
				t2 = i960_get_2_ri(opcode);
				i960_concmp_u(t1, t2);
			}
			break;
		case 0x3:  // concmpi
			i960.icount--;
			if (!(i960.AC & 0x4)) {
				t1 = i960_get_1_ri(opcode);
				t2 = i960_get_2_ri(opcode);
				i960_concmp_s((int32_t) t1, (int32_t) t2);
			}
			break;
		case 0x4:  // cmpinco
			i960.icount -= 2;
			t1 = i960_get_1_ri(opcode);
			t2 = i960_get_2_ri(opcode);
			i960_cmp_u(t1, t2);
			i960_set_ri(opcode, t2 + 1);
			break;
		case 0x5:  // cmpinci
			i960.icount -= 2;
			t1 = i960_get_1_ri(opcode);
			t2 = i960_get_2_ri(opcode);
			i960_cmp_s((int32_t) t1, (int32_t) t2);
			i960_set_ri(opcode, t2 + 1);
			break;
		case 0x6:  // cmpdeco
			i960.icount -= 2;
			t1 = i960_get_1_ri(opcode);
			t2 = i960_get_2_ri(opcode);
			i960_cmp_u(t1, t2);
			i960_set_ri(opcode, t2 - 1);
			break;
		case 0x7:  // cmpdeci
			i960.icount -= 2;
			t1 = i960_get_1_ri(opcode);
			t2 = i960_get_2_ri(opcode);
			i960_cmp_s((int32_t) t1, (int32_t) t2);
			i960_set_ri(opcode, t2 - 1);
			break;
		case 0xc:  // scanbyte
			i960.icount -= 2;
			i960.AC &= ~7u;
			t1 = i960_get_1_ri(opcode);
			t2 = i960_get_2_ri(opcode);
			if ((t1 & 0xff000000) == (t2 & 0xff000000) || (t1 & 0x00ff0000) == (t2 & 0x00ff0000) ||
				(t1 & 0x0000ff00) == (t2 & 0x0000ff00) || (t1 & 0x000000ff) == (t2 & 0x000000ff)) {
				i960.AC |= 2;
			}
			break;
		case 0xe:  // chkbit
			i960.icount -= 2;
			t1 = i960_get_1_ri(opcode) & 0x1f;
			t2 = i960_get_2_ri(opcode);
			if (t2 & (1u << t1)) {
				i960.AC = (i960.AC & ~7u) | 2;
			} else {
				i960.AC &= ~7u;
			}
			break;
		default:
			I960_UNHANDLED("5a");
		}
		break;

	case 0x5b:
		switch ((opcode >> 7) & 0xf) {
		case 0x0:  // addc
			I960_OP(i960_addc)(opcode);
			break;
		case 0x2:  // subc
			I960_OP(i960_subc)(opcode);
			break;
		default:
			I960_UNHANDLED("5b");
		}
		break;

	case 0x5c:
		if (((opcode >> 7) & 0xf) != 0xc) {
			I960_UNHANDLED("5c");
			break;
		}
		i960.icount -= 2;  // mov
		t1 = i960_get_1_ri(opcode);
		i960_set_ri(opcode, t1);
		break;

	case 0x5d:
		if (((opcode >> 7) & 0xf) != 0xc) {
			I960_UNHANDLED("5d");
			break;
		}
		i960.icount -= 2;  // movl
		t2 = (opcode >> 19) & 0x1e;
		if (opcode & 0x00000800) {  // a literal
			t1 = opcode & 0x1f;
			i960.r[t2] = i960.r[t2 + 1] = t1;
		} else {
			i960_move_regs(t2, opcode & 0x1f, 2);
		}
		break;

	case 0x5e:
		if (((opcode >> 7) & 0xf) != 0xc) {
			I960_UNHANDLED("5e");
			break;
		}
		i960.icount -= 3;  // movt
		t2 = (opcode >> 19) & 0x1c;
		if (opcode & 0x00000800) {
			t1 = opcode & 0x1f;
			i960.r[t2] = i960.r[t2 + 1] = i960.r[t2 + 2] = t1;
		} else {
			i960_move_regs(t2, opcode & 0x1f, 3);
		}
		break;

	case 0x5f:
		if (((opcode >> 7) & 0xf) != 0xc) {
			I960_UNHANDLED("5f");
			break;
		}
		i960.icount -= 4;  // movq
		t2 = (opcode >> 19) & 0x1c;
		if (opcode & 0x00000800) {
			t1 = opcode & 0x1f;
			i960.r[t2] = i960.r[t2 + 1] = i960.r[t2 + 2] = i960.r[t2 + 3] = t1;
		} else {
			i960_move_regs(t2, opcode & 0x1f, 4);
		}
		break;

	case 0x60:
		switch ((opcode >> 7) & 0xf) {
		case 0x0:  // synmov
			i960.icount -= 6;
			t1 = i960_get_1_ri(opcode);
			t2 = i960_get_2_ri(opcode);
			if (t1 == 0xff000004) {  // the interrupt control register
				i960.ICR = i960_read_dword(t2);
			} else {
				i960_write_dword(t1, i960_read_dword(t2));
			}
			i960.AC = (i960.AC & ~7u) | 2;
			break;
		case 0x2:  // synmovq
			i960.icount -= 12;
			t1 = i960_get_1_ri(opcode);
			t2 = i960_get_2_ri(opcode);
			if (t1 == 0xff000010) {
				i960_send_iac(t2);
			} else {
				i960_write_dword(t1, i960_read_dword(t2));
				i960_write_dword(t1 + 4, i960_read_dword(t2 + 4));
				i960_write_dword(t1 + 8, i960_read_dword(t2 + 8));
				i960_write_dword(t1 + 12, i960_read_dword(t2 + 12));
			}
			i960.AC = (i960.AC & ~7u) | 2;
			break;
		default:
			I960_UNHANDLED("60");
		}
		break;

	case 0x64:
		switch ((opcode >> 7) & 0xf) {
		case 0x0:    // spanbit
		case 0x1: {  // scanbit
			uint32_t res = 0xffffffff;
			uint32_t const want = (opcode >> 7) & 1;  // the bit looked for: clear for spanbit
			i960.icount -= 10;
			t1 = i960_get_1_ri(opcode);
			i960.AC &= ~7u;
			for (int i = 31; i >= 0; i--) {
				if (((t1 >> i) & 1) == want) {
					i960.AC |= 2;
					res = (uint32_t) i;
					break;
				}
			}
			i960_set_ri(opcode, res);
			break;
		}
		case 0x4:  // dmovt
			I960_OP(i960_dmovt)(opcode);
			break;
		case 0x5:  // modac
			i960.icount -= 10;
			t1 = i960_get_1_ri(opcode);
			t2 = i960_get_2_ri(opcode);
			i960_set_ri(opcode, i960.AC);
			i960.AC = (i960.AC & ~t1) | (t2 & t1);
			break;
		default:
			I960_UNHANDLED("64");
		}
		break;

	case 0x65:
		if (((opcode >> 7) & 0xf) != 0x5) {
			I960_UNHANDLED("65");
			break;
		}
		i960.icount -= 10;  // modpc
		t1 = i960.PC;
		t2 = i960_get_2_ri(opcode);
		i960.PC = (i960.PC & ~t2) | (i960.r[(opcode >> 19) & 0x1f] & t2);
		i960_set_ri(opcode, t1);
		if (((t1 >> 16) & 0x1f) > ((i960.PC >> 16) & 0x1f)) {
			i960_check_pending_irqs();
		}
		break;

	case 0x66:
		switch ((opcode >> 7) & 0xf) {
		case 0x0:  // calls
			t1 = i960_get_1_ri(opcode);
			t2 = i960_read_dword(i960.SAT + 152);  // the system procedure table
			t2 = i960_read_dword(t2 + 48 + t1 * 4);
			if (t2 & 3) {
				I960_FATAL("I960: system calls that jump into supervisor mode aren't yet supported\n");
				break;
			}
			i960_do_call(t2, 0, i960.r[I960_SP]);
			break;
		case 0xd:  // flushreg
			if (i960.rcachePos > 4) {
				i960.rcachePos = 4;
			}
			for (int f = 0; f < i960.rcachePos; f++) {
				for (uint32_t i = 0; i < 0x10; i++) {
					i960_write_dword(i960.rcacheFrameAddr[f] + i * 4, i960.rcache[f][i]);
				}
			}
			i960.rcachePos = 0;
			break;
		default:
			I960_UNHANDLED("66");
		}
		break;

	case 0x67:
		switch ((opcode >> 7) & 0xf) {
		case 0x0:  // emul
			i960.icount -= 37;
			t1 = i960_get_1_ri(opcode);
			t2 = i960_get_2_ri(opcode);
			i960_set_ri64(opcode, (uint64_t) t1 * t2);
			break;
		case 0x1: {  // ediv
			i960.icount -= 37;
			uint64_t const src1 = i960_get_1_ri(opcode);
			uint64_t const src2 = i960_get_2_ri64(opcode);
			if (!src1) {
				I960_FATAL("I960: %x: ediv by zero\n", i960.PIP);  // MAME's host would trap
				break;
			}
			i960_set_ri2(opcode, (uint32_t) (src2 % src1), (uint32_t) (src2 / src1));
			break;
		}
		case 0x4:  // cvtir
			i960.icount -= 30;
			t1 = i960_get_1_ri(opcode);
			i960_set_rif(opcode, (double) (int32_t) t1);
			break;
		case 0x5:  // cvtilr
			i960.icount -= 30;
			t1 = i960_get_1_ri(opcode);
			i960_set_rifl(opcode, (double) (int32_t) t1);
			break;
		case 0x6:  // scalerl
			i960.icount -= 30;
			t1 = i960_get_1_ri(opcode);
			t2f = i960_get_2_rifl(opcode);
			i960_set_rifl(opcode, t2f * pow(2.0, (double) (int32_t) t1));
			break;
		case 0x7:  // scaler
			i960.icount -= 30;
			t1 = i960_get_1_ri(opcode);
			t2f = i960_get_2_rif(opcode);
			i960_set_rif(opcode, t2f * pow(2.0, (double) (int32_t) t1));
			break;
		default:
			I960_UNHANDLED("67");
		}
		break;

	case 0x68:
		switch ((opcode >> 7) & 0xf) {
		case 0x0:  // atanr
			i960.icount -= 267;
			t1f = i960_get_1_rif(opcode);
			t2f = i960_get_2_rif(opcode);
			i960_set_rif(opcode, atan2(t2f, t1f));
			break;
		case 0x1:  // logepr
			i960.icount -= 400;
			t1f = i960_get_1_rif(opcode);
			t2f = i960_get_2_rif(opcode);
			i960_set_rif(opcode, t2f * log2(t1f + 1.0));
			break;
		case 0x2:  // logr
			i960.icount -= 438;
			t1f = i960_get_1_rif(opcode);
			t2f = i960_get_2_rif(opcode);
			i960_set_rif(opcode, t2f * log2(t1f));
			break;
		case 0x3:  // remr (67 to 75878 cycles, by the operands)
			i960.icount -= 67;
			t1f = i960_get_1_rif(opcode);
			t2f = i960_get_2_rif(opcode);
			i960_set_rif(opcode, fmod(t2f, t1f));
			break;
		case 0x5:  // cmpr
			i960.icount -= 10;
			t1f = i960_get_1_rif(opcode);
			t2f = i960_get_2_rif(opcode);
			i960_cmp_d(t1f, t2f);
			break;
		case 0x8:  // sqrtr
			i960.icount -= 104;
			t1f = i960_get_1_rif(opcode);
			i960_set_rif(opcode, sqrt(t1f));
			break;
		case 0x9:  // expr
			i960.icount -= 334;
			t1f = i960_get_1_rif(opcode);
			i960_set_rif(opcode, pow(2.0, t1f) - 1.0);
			break;
		case 0xa:  // logbnr
			i960.icount -= 37;
			t1f = i960_get_1_rif(opcode);
			i960_set_rif(opcode, logb(t1f));
			break;
		case 0xb:  // roundr
			i960.icount -= 69;
			t1f = i960_get_1_rif(opcode);
			i960_set_rif(opcode, I960_OP(i960_round_to_int)(t1f));
			break;
		case 0xc:  // sinr
			i960.icount -= 406;
			t1f = i960_get_1_rif(opcode);
			i960_set_rif(opcode, sin(t1f));
			break;
		case 0xd:  // cosr
			i960.icount -= 406;
			t1f = i960_get_1_rif(opcode);
			i960_set_rif(opcode, cos(t1f));
			break;
		case 0xe:  // tanr
			i960.icount -= 293;
			t1f = i960_get_1_rif(opcode);
			i960_set_rif(opcode, tan(t1f));
			break;
		default:
			I960_UNHANDLED("68");
		}
		break;

	case 0x69:
		switch ((opcode >> 7) & 0xf) {
		case 0x0:  // atanrl
			i960.icount -= 350;
			t1f = i960_get_1_rifl(opcode);
			t2f = i960_get_2_rifl(opcode);
			i960_set_rifl(opcode, atan2(t2f, t1f));
			break;
		case 0x2:  // logrl
			i960.icount -= 438;
			t1f = i960_get_1_rifl(opcode);
			t2f = i960_get_2_rifl(opcode);
			i960_set_rifl(opcode, t2f * log2(t1f));
			break;
		case 0x5:  // cmprl
			i960.icount -= 12;
			t1f = i960_get_1_rifl(opcode);
			t2f = i960_get_2_rifl(opcode);
			i960_cmp_d(t1f, t2f);
			break;
		case 0x8:  // sqrtrl
			i960.icount -= 104;
			t1f = i960_get_1_rifl(opcode);
			i960_set_rifl(opcode, sqrt(t1f));
			break;
		case 0x9:  // exprl
			i960.icount -= 334;
			t1f = i960_get_1_rifl(opcode);
			i960_set_rifl(opcode, pow(2.0, t1f) - 1.0);
			break;
		case 0xa:  // logbnrl
			i960.icount -= 37;
			t1f = i960_get_1_rifl(opcode);
			i960_set_rifl(opcode, logb(t1f));
			break;
		case 0xb:  // roundrl
			i960.icount -= 70;
			t1f = i960_get_1_rifl(opcode);
			i960_set_rifl(opcode, I960_OP(i960_round_to_int)(t1f));
			break;
		case 0xc:  // sinrl
			i960.icount -= 441;
			t1f = i960_get_1_rifl(opcode);
			i960_set_rifl(opcode, sin(t1f));
			break;
		case 0xd:  // cosrl
			i960.icount -= 441;
			t1f = i960_get_1_rifl(opcode);
			i960_set_rifl(opcode, cos(t1f));
			break;
		case 0xe:  // tanrl
			i960.icount -= 323;
			t1f = i960_get_1_rifl(opcode);
			i960_set_rifl(opcode, tan(t1f));
			break;
		default:
			I960_UNHANDLED("69");
		}
		break;

	case 0x6c:
		switch ((opcode >> 7) & 0xf) {
		case 0x0:  // cvtri
			i960.icount -= 33;
			t1f = i960_get_1_rif(opcode);
			i960_set_ri(opcode, (uint32_t) i960_toInt32(I960_OP(i960_round_to_int)(t1f)));
			break;
		case 0x1:  // cvtril
			i960.icount -= 35;
			t1f = i960_get_1_rif(opcode);
			i960_set_ri64(opcode, (uint64_t) i960_toInt64(I960_OP(i960_round_to_int)(t1f)));
			break;
		case 0x2:  // cvtzri
			i960.icount -= 43;
			t1f = i960_get_1_rif(opcode);
			i960_set_ri(opcode, (uint32_t) i960_toInt32(t1f));
			break;
		case 0x3:  // cvtzril
			i960.icount -= 44;
			t1f = i960_get_1_rif(opcode);
			i960_set_ri64(opcode, (uint64_t) i960_toInt64(t1f));
			break;
		case 0x9:  // movr
			i960.icount -= 5;
			t1f = i960_get_1_rif(opcode);
			i960_set_rif(opcode, t1f);
			break;
		default:
			I960_UNHANDLED("6c");
		}
		break;

	case 0x6d:
		if (((opcode >> 7) & 0xf) != 0x9) {
			I960_UNHANDLED("6d");
			break;
		}
		i960.icount -= 6;  // movrl
		t1f = i960_get_1_rifl(opcode);
		i960_set_rifl(opcode, t1f);
		break;

	case 0x6e:
		switch ((opcode >> 7) & 0xf) {
		case 0x1: {  // movre
			// Three words, as MAME copies them, one at a time (so that a source the destination overlaps
			// gives the words already copied): a register triple, or a floating-point register's double and
			// the next one's low half; the third word cut to 16 bits.
			uint8_t* src;
			uint8_t* dst;
			bool srcFp = false, dstFp = false;
			i960.icount -= 8;
			if (!(opcode & 0x00000800)) {
				src = (uint8_t*) &i960.r[opcode & 0x1e];
			} else if ((opcode & 0x1f) < 4) {
				src = (uint8_t*) &i960.fp[opcode & 0x1f];
				srcFp = true;
			} else {
				I960_FATAL("I960: %x: movre from a literal\n", i960.PIP);  // MAME's would read through NULL
				break;
			}
			if (!(opcode & 0x00002000)) {
				dst = (uint8_t*) &i960.r[(opcode >> 19) & 0x1e];
			} else if (!(opcode & 0x00e00000)) {
				dst = (uint8_t*) &i960.fp[(opcode >> 19) & 3];
				dstFp = true;
			} else {
				I960_FATAL("I960: %x: movre to a literal\n", i960.PIP);
				break;
			}
			// MAME's third word past its registers (g14 and g15, or fp3)
			uint8_t const* const srcEnd = srcFp ? (uint8_t*) (i960.fp + 4) : (uint8_t*) (i960.r + 0x20);
			uint8_t const* const dstEnd = dstFp ? (uint8_t*) (i960.fp + 4) : (uint8_t*) (i960.r + 0x20);
			for (int k = 0; k < 3; k++) {
				uint32_t w = 0;
				if (src + 4 * k < srcEnd) {
					memcpy(&w, src + 4 * k, 4);
				} else {
					I960_UB();
				}
				if (k == 2) {
					w &= 0xffff;
				}
				if (dst + 4 * k < dstEnd) {
					memcpy(dst + 4 * k, &w, 4);
				} else {
					I960_UB();
				}
			}
			break;
		}
		case 0x2:  // cpysre
			i960.icount -= 8;
			t1f = i960_get_1_rifl(opcode);
			t2f = i960_get_2_rifl(opcode);
			i960_set_rifl(opcode, t2f >= 0.0 ? fabs(t1f) : -fabs(t1f));
			break;
		default:
			I960_UNHANDLED("6e");
		}
		break;

	case 0x70:
		switch ((opcode >> 7) & 0xf) {
		case 0x1:  // mulo
			i960.icount -= 18;
			t1 = i960_get_1_ri(opcode);
			t2 = i960_get_2_ri(opcode);
			i960_set_ri(opcode, t2 * t1);
			break;
		case 0x8:  // remo
			i960.icount -= 37;
			t1 = i960_get_1_ri(opcode);
			t2 = i960_get_2_ri(opcode);
			if (!t1) {
				I960_FATAL("I960: %x: remo by zero\n", i960.PIP);  // MAME's host would trap
				break;
			}
			i960_set_ri(opcode, t2 % t1);
			break;
		case 0xb:  // divo
			i960.icount -= 37;
			t1 = i960_get_1_ri(opcode);
			t2 = i960_get_2_ri(opcode);
			i960_set_ri(opcode, t1 ? t2 / t1 : 0);  // MAME's 0 for a zero divisor
			break;
		default:
			I960_UNHANDLED("70");
		}
		break;

	case 0x74:
		switch ((opcode >> 7) & 0xf) {
		case 0x1:  // muli
			i960.icount -= 18;
			t1 = i960_get_1_ri(opcode);
			t2 = i960_get_2_ri(opcode);
			i960_set_ri(opcode, t2 * t1);
			break;
		case 0x9:  // modi
			I960_OP(i960_modi)(opcode);
			break;
		case 0x8:  // remi
		case 0xb:  // divi
		{
			int32_t const src1 = (int32_t) i960_get_1_ri(opcode);
			int32_t const src2 = (int32_t) i960_get_2_ri(opcode);
			i960.icount -= 37;
			if (!src1 || (src1 == -1 && src2 == INT32_MIN)) {
				I960_FATAL("I960: %x: division by %d\n", i960.PIP, src1);  // MAME's host would trap
				break;
			}
			i960_set_ri(opcode, (uint32_t) (((opcode >> 7) & 0xf) == 0x8 ? src2 % src1 : src2 / src1));
			break;
		}
		default:
			I960_UNHANDLED("74");
		}
		break;

	case 0x78:
		switch ((opcode >> 7) & 0xf) {
		case 0xb:  // divr
			i960.icount -= 35;
			t1f = i960_get_1_rif(opcode);
			t2f = i960_get_2_rif(opcode);
			i960_set_rif(opcode, t2f / t1f);
			break;
		case 0xc:  // mulr
			i960.icount -= 18;
			t1f = i960_get_1_rif(opcode);
			t2f = i960_get_2_rif(opcode);
			i960_set_rif(opcode, t2f * t1f);
			break;
		case 0xd:  // subr
			i960.icount -= 10;
			t1f = i960_get_1_rif(opcode);
			t2f = i960_get_2_rif(opcode);
			i960_set_rif(opcode, t2f - t1f);
			break;
		case 0xf:  // addr
			i960.icount -= 10;
			t1f = i960_get_1_rif(opcode);
			t2f = i960_get_2_rif(opcode);
			i960_set_rif(opcode, t2f + t1f);
			break;
		default:
			I960_UNHANDLED("78");
		}
		break;

	case 0x79:
		switch ((opcode >> 7) & 0xf) {
		case 0xb:  // divrl
			i960.icount -= 77;
			t1f = i960_get_1_rifl(opcode);
			t2f = i960_get_2_rifl(opcode);
			i960_set_rifl(opcode, t2f / t1f);
			break;
		case 0xc:  // mulrl
			i960.icount -= 36;
			t1f = i960_get_1_rifl(opcode);
			t2f = i960_get_2_rifl(opcode);
			i960_set_rifl(opcode, t2f * t1f);
			break;
		case 0xd:  // subrl
			i960.icount -= 13;
			t1f = i960_get_1_rifl(opcode);
			t2f = i960_get_2_rifl(opcode);
			i960_set_rifl(opcode, t2f - t1f);
			break;
		case 0xf:  // addrl
			i960.icount -= 13;
			t1f = i960_get_1_rifl(opcode);
			t2f = i960_get_2_rifl(opcode);
			i960_set_rifl(opcode, t2f + t1f);
			break;
		default:
			I960_UNHANDLED("79");
		}
		break;

	case 0x80: {  // ldob
		i960.icount -= 4;
		uint8_t const v = I960_READ8(i960_get_ea(opcode));
		if (!i960.stalled) {
			i960.r[(opcode >> 19) & 0x1f] = v;
		}
		break;
	}

	case 0x82:  // stob
		i960.icount -= 2;
		t1 = i960_get_ea(opcode);
		I960_WRITE8(t1, (uint8_t) i960.r[(opcode >> 19) & 0x1f]);
		break;

	case 0x84:  // bx
		i960.icount -= 3;
		i960.IP = i960_get_ea(opcode);
		break;

	case 0x85:  // balx
		i960.icount -= 5;
		t1 = i960_get_ea(opcode);
		i960.r[(opcode >> 19) & 0x1f] = i960.IP;
		i960.IP = t1;
		break;

	case 0x86:  // callx
		t1 = i960_get_ea(opcode);
		i960_do_call(t1, 0, i960.r[I960_SP]);
		break;

	case 0x88: {  // ldos
		i960.icount -= 4;
		uint16_t const v = i960_read_word_unaligned(i960_get_ea(opcode));
		if (!i960.stalled) {
			i960.r[(opcode >> 19) & 0x1f] = v;
		}
		break;
	}

	case 0x8a:  // stos
		i960.icount -= 2;
		t1 = i960_get_ea(opcode);
		i960_write_word_unaligned(t1, (uint16_t) i960.r[(opcode >> 19) & 0x1f]);
		break;

	case 0x8c:  // lda
		i960.icount--;
		t1 = i960_get_ea(opcode);
		i960.r[(opcode >> 19) & 0x1f] = t1;
		break;

	case 0x90: {  // ld
		i960.icount -= 4;
		uint32_t const v = i960_read_dword_unaligned(i960_get_ea(opcode));
		if (!i960.stalled) {
			i960.r[(opcode >> 19) & 0x1f] = v;
		}
		break;
	}

	case 0x92:  // st
		i960.icount -= 2;
		t1 = i960_get_ea(opcode);
		i960_write_dword_unaligned(t1, i960.r[(opcode >> 19) & 0x1f]);
		break;

	case 0x98: i960.icount -= 5; i960_load_n(opcode, 0x1e, 2); break;   // ldl
	case 0x9a: i960.icount -= 3; i960_store_n(opcode, 0x1e, 2); break;  // stl
	case 0xa0: i960.icount -= 6; i960_load_n(opcode, 0x1c, 3); break;   // ldt
	case 0xa2: i960.icount -= 4; i960_store_n(opcode, 0x1c, 3); break;  // stt
	case 0xb0: i960.icount -= 7; i960_load_n(opcode, 0x1c, 4); break;   // ldq
	case 0xb2: i960.icount -= 5; i960_store_n(opcode, 0x1c, 4); break;  // stq

	case 0xc0: {  // ldib
		i960.icount -= 4;
		int8_t const v = (int8_t) I960_READ8(i960_get_ea(opcode));
		if (!i960.stalled) {
			i960.r[(opcode >> 19) & 0x1f] = (uint32_t) (int32_t) v;
		}
		break;
	}

	case 0xc2:  // stib
		i960.icount -= 2;
		t1 = i960_get_ea(opcode);
		I960_WRITE8(t1, (uint8_t) i960.r[(opcode >> 19) & 0x1f]);
		break;

	case 0xc8: {  // ldis
		i960.icount -= 4;
		int16_t const v = (int16_t) i960_read_word_unaligned(i960_get_ea(opcode));
		if (!i960.stalled) {
			i960.r[(opcode >> 19) & 0x1f] = (uint32_t) (int32_t) v;
		}
		break;
	}

	case 0xca:  // stis
		i960.icount -= 2;
		t1 = i960_get_ea(opcode);
		i960_write_word_unaligned(t1, (uint16_t) i960.r[(opcode >> 19) & 0x1f]);
		break;

	default:
		I960_FATAL("I960: %x: Unhandled %02x\n", i960.PIP, opcode >> 24);
	}
}

#undef I960_UNHANDLED

// ---- Running

// Runs for the cycles given (and on to the end of the instruction that crosses them): what's left of
// them (0 or less).
// The start of a run: its cycles, and an interrupt that is waiting.
static void i960RunStart(int32_t cycles) {
	i960.icount += cycles;
	// interrupts wait while a load or store of several words is stalled
	if (!i960.stallState.burstMode) {
		i960_check_immediate_irqs();
	}
}

// One instruction, as the run loop runs it.
static I960_INLINE void i960Step(void) {
	i960.PIP = i960.IP;
	I960_HOOK();
	uint32_t const opcode = i960_fetch(i960.IP);
	i960.IP += 4;
	i960.stalled = false;
	if (i960.stallState.burstMode) {
		i960_execute_burst_stall_op(opcode);
	} else {
		i960_execute_op(opcode);
	}
}

static int32_t i960Run(int32_t cycles) {
	i960RunStart(cycles);
	while (i960.icount > 0) {
		i960Step();
	}
	return i960.icount;
}

// An interrupt line's level. The four lines in the "normal" mode only, each with its vector in the
// interrupt control register (as both Sega and Namco used them).
static void i960SetInput(int irqline, int state) {
	if (i960.irqLineState[irqline] == state) {
		return;
	}
	i960.irqLineState[irqline] = (int8_t) state;

	uint32_t const int_tab = i960.intTable;  // the interrupt table
	int const cpu_pri = (i960.PC >> 16) & 0x1f;
	int const vector = (i960.ICR >> (8 * irqline)) & 0xff;

	if (!vector) {
		I960_LOG("i960: interrupt line %d in IAC mode, unsupported!\n", irqline);
		return;
	}

	int const priority = vector / 8;

	if (state) {
		if ((cpu_pri < priority || priority == 31) && i960.immediateIrq == 0) {
			// taken as soon as the processor runs
			i960.immediateIrq = 1;
			i960.immediateVector = vector;
			i960.immediatePri = priority;
		} else {
			// pending, in the table: its priority, then its vector's bit
			uint32_t pend = i960_read_dword(int_tab);
			pend |= 1u << priority;
			i960_write_dword(int_tab, pend);
			uint32_t const word = (uint32_t) ((vector / 32) * 4) + 4;
			pend = i960_read_dword(int_tab + word);
			pend |= 1u << (vector % 32);
			i960_write_dword(int_tab + word, pend);
		}
		I960_IRQ_ACK(irqline);
	}
}

// Power-on and reset: the chip reads its system address table, its processor control block and its
// first instruction's address from the start of memory.
static void i960Reset(void) {
	memset(&i960, 0, sizeof(i960));
	i960.SAT = i960_read_dword(0);
	i960.PRCB = i960_read_dword(4);
	i960.IP = i960_read_dword(12);
	i960.PC = 0x001f2002;
	i960.AC = 0;
	i960.ICR = 0xff000000;
	i960.intTable = i960_read_dword(i960.PRCB + 20);
	i960.intStack = i960_read_dword(i960.PRCB + 24);
	i960.r[I960_FP] = i960.intStack;
	i960.r[I960_SP] = i960.r[I960_FP] + 64;
}
