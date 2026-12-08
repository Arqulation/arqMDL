/* Copyright (c) Farfetch'd, R. Belmont
 * Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Ported from MAME 0.289's src/devices/cpu/v60/v60.cpp (BSD-3-Clause, copyright Farfetch'd and
 * R. Belmont); see LICENSES/BSD-3-Clause-MAME.txt. */

// The NEC V60, MAME's (Farfetch'd's and R. Belmont's), in C: this file and the ones it includes
// (am*.inc for the addressing modes, op*.inc for the instructions, optable.inc for the table of first
// bytes) were translated from MAME's v60.cpp and its .hxx files member function by member function, with
// MAME's names kept so that each can be compared with its original. Where NEC's manual and MAME differ,
// the manual is followed, and docs/OPEN-QUESTIONS.md lists each place (so far the overflow flag of the
// signed multiplies and of SHA's left shifts, and shifts by counts past the operand's size).
//
// Before including it, the machine defines:
//   v60                          its struct V60 (an lvalue)
//   V60_READ8(a), V60_READ16(a), V60_READ32(a)            the program bus (little-endian, any alignment)
//   V60_WRITE8(a, v), V60_WRITE16(a, v), V60_WRITE32(a, v)
//   V60_IN8(p), V60_IN16(p), V60_IN32(p)                  the I/O bus
//   V60_OUT8(p, v), V60_OUT16(p, v), V60_OUT32(p, v)
//   V60_IRQ_VECTOR()             the vector an interrupt acknowledge cycle reads (0 to 191; 0x40 is added)
//   V60_FATAL(...)               an instruction or addressing mode MAME doesn't have (printf's arguments).
//                                It must not return: it longjmps back to the machine's loop.
// and may define:
//   V60_FETCH8(a), V60_FETCH16(a), V60_FETCH32(a)        the program read as instructions, where that
//                                                         isn't V60_READ
//   V60_LOG(...)                 what MAME logs (printf's arguments); nothing without it
//   V60_PIR                      the processor's ID register (0x6000, the V60's, without it)
//   V60_HOOK()                   called before each instruction (a trace or a debugger)
//   V60_UB()                     where what MAME does is undefined (tools/v60fuzz.c drops such a test)
//   V60_EXTRA_OPS, V60_OP(op)    a file of instructions to put in the table instead of some (see below)
// and gets v60Power, v60Run, v60SetIrq, v60SetNmi, v60Stall, v60ReadPSW and v60WritePSW.
//
// Timing: every instruction takes 8 clock ticks, MAME's average ("actual cycles / instruction is
// unknown"). The real counts are an open question (docs/OPEN-QUESTIONS.md).
//
// Floating point is done in the host's single precision, which gives the same results on x86-64 and
// AArch64 as long as the compiler doesn't fuse a multiply and an add: this file is built with
// -ffp-contract=off.

#include "v60.h"

#include <assert.h>
#include <math.h>
#include <string.h>

#ifndef V60_FETCH8
#define V60_FETCH8(a) V60_READ8(a)
#define V60_FETCH16(a) V60_READ16(a)
#define V60_FETCH32(a) V60_READ32(a)
#endif
#ifndef V60_LOG
#define V60_LOG(...) ((void) 0)
#endif
#ifndef V60_PIR
#define V60_PIR 0x00006000
#endif
#ifndef V60_UB
#define V60_UB() ((void) 0)
#endif

#define OpRead8(a) V60_FETCH8(a)
#define OpRead16(a) V60_FETCH16(a)
#define OpRead32(a) V60_FETCH32(a)

// MAME's 64-bit accesses (MOVD, and the 64-bit operands of MULUX and DIVX), as two 32-bit ones, low first.
static inline uint64_t V60_READ64(uint32_t a) {
	uint64_t const lo = (uint32_t) V60_READ32(a);
	uint64_t const hi = (uint32_t) V60_READ32(a + 4);
	return lo | hi << 32;
}

static inline void V60_WRITE64(uint32_t a, uint64_t v) {
	V60_WRITE32(a, (uint32_t) v);
	V60_WRITE32(a + 4, (uint32_t) (v >> 32));
}

// MAME's u2f and f2u: a float's bits as a 32-bit word, and back.
static inline float u2f(uint32_t u) {
	float f;
	memcpy(&f, &u, sizeof(f));
	return f;
}

static inline uint32_t f2u(float f) {
	uint32_t u;
	memcpy(&u, &f, sizeof(u));
	return u;
}

// MAME's helpers from its utility headers: a signed and an unsigned 32-by-32-bit multiply with the
// 64-bit product, a byte's bits reversed (bitswap<8> with 0 to 7), and a word's bytes reversed.
static inline int64_t mul_32x32(int32_t a, int32_t b) {
	return (int64_t) a * b;
}

static inline uint64_t mulu_32x32(uint32_t a, uint32_t b) {
	return (uint64_t) a * b;
}

// MAME's div_64x32_rem and divu_64x32_rem (DIVX, DIVUX): a 64-bit dividend over a 32-bit divisor, the
// quotient and remainder cut to 32 bits. MAME divides by zero as it is (the host traps); here a zero
// divisor gives back the dividend's two words, so the operand is left as it was, as DIV.W leaves its
// own (the manual's zero-divide exception isn't emulated, docs/OPEN-QUESTIONS.md).
static inline int32_t div_64x32_rem(int64_t a, int32_t b, int32_t* remainder) {
	// MAME's divide traps where the host's does: by zero, or a quotient past 32 bits.
	if (b == 0 || (b == -1 ? a == INT64_MIN || -a != (int32_t) -a : a / b != (int32_t) (a / b))) {
		V60_UB();
	}
	if (b == 0) {
		*remainder = (int32_t) (uint32_t) ((uint64_t) a >> 32);
		return (int32_t) (uint32_t) a;
	}
	if (b == -1) {
		*remainder = 0;
		return (int32_t) (uint32_t) (0 - (uint64_t) a);
	}
	*remainder = (int32_t) (a % b);
	return (int32_t) (a / b);
}

static inline uint32_t divu_64x32_rem(uint64_t a, uint32_t b, uint32_t* remainder) {
	if (b == 0 || a / b > UINT32_MAX) {
		V60_UB();  // MAME's divide traps here, as the host's does
	}
	if (b == 0) {
		*remainder = (uint32_t) (a >> 32);
		return (uint32_t) a;
	}
	*remainder = (uint32_t) (a % b);
	return (uint32_t) (a / b);
}

static inline uint8_t v60Bitrev8(uint8_t b) {
	b = (uint8_t) ((b & 0xf0) >> 4 | (b & 0x0f) << 4);
	b = (uint8_t) ((b & 0xcc) >> 2 | (b & 0x33) << 2);
	return (uint8_t) ((b & 0xaa) >> 1 | (b & 0x55) << 1);
}

static inline uint32_t swapendian_int32(uint32_t v) {
	return v >> 24 | (v >> 8 & 0xff00) | (v << 8 & 0xff0000) | v << 24;
}

// macros stolen from MAME for flags calc
// note that these types are in x86 naming:
// byte = 8 bit, word = 16 bit, long = 32 bit
// parameter x = result, y = source 1, z = source 2
#define SetOFL_Add(x, y,z)  (_OV = (((x) ^ (y)) & ((x) ^ (z)) & 0x80000000) ? 1: 0)
#define SetOFW_Add(x, y,z)  (_OV = (((x) ^ (y)) & ((x) ^ (z)) & 0x8000) ? 1 : 0)
#define SetOFB_Add(x, y,z)  (_OV = (((x) ^ (y)) & ((x) ^ (z)) & 0x80) ? 1 : 0)
#define SetOFL_Sub(x, y,z)  (_OV = (((z) ^ (y)) & ((z) ^ (x)) & 0x80000000) ? 1 : 0)
#define SetOFW_Sub(x, y,z)  (_OV = (((z) ^ (y)) & ((z) ^ (x)) & 0x8000) ? 1 : 0)
#define SetOFB_Sub(x, y,z)  (_OV = (((z) ^ (y)) & ((z) ^ (x)) & 0x80) ? 1 : 0)
#define SetCFB(x)           {_CY = ((x) & 0x100) ? 1 : 0; }
#define SetCFW(x)           {_CY = ((x) & 0x10000) ? 1 : 0; }
#define SetCFL(x)           {_CY = ((x) & (((uint64_t)1) << 32)) ? 1 : 0; }
#define SetSF(x)            (_S = (x))
#define SetZF(x)            (_Z = (x))
#define SetSZPF_Byte(x)     {_Z = ((uint8_t)(x) == 0);  _S = ((x)&0x80) ? 1 : 0; }
#define SetSZPF_Word(x)     {_Z = ((uint16_t)(x) == 0);  _S = ((x)&0x8000) ? 1 : 0; }
#define SetSZPF_Long(x)     {_Z = ((uint32_t)(x) == 0);  _S = ((x)&0x80000000) ? 1 : 0; }

#define ORB(dst, src)       { (dst) |= (src); _OV = 0; SetSZPF_Byte(dst); }
#define ORW(dst, src)       { (dst) |= (src); _OV = 0; SetSZPF_Word(dst); }
#define ORL(dst, src)       { (dst) |= (src); _OV = 0; SetSZPF_Long(dst); }

#define ANDB(dst, src)      { (dst) &= (src); _OV = 0; SetSZPF_Byte(dst); }
#define ANDW(dst, src)      { (dst) &= (src); _OV = 0; SetSZPF_Word(dst); }
#define ANDL(dst, src)      { (dst) &= (src); _OV = 0; SetSZPF_Long(dst); }

#define XORB(dst, src)      { (dst) ^= (src); _OV = 0; SetSZPF_Byte(dst); }
#define XORW(dst, src)      { (dst) ^= (src); _OV = 0; SetSZPF_Word(dst); }
#define XORL(dst, src)      { (dst) ^= (src); _OV = 0; SetSZPF_Long(dst); }

#define SUBB(dst, src, c)   { unsigned res = (dst) - (src) - (c); SetCFB(res); SetOFB_Sub(res, src, dst); SetSZPF_Byte(res); dst = (uint8_t)res; }
#define SUBW(dst, src, c)   { unsigned res = (dst) - (src) - (c); SetCFW(res); SetOFW_Sub(res, src, dst); SetSZPF_Word(res); dst = (uint16_t)res; }
#define SUBL(dst, src, c)   { uint64_t res = (uint64_t)(dst) - (int64_t)(src) - (c); SetCFL(res); SetOFL_Sub(res, src, dst); SetSZPF_Long(res); dst = (uint32_t)res; }

#define ADDB(dst, src, c)   { unsigned res = (dst) + (src) + (c); SetCFB(res); SetOFB_Add(res, src, dst); SetSZPF_Byte(res); dst = (uint8_t)res; }
#define ADDW(dst, src, c)   { unsigned res = (dst) + (src) + (c); SetCFW(res); SetOFW_Add(res, src, dst); SetSZPF_Word(res); dst = (uint16_t)res; }
#define ADDL(dst, src, c)   { uint64_t res = (uint64_t)(dst) + (uint64_t)(src) + (c); SetCFL(res); SetOFL_Add(res, src, dst); SetSZPF_Long(res); dst = (uint32_t)res; }

#define SETREG8(a, b)       (a) = ((a) & ~0xff) | ((b) & 0xff)
#define SETREG16(a, b)      (a) = ((a) & ~0xffff) | ((b) & 0xffff)

#undef _S
#define _CY     v60.flags.CY
#define _OV     v60.flags.OV
#define _S      v60.flags.S
#define _Z      v60.flags.Z

// Defines of all v60 register...
#define R0      v60.reg[0]
#define R1      v60.reg[1]
#define R2      v60.reg[2]
#define R3      v60.reg[3]
#define R4      v60.reg[4]
#define R5      v60.reg[5]
#define R6      v60.reg[6]
#define R7      v60.reg[7]
#define R8      v60.reg[8]
#define R9      v60.reg[9]
#define R10     v60.reg[10]
#define R11     v60.reg[11]
#define R12     v60.reg[12]
#define R13     v60.reg[13]
#define R14     v60.reg[14]
#define R15     v60.reg[15]
#define R16     v60.reg[16]
#define R17     v60.reg[17]
#define R18     v60.reg[18]
#define R19     v60.reg[19]
#define R20     v60.reg[20]
#define R21     v60.reg[21]
#define R22     v60.reg[22]
#define R23     v60.reg[23]
#define R24     v60.reg[24]
#define R25     v60.reg[25]
#define R26     v60.reg[26]
#define R27     v60.reg[27]
#define R28     v60.reg[28]
#define AP      v60.reg[29]
#define FP      v60.reg[30]
#define SP      v60.reg[31]
#define PC      v60.reg[32]
#define PSW     v60.reg[33]

// Privileged registers
#define ISP     v60.reg[36]
#define L0SP    v60.reg[37]
#define L1SP    v60.reg[38]
#define L2SP    v60.reg[39]
#define L3SP    v60.reg[40]
#define SBR     v60.reg[41]
#define TR      v60.reg[42]
#define SYCW    v60.reg[43]
#define TKCW    v60.reg[44]
#define PIR     v60.reg[45]
//10-14 reserved
#define PSW2    v60.reg[51]
#define ATBR0   v60.reg[52]
#define ATLR0   v60.reg[53]
#define ATBR1   v60.reg[54]
#define ATLR1   v60.reg[55]
#define ATBR2   v60.reg[56]
#define ATLR2   v60.reg[57]
#define ATBR3   v60.reg[58]
#define ATLR3   v60.reg[59]
#define TRMODE  v60.reg[60]
#define ADTR0   v60.reg[61]
#define ADTR1   v60.reg[62]
#define ADTMR0  v60.reg[63]
#define ADTMR1  v60.reg[64]
//29-31 reserved

#define NORMALIZEFLAGS() \
{ \
	_S    = _S  ? 1 : 0; \
	_OV   = _OV ? 1 : 0; \
	_Z    = _Z  ? 1 : 0; \
	_CY   = _CY ? 1 : 0; \
}

typedef uint32_t (*am_func)(void);
typedef uint32_t (*op6_func)(int reg);

static void v60SaveStack(void) {
	if (PSW & 0x10000000)
		ISP = SP;
	else
		v60.reg[37 + ((PSW >> 24) & 3)] = SP;
}

static void v60ReloadStack(void) {
	if (PSW & 0x10000000)
		SP = ISP;
	else
		SP = v60.reg[37 + ((PSW >> 24) & 3)];
}

static uint32_t v60ReadPSW(void) {
	PSW &= 0xfffffff0;
	PSW |= (_Z?1:0) | (_S?2:0) | (_OV?4:0) | (_CY?8:0);
	return PSW;
}

static void v60WritePSW(uint32_t newval) {
	/* determine if we need to save / restore the stacks */
	int updateStack = 0;

	/* if the interrupt state is changing, we definitely need to update */
	if ((newval ^ PSW) & 0x10000000)
		updateStack = 1;

	/* if we are not in interrupt mode and the level is changing, we also must update */
	else if (!(PSW & 0x10000000) && ((newval ^ PSW) & 0x03000000))
		updateStack = 1;

	/* save the previous stack value */
	if (updateStack)
		v60SaveStack();

	/* set the new value and update the flags */
	PSW = newval;
	_Z =  (uint8_t)(PSW & 1);
	_S =  (uint8_t)(PSW & 2);
	_OV = (uint8_t)(PSW & 4);
	_CY = (uint8_t)(PSW & 8);

	/* fetch the new stack value */
	if (updateStack)
		v60ReloadStack();
}

static uint32_t v60_update_psw_for_exception(int is_interrupt, int target_level) {
	uint32_t oldPSW = v60ReadPSW();
	uint32_t newPSW = oldPSW;

	// Change to interrupt context
	newPSW &= ~(3 << 24);  // PSW.EL = 0
	newPSW |= target_level << 24; // set target level
	newPSW &= ~(1 << 18);  // PSW.IE = 0
	newPSW &= ~(1 << 16);  // PSW.TE = 0
	newPSW &= ~(1 << 27);  // PSW.TP = 0
	newPSW &= ~(1 << 17);  // PSW.AE = 0
	newPSW &= ~(1 << 29);  // PSW.EM = 0
	if (is_interrupt)
		newPSW |=  (1 << 28);// PSW.IS = 1
	newPSW |=  (1u << 31);  // PSW.ASA = 1

	v60WritePSW(newPSW);

	return oldPSW;
}

#define GETINTVECT(nint)                    V60_READ32((SBR & ~0xfff) + (nint) * 4)
#define EXCEPTION_CODE_AND_SIZE(code, size) (((code) << 16) | (size))

// Every function and table, declared before any is defined (C needs them first; MAME's class had them).
#include "v60-decl.inc"

// Addressing mode decoding functions
#include "am.inc"

// Opcode functions
#include "op12.inc"
#include "op2.inc"
#include "op3.inc"
#include "op4.inc"
#include "op5.inc"
#include "op6.inc"
#include "op7a.inc"

static uint32_t opUNHANDLED(void) {
	V60_FATAL("Unhandled OpCode found : %02x at %08x\n", OpRead16(PC), PC);
	return 0;
}

// The instructions where the port and MAME 0.285 differ by design (docs/OPEN-QUESTIONS.md) can be
// replaced, by the name V60_OP gives them, with what V60_EXTRA_OPS (a file) defines: tools/v60fuzz.c has
// MAME's, to tell those differences from the others.
#ifdef V60_EXTRA_OPS
#include V60_EXTRA_OPS
#endif
#ifndef V60_OP
#define V60_OP(op) op
#endif

// Opcode jump table
#include "optable.inc"

// ---- What the machine calls

// The processor as a reset leaves it (MAME's device_start and device_reset): it starts at 0xfffffff0.
static void v60Power(void) {
	memset(&v60, 0, sizeof(v60));
	PIR   = V60_PIR;
	PSW   = 0x10000000;
	PC    = 0xfffffff0;
	SBR   = 0x00000000;
	SYCW  = 0x00000070;
	TKCW  = 0x0000e000;
	PSW2  = 0x0000f002;
	_CY   = 0;
	_OV   = 0;
	_S    = 0;
	_Z    = 0;
}

static void v60_do_irq(int vector) {
	uint32_t oldPSW = v60_update_psw_for_exception(1, 0);

	// Push PC and PSW onto the stack
	SP-=4;
	V60_WRITE32(SP, oldPSW);
	SP-=4;
	V60_WRITE32(SP, PC);

	// Jump to vector for user interrupt
	PC = GETINTVECT(vector);
}

static void v60_try_irq(void) {
	if(v60.irq_line == V60_LINE_CLEAR)
		return;
	if((PSW & (1 << 18)) != 0) {
		int vector;
		if(v60.irq_line != V60_LINE_ASSERT)
			v60.irq_line = V60_LINE_CLEAR;

		vector = V60_IRQ_VECTOR();

		v60_do_irq(vector + 0x40);
	}
}

// The maskable interrupt line: V60_LINE_CLEAR, V60_LINE_ASSERT or V60_LINE_HOLD.
static void v60SetIrq(int state) {
	v60.irq_line = (uint8_t) state;
	v60_try_irq();
}

// The non-maskable interrupt, taken as the line rises.
static void v60SetNmi(bool asserted) {
	if (asserted) {
		if (v60.nmi_line == V60_LINE_CLEAR) {
			v60.nmi_line = V60_LINE_ASSERT;
			v60_do_irq(2);
		}
	} else {
		v60.nmi_line = V60_LINE_CLEAR;
	}
}

// The machine's I/O port wasn't ready: the IN instruction that read it is tried again.
static void v60Stall(void) {
	v60.stall_io = 1;
}

// Runs clock ticks (and what's left over from the last run), an instruction at a time.
static void v60Run(int32_t ticks) {
	v60.icount += ticks;
	if (v60.irq_line != V60_LINE_CLEAR)
		v60_try_irq();

	while (v60.icount > 0)
	{
		uint32_t inc;
#ifdef V60_HOOK
		V60_HOOK();
#endif
		v60.PPC = PC;
		v60.icount -= 8;  /* fix me -- this is just an average */
		inc = s_OpCodeTable[OpRead8(PC)]();
		PC += inc;
		if (v60.irq_line != V60_LINE_CLEAR)
			v60_try_irq();
	}
}
