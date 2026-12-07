/* Copyright (c) 2026 Magnominus
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The V60's tests: short programs, hand-assembled from NEC's uPD70616 Programmer's Reference Manual
// (its instruction formats in section 6 and appendix B, its addressing-mode encodings in appendix C,
// its opcode map in appendix A), each checked against what the manual says the instruction does:
// the result, the condition codes (PSW bits 0 to 3: Z, S, OV, CY) and where the program counter goes.
//
// The processor runs on a 1 MB RAM mirrored over the whole address space (so the reset address,
// 0xfffffff0, is at 0xffff0) and a 16-port I/O space. Each instruction takes 8 clock ticks, so
// v60Run(8 * n) runs exactly n of them.

#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "v60.h"

static struct V60 v60;

enum { RAM_SIZE = 1 << 20 };
static uint8_t ram[RAM_SIZE];

static uint8_t rd8(uint32_t a) {
	return ram[a & (RAM_SIZE - 1)];
}

static uint16_t rd16(uint32_t a) {
	return (uint16_t) (rd8(a) | rd8(a + 1) << 8);
}

static uint32_t rd32(uint32_t a) {
	return (uint32_t) rd16(a) | (uint32_t) rd16(a + 2) << 16;
}

static void wr8(uint32_t a, uint8_t v) {
	ram[a & (RAM_SIZE - 1)] = v;
}

static void wr16(uint32_t a, uint16_t v) {
	wr8(a, (uint8_t) v);
	wr8(a + 1, (uint8_t) (v >> 8));
}

static void wr32(uint32_t a, uint32_t v) {
	wr16(a, (uint16_t) v);
	wr16(a + 2, (uint16_t) (v >> 16));
}

// From v60.inc, which comes after the bus it calls.
static void v60Stall(void);

// The I/O space: 16 word ports, and how many times the next read is to stall.
static uint32_t ports[16];
static int stalls;

static uint32_t ioIn(uint32_t port) {
	if (stalls) {
		stalls--;
		v60Stall();
		return 0;
	}
	return ports[port & 15];
}

static void ioOut(uint32_t port, uint32_t value) {
	ports[port & 15] = value;
}

static int irqVector;
static jmp_buf fatalJump;
static char fatalText[200];

#define V60_READ8(a) rd8(a)
#define V60_READ16(a) rd16(a)
#define V60_READ32(a) rd32(a)
#define V60_WRITE8(a, v) wr8((a), (uint8_t) (v))
#define V60_WRITE16(a, v) wr16((a), (uint16_t) (v))
#define V60_WRITE32(a, v) wr32((a), (uint32_t) (v))
#define V60_IN8(p) ((uint8_t) ioIn(p))
#define V60_IN16(p) ((uint16_t) ioIn(p))
#define V60_IN32(p) ioIn(p)
#define V60_OUT8(p, v) ioOut((p), (uint8_t) (v))
#define V60_OUT16(p, v) ioOut((p), (uint16_t) (v))
#define V60_OUT32(p, v) ioOut((p), (uint32_t) (v))
#define V60_IRQ_VECTOR() irqVector
#define V60_FATAL(...) (snprintf(fatalText, sizeof(fatalText), __VA_ARGS__), longjmp(fatalJump, 1))

#include "v60.inc"

// ---- The harness

static int checks, failures;

#define CHECK(cond, ...) \
	do { \
		checks++; \
		if (!(cond)) { \
			failures++; \
			printf("FAIL %s:%d: ", __func__, __LINE__); \
			printf(__VA_ARGS__); \
			printf("\n"); \
		} \
	} while (0)

enum { FZ = 1, FS = 2, FOV = 4, FCY = 8 };

static uint32_t asmAt;

// A fresh processor and RAM, with the program counter at pc and the stack at 0x80000.
static void begin(uint32_t pc) {
	memset(ram, 0, sizeof(ram));
	memset(ports, 0, sizeof(ports));
	stalls = 0;
	irqVector = 0;
	v60Power();
	PC = pc;
	SP = 0x80000;
	asmAt = pc;
}

static void emitBytes(const uint8_t* bytes, size_t count) {
	for (size_t i = 0; i < count; i++)
		wr8(asmAt++, bytes[i]);
}

// Assembles bytes at asmAt, and a little-endian word.
#define ASM(...) \
	do { \
		const uint8_t asmBytes[] = {__VA_ARGS__}; \
		emitBytes(asmBytes, sizeof(asmBytes)); \
	} while (0)
#define W32(v) (uint8_t) (v), (uint8_t) ((v) >> 8), (uint8_t) ((v) >> 16), (uint8_t) ((uint32_t) (v) >> 24)

// Runs n instructions; false if one stopped at V60_FATAL.
static bool step(int n) {
	if (setjmp(fatalJump))
		return false;
	v60.icount = 0;
	v60Run(8 * n);
	return true;
}

static uint32_t flags(void) {
	return v60ReadPSW() & 15;
}

static void setFlags(uint32_t f) {
	v60WritePSW((v60ReadPSW() & ~15u) | f);
}

// The register-to-register form of a Format I instruction, "op Rs, Rd": the second byte is
// [0 m d reg] with d = 0 (reg is the source) and m = 1, and the mod byte 011 Rd is register mode.
#define REGREG(op, rs, rd) (op), 0x40 | (rs), 0x60 | (rd)

// ---- Tests

// Reset (section 8): the processor starts at 0xfffffff0 on the interrupt stack (PSW.IS set) at level 0.
static void testReset(void) {
	begin(0);
	v60Power();
	CHECK(PC == 0xfffffff0, "PC %08x", PC);
	CHECK(v60ReadPSW() == 0x10000000, "PSW %08x", v60ReadPSW());
	CHECK(PIR == 0x6000, "PIR %08x", PIR);
	// JMP /0x1000 (Format III, 1101011m with m = 0, then the absolute mode 0xf3 and the address).
	asmAt = 0xffff0;
	ASM(0xd6, 0xf3, W32(0x1000));
	// MOV.W #0x12345678, R0 (Format II: [1 m m' 0] with m = 0 for the immediate 0xf4, m' = 1 for R0).
	asmAt = 0x1000;
	ASM(0x2d, 0xa0, 0xf4, W32(0x12345678), 0x60);
	CHECK(step(2), "%s", fatalText);
	CHECK(PC == 0x1008, "PC %08x", PC);
	CHECK(R0 == 0x12345678, "R0 %08x", R0);
}

// Arithmetic and logic, "op R1, R2" with R2 the destination: each row gives the operands, the result
// and the condition codes the manual's descriptions give. `keep` are the flags the manual marks
// unchanged ("-"): each row runs with all flags clear and all set first, and those must stay.
struct AluCase {
	const char* name;
	uint8_t op;
	uint32_t src, dst, result, flags, keep;
};

static const struct AluCase aluCases[] = {
	// ADD: CY carry out, OV signed overflow, S, Z.
	{"add.w", 0x84, 2, 1, 3, 0, 0},
	{"add.w", 0x84, 1, 0x7fffffff, 0x80000000, FOV | FS, 0},
	{"add.w", 0x84, 1, 0xffffffff, 0, FCY | FZ, 0},
	{"add.w", 0x84, 0x80000000, 0x80000000, 0, FCY | FOV | FZ, 0},
	{"add.w", 0x84, 0xffffffff, 0xffffffff, 0xfffffffe, FCY | FS, 0},
	// The byte and halfword forms change only the register's low byte or halfword.
	{"add.b", 0x80, 1, 0x123456ff, 0x12345600, FCY | FZ, 0},
	{"add.b", 0x80, 1, 0xaaaaaa7f, 0xaaaaaa80, FOV | FS, 0},
	{"add.h", 0x82, 0x8000, 0xaaaa8000, 0xaaaa0000, FCY | FOV | FZ, 0},
	// SUB: dst - src, CY the borrow.
	{"sub.w", 0xac, 1, 0, 0xffffffff, FCY | FS, 0},
	{"sub.w", 0xac, 1, 0x80000000, 0x7fffffff, FOV, 0},
	{"sub.w", 0xac, 5, 5, 0, FZ, 0},
	{"sub.w", 0xac, 0xffffffff, 0x7fffffff, 0x80000000, FCY | FOV | FS, 0},
	{"sub.b", 0xa8, 1, 0x11223300, 0x112233ff, FCY | FS, 0},
	// CMP: the flags of dst - src; dst is unchanged.
	{"cmp.w", 0xbc, 5, 3, 3, FCY | FS, 0},
	{"cmp.w", 0xbc, 3, 5, 5, 0, 0},
	{"cmp.w", 0xbc, 5, 5, 5, FZ, 0},
	{"cmp.w", 0xbc, 1, 0x80000000, 0x80000000, FOV, 0},
	// AND, OR, XOR: OV cleared, CY unchanged.
	{"and.w", 0xa4, 0x0ff00ff0, 0xf0f0f0f0, 0x00f000f0, 0, FCY},
	{"or.w", 0x8c, 1, 0x80000000, 0x80000001, FS, FCY},
	{"xor.w", 0xb4, 0x1234, 0x1234, 0, FZ, FCY},
	// MUL, MULU: dst * src, OV if the product doesn't fit; CY unchanged.
	{"mul.w", 0x85, 7, 0xfffffffd, 0xffffffeb, FS, FCY},
	{"mul.w", 0x85, 0x10001, 0x10000, 0x00010000, FOV, FCY},
	{"mul.w", 0x85, 0x10000, 0xffff0000, 0, FOV | FZ, FCY},
	{"mul.h", 0x83, 0xffff, 0x00000005, 0x0000fffb, FS, FCY},
	{"mul.b", 0x81, 0xff, 0x00000080, 0x00000080, FOV | FS, FCY},
	{"mulu.w", 0x95, 2, 0xffffffff, 0xfffffffe, FOV | FS, FCY},
	{"mulu.w", 0x95, 3, 5, 15, 0, FCY},
	// DIV, DIVU: dst / src, rounded toward zero; DIV's one overflow is 0x80000000 / -1, which leaves
	// the destination as it was (MAME's behaviour; the manual's DIV page hasn't been checked for it).
	{"div.w", 0xa5, 7, 0xffffffeb, 0xfffffffd, FS, FCY},
	{"div.w", 0xa5, 0xffffffff, 0x80000000, 0x80000000, FOV | FS, FCY},
	{"divu.w", 0xb5, 7, 100, 14, 0, FCY},
	// REM: the remainder takes the dividend's sign.
	{"rem.w", 0x54, 7, 0xffffffea, 0xffffffff, FS, FCY},
	// SHL: a logical shift by the source byte, left when it's positive and right when it's negative;
	// CY the last bit shifted out, OV cleared. A count of 0 clears CY and OV.
	{"shl.w", 0xad, 1, 0x80000001, 0x00000002, FCY, 0},
	{"shl.w", 0xad, 0xff, 0x80000001, 0x40000000, FCY, 0},
	{"shl.w", 0xad, 0, 3, 3, 0, 0},
	{"shl.w", 0xad, 31, 1, 0x80000000, FS, 0},
	// SHA: an arithmetic shift; right shifts keep the sign, and OV is set if the sign changes at any
	// time during the shift.
	{"sha.w", 0xbd, 0xfc, 0x80000000, 0xf8000000, FS, 0},
	{"sha.w", 0xbd, 0xff, 0xffffffff, 0xffffffff, FCY | FS, 0},
	{"sha.w", 0xbd, 1, 0x40000000, 0x80000000, FOV | FS, 0},
	{"sha.w", 0xbd, 1, 0x20000000, 0x40000000, 0, 0},
	// Counts past the operand's size: left shifts and logical right shifts leave 0, arithmetic right
	// shifts the sign; CY is the last bit shifted out.
	{"shl.w", 0xad, 32, 1, 0, FCY | FZ, 0},
	{"shl.w", 0xad, 40, 0xffffffff, 0, FZ, 0},
	{"shl.w", 0xad, 0xe0, 0x80000000, 0, FCY | FZ, 0},
	{"shl.w", 0xad, 0xd8, 0xffffffff, 0, FZ, 0},
	{"shl.b", 0xa9, 9, 0x123456ff, 0x12345600, FZ, 0},
	{"sha.w", 0xbd, 40, 1, 0, FOV | FZ, 0},
	{"sha.w", 0xbd, 0xd8, 0x80000000, 0xffffffff, FCY | FS, 0},
	{"sha.w", 0xbd, 0xd8, 0x7fffffff, 0, FZ, 0},
	{"sha.h", 0xbb, 0xf0, 0xaaaa8000, 0xaaaaffff, FCY | FS, 0},
};

static void testAlu(void) {
	for (size_t i = 0; i < sizeof(aluCases) / sizeof(aluCases[0]); i++) {
		const struct AluCase* c = &aluCases[i];
		for (int before = 0; before < 2; before++) {
			uint32_t const preset = before ? 15 : 0;
			begin(0x1000);
			ASM(REGREG(c->op, 1, 2));
			R1 = c->src;
			R2 = c->dst;
			setFlags(preset);
			CHECK(step(1), "%s: %s", c->name, fatalText);
			uint32_t const want = (c->flags & ~c->keep) | (preset & c->keep);
			CHECK(R2 == c->result, "%s %08x, %08x: result %08x, want %08x", c->name, c->src, c->dst, R2,
				c->result);
			CHECK(flags() == want, "%s %08x, %08x (flags %x before): flags %x, want %x", c->name, c->src,
				c->dst, preset, flags(), want);
			CHECK(R1 == c->src, "%s: the source changed", c->name);
			CHECK(PC == 0x1003, "%s: PC %08x", c->name, PC);
		}
	}
}

// ADDC and SUBC take the carry in, and set CY from what they do.
static void testCarryIn(void) {
	static const struct {
		const char* name;
		uint8_t op;
		uint32_t src, dst, carry, result, flags;
	} cases[] = {
		{"addc.w", 0x94, 1, 1, 0, 2, 0},
		{"addc.w", 0x94, 1, 1, FCY, 3, 0},
		{"addc.w", 0x94, 0, 0xffffffff, FCY, 0, FCY | FZ},
		{"subc.w", 0x9c, 2, 5, 0, 3, 0},
		{"subc.w", 0x9c, 2, 5, FCY, 2, 0},
		{"subc.w", 0x9c, 0, 0, FCY, 0xffffffff, FCY | FS},
	};
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		begin(0x1000);
		ASM(REGREG(cases[i].op, 1, 2));
		R1 = cases[i].src;
		R2 = cases[i].dst;
		setFlags(cases[i].carry);
		CHECK(step(1) && R2 == cases[i].result && flags() == cases[i].flags,
			"%s %08x, %08x with CY %d: result %08x flags %x, want %08x %x", cases[i].name, cases[i].src,
			cases[i].dst, cases[i].carry != 0, R2, flags(), cases[i].result, cases[i].flags);
	}
}

// DIVX and DIVUX: a doubleword (here the register pair R2, R3, low word first) divided by a word,
// leaving the quotient in the low word and the remainder in the high one. A zero divisor leaves the
// pair as it was (the manual's zero-divide exception isn't emulated: docs/OPEN-QUESTIONS.md).
static void testDivx(void) {
	static const struct {
		const char* name;
		uint8_t op;
		uint32_t divisor, low, high, quotient, remainder;
	} cases[] = {
		{"divx", 0xa6, 7, 100, 0, 14, 2},
		{"divx", 0xa6, 7, 0xffffff9c, 0xffffffff, 0xfffffff2, 0xfffffffe},
		{"divx", 0xa6, 0x10, 0, 1, 0x10000000, 0},
		{"divx", 0xa6, 0, 1234, 5678, 1234, 5678},
		{"divux", 0xb6, 0x10, 0, 1, 0x10000000, 0},
		{"divux", 0xb6, 0, 1234, 5678, 1234, 5678},
	};
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		begin(0x1000);
		ASM(REGREG(cases[i].op, 1, 2));
		R1 = cases[i].divisor;
		R2 = cases[i].low;
		R3 = cases[i].high;
		CHECK(step(1) && R2 == cases[i].quotient && R3 == cases[i].remainder && PC == 0x1003,
			"%s %08x%08x / %08x: %08x remainder %08x, want %08x remainder %08x", cases[i].name, cases[i].high,
			cases[i].low, cases[i].divisor, R2, R3, cases[i].quotient, cases[i].remainder);
	}
}

// The conditions of Bcc and their codes (appendix A's condition table).
static bool conditionHolds(int cond, uint32_t f) {
	bool const z = f & FZ, s = f & FS, ov = f & FOV, cy = f & FCY;
	switch (cond) {
	case 0x0: return ov;
	case 0x1: return !ov;
	case 0x2: return cy;
	case 0x3: return !cy;
	case 0x4: return z;
	case 0x5: return !z;
	case 0x6: return cy || z;
	case 0x7: return !(cy || z);
	case 0x8: return s;
	case 0x9: return !s;
	case 0xa: return true;
	case 0xc: return s != ov;
	case 0xd: return s == ov;
	case 0xe: return (s != ov) || z;
	case 0xf: return !((s != ov) || z);
	}
	return false;
}

// Bcc (Format IV): 0x60 + cond with an 8-bit displacement, 0x70 + cond with a 16-bit one, both from
// the branch's own address. Code 0xb has no branch.
static void testBranches(void) {
	for (int cond = 0; cond < 16; cond++) {
		if (cond == 0xb)
			continue;
		for (uint32_t f = 0; f < 16; f++) {
			bool const taken = conditionHolds(cond, f);
			begin(0x1000);
			ASM(0x60 | cond, 0x10);
			setFlags(f);
			CHECK(step(1), "b%x: %s", cond, fatalText);
			CHECK(PC == (taken ? 0x1010u : 0x1002u), "b%x.8 with flags %x: PC %08x", cond, f, PC);
			CHECK(flags() == f, "b%x changed the flags", cond);

			begin(0x1000);
			ASM(0x70 | cond, 0x00, 0xff);
			setFlags(f);
			CHECK(step(1), "b%x: %s", cond, fatalText);
			CHECK(PC == (taken ? 0x0f00u : 0x1003u), "b%x.16 with flags %x: PC %08x", cond, f, PC);
		}
	}
}

// MOV.W from each addressing mode into R5 (Format II, [1 m m' 0] with m' = 1 and mod' 0x65), and to
// memory. The data is at 0x5000.
static void testAddressing(void) {
	uint32_t const data = 0xdeadbeef;

	// [Rn]: 011 Rn with m = 0 (with m = 1 the same bits are the register itself).
	begin(0x1000);
	wr32(0x5000, data);
	R3 = 0x5000;
	ASM(0x2d, 0xa0, 0x63, 0x65);
	CHECK(step(1) && R5 == data && PC == 0x1004, "[Rn]: R5 %08x PC %08x", R5, PC);

	// [Rn+]: 100 Rn, m = 1; Rn steps by the operand's size after.
	begin(0x1000);
	wr32(0x5000, data);
	R3 = 0x5000;
	ASM(0x2d, 0xe0, 0x83, 0x65);
	CHECK(step(1) && R5 == data && R3 == 0x5004, "[Rn+]: R5 %08x R3 %08x", R5, R3);

	// [-Rn]: 101 Rn, m = 1; Rn steps back first.
	begin(0x1000);
	wr32(0x5000, data);
	R3 = 0x5004;
	ASM(0x2d, 0xe0, 0xa3, 0x65);
	CHECK(step(1) && R5 == data && R3 == 0x5000, "[-Rn]: R5 %08x R3 %08x", R5, R3);

	// disp8[Rn]: 000 Rn, m = 0, then a signed byte.
	begin(0x1000);
	wr32(0x5000, data);
	R3 = 0x5008;
	ASM(0x2d, 0xa0, 0x03, 0xf8, 0x65);
	CHECK(step(1) && R5 == data && PC == 0x1005, "disp8[Rn]: R5 %08x PC %08x", R5, PC);

	// disp16[PC]: 0xf1, then a halfword, from the instruction's address.
	begin(0x1000);
	wr32(0x5000, data);
	ASM(0x2d, 0xa0, 0xf1, 0x00, 0x40, 0x65);
	CHECK(step(1) && R5 == data && PC == 0x1006, "disp16[PC]: R5 %08x PC %08x", R5, PC);

	// [disp8[Rn]]: 100 Rn, m = 0: the word at Rn + disp is the address.
	begin(0x1000);
	wr32(0x5000, data);
	wr32(0x5100, 0x5000);
	R3 = 0x5100;
	ASM(0x2d, 0xa0, 0x83, 0x00, 0x65);
	CHECK(step(1) && R5 == data && PC == 0x1005, "[disp8[Rn]]: R5 %08x PC %08x", R5, PC);

	// disp2[disp1[Rn]] (double displacement): 000 Rn, m = 1, then disp1 and disp2.
	begin(0x1000);
	wr32(0x5000, data);
	wr32(0x5100, 0x4ff0);
	R3 = 0x5104;
	ASM(0x2d, 0xe0, 0x03, 0xfc, 0x10, 0x65);
	CHECK(step(1) && R5 == data && PC == 0x1006, "double disp8: R5 %08x PC %08x", R5, PC);

	// [Rn](Rx): 110 Rx, m = 1, then 011 Rn; Rx counts operands (here words).
	begin(0x1000);
	wr32(0x5000, data);
	R3 = 0x4ff8;
	R4 = 2;
	ASM(0x2d, 0xe0, 0xc4, 0x63, 0x65);
	CHECK(step(1) && R5 == data && PC == 0x1005, "[Rn](Rx): R5 %08x PC %08x", R5, PC);

	// /addr: 0xf3, then the address.
	begin(0x1000);
	wr32(0x5000, data);
	ASM(0x2d, 0xa0, 0xf3, W32(0x5000), 0x65);
	CHECK(step(1) && R5 == data && PC == 0x1008, "/addr: R5 %08x PC %08x", R5, PC);

	// Immediate quick (Format I, d = 1 so the register is the destination): 111 0 value.
	begin(0x1000);
	R3 = 0xffffffff;
	ASM(0x2d, 0x23, 0xe9);
	CHECK(step(1) && R3 == 9 && PC == 0x1003, "immediate quick: R3 %08x PC %08x", R3, PC);

	// To memory: MOV.W R5, [R6] (Format I, d = 0, m = 0), and MOV.W R5, [-SP].
	begin(0x1000);
	R5 = data;
	R6 = 0x5200;
	ASM(0x2d, 0x05, 0x66);
	ASM(0x2d, 0x45, 0xbf);
	CHECK(step(2) && rd32(0x5200) == data && SP == 0x7fffc && rd32(0x7fffc) == data,
		"to memory: [5200] %08x SP %08x [SP] %08x", rd32(0x5200), SP, rd32(SP));

	// MOV.B into a register changes only its low byte.
	begin(0x1000);
	wr8(0x5000, 0x5a);
	R3 = 0x5000;
	R5 = 0x11223344;
	ASM(0x09, 0xa0, 0x63, 0x65);
	CHECK(step(1) && R5 == 0x1122335a, "mov.b: R5 %08x", R5);
}

// The stack and subroutines: PUSH, POP, BSR and RSR, CALL and RET.
static void testCalls(void) {
	// PUSH R5 and POP R6 (Format III, m = 1).
	begin(0x1000);
	R5 = 0xcafef00d;
	ASM(0xef, 0x65, 0xe7, 0x66);
	CHECK(step(1) && SP == 0x7fffc && rd32(SP) == 0xcafef00d, "push: SP %08x", SP);
	CHECK(step(1) && SP == 0x80000 && R6 == 0xcafef00d && PC == 0x1004, "pop: SP %08x R6 %08x", SP, R6);

	// BSR +0x100 (pushes the next instruction's address), then RSR there.
	begin(0x1000);
	ASM(0x48, 0x00, 0x01);
	asmAt = 0x1100;
	ASM(0xca);
	CHECK(step(1) && PC == 0x1100 && SP == 0x7fffc && rd32(SP) == 0x1003, "bsr: PC %08x [SP] %08x", PC,
		rd32(SP));
	CHECK(step(1) && PC == 0x1003 && SP == 0x80000, "rsr: PC %08x SP %08x", PC, SP);

	// CALL /0x3000, /0x4000 pushes AP and the return address and points AP at the arguments;
	// RET #8 pops them back and drops 8 bytes of arguments.
	begin(0x1000);
	AP = 0xaaaa;
	ASM(0x49, 0x80, 0xf3, W32(0x3000), 0xf3, W32(0x4000));
	asmAt = 0x3000;
	ASM(0xe2, 0xe8);
	CHECK(step(1) && PC == 0x3000 && AP == 0x4000 && SP == 0x7fff8, "call: PC %08x AP %08x SP %08x", PC, AP,
		SP);
	CHECK(rd32(0x7fff8) == 0x100c && rd32(0x7fffc) == 0xaaaa, "call: the frame %08x %08x", rd32(0x7fff8),
		rd32(0x7fffc));
	CHECK(step(1) && PC == 0x100c && AP == 0xaaaa && SP == 0x80008, "ret: PC %08x AP %08x SP %08x", PC, AP,
		SP);

	// GETPSW R0 (Format III, m = 1).
	begin(0x1000);
	ASM(0xf7, 0x60);
	setFlags(FS | FCY);
	CHECK(step(1) && R0 == (0x10000000 | FS | FCY), "getpsw: R0 %08x", R0);
}

// The I/O space: OUT.W R5, [R6] and IN.W [R6], R7; a port that isn't ready (v60Stall) has IN tried again.
static void testIo(void) {
	begin(0x1000);
	R5 = 0x600dcafe;
	R6 = 3;
	ASM(0x25, 0x05, 0x66);
	ASM(0x24, 0x27, 0x66);
	CHECK(step(1) && ports[3] == 0x600dcafe, "out: port 3 %08x", ports[3]);
	stalls = 2;
	CHECK(step(1) && PC == 0x1003 && R7 == 0, "in, stalled: PC %08x R7 %08x", PC, R7);
	CHECK(step(1) && PC == 0x1003, "in, stalled again: PC %08x", PC);
	CHECK(step(1) && PC == 0x1006 && R7 == 0x600dcafe, "in: PC %08x R7 %08x", PC, R7);
}

// Interrupts (section 8, "Interrupt and Exception Processing"): the handler's address is entry
// 0x40 + vector of the system base table at SBR; the processor clears PSW.EL, IE, TE, TP, AE and EM,
// sets ASA, moves to the interrupt stack and pushes the PSW, then the PC. RETIS takes them back.
static void interruptProgram(void) {
	begin(0x1000);
	ASM(0xcd, 0xcd);  // NOP, NOP
	SBR = 0x2000;
	irqVector = 5;
	wr32(0x2000 + 0x45 * 4, 0x3000);
	asmAt = 0x3000;
	ASM(0xfa, 0xe0);  // RETIS #0
	SP = 0x7000;      // the interrupt stack (the reset leaves PSW.IS set)
	L0SP = 0x6000;
}

static void testInterrupts(void) {
	uint32_t const ie = 1u << 18, is = 1u << 28, asa = 1u << 31;

	// Clearing PSW.IS moves to level 0's stack.
	interruptProgram();
	v60WritePSW(FZ);
	CHECK(SP == 0x6000 && ISP == 0x7000, "PSW.IS cleared: SP %08x ISP %08x", SP, ISP);

	// The line waits while PSW.IE is clear, and is taken (before the next instruction) once it's set;
	// the handler's RETIS comes back to that instruction.
	v60SetIrq(V60_LINE_HOLD);
	CHECK(step(1) && PC == 0x1001, "irq with IE clear: PC %08x", PC);
	CHECK(v60.irq_line == V60_LINE_HOLD, "the line was let go");
	v60WritePSW(v60ReadPSW() | ie);
	CHECK(step(1) && PC == 0x1001 && SP == 0x6000 && ISP == 0x7000, "irq and retis: PC %08x SP %08x ISP %08x",
		PC, SP, ISP);
	CHECK(rd32(0x6ff8) == 0x1001 && rd32(0x6ffc) == (ie | FZ), "irq: pushed PC %08x PSW %08x",
		rd32(0x6ff8), rd32(0x6ffc));

	// Taken as the line is raised, with PSW.IE set: look before the handler runs.
	interruptProgram();
	v60WritePSW(ie | FZ);
	v60SetIrq(V60_LINE_HOLD);
	CHECK(PC == 0x3000, "irq: PC %08x", PC);
	CHECK(SP == 0x6ff8 && L0SP == 0x6000, "irq: SP %08x L0SP %08x", SP, L0SP);
	CHECK(rd32(0x6ff8) == 0x1000 && rd32(0x6ffc) == (ie | FZ), "irq: pushed PC %08x PSW %08x",
		rd32(0x6ff8), rd32(0x6ffc));
	CHECK(v60ReadPSW() == (asa | is | FZ), "irq: PSW %08x", v60ReadPSW());
	CHECK(v60.irq_line == V60_LINE_CLEAR, "a held line is let go when taken");
	CHECK(step(1) && PC == 0x1000 && SP == 0x6000 && ISP == 0x7000 && v60ReadPSW() == (ie | FZ),
		"retis: PC %08x SP %08x ISP %08x PSW %08x", PC, SP, ISP, v60ReadPSW());

	// An asserted line stays asserted.
	interruptProgram();
	v60WritePSW(ie);
	v60SetIrq(V60_LINE_ASSERT);
	CHECK(PC == 0x3000 && v60.irq_line == V60_LINE_ASSERT, "asserted irq: PC %08x", PC);

	// The NMI is entry 2 and doesn't wait for PSW.IE.
	interruptProgram();
	wr32(0x2000 + 2 * 4, 0x3400);
	v60WritePSW(0);
	v60SetNmi(true);
	CHECK(PC == 0x3400 && SP == 0x6ff8, "nmi: PC %08x SP %08x", PC, SP);
}

// An opcode MAME doesn't have stops at V60_FATAL instead of running on.
static void testUnhandled(void) {
	begin(0x1000);
	ASM(0x03);
	fatalText[0] = 0;
	CHECK(!step(1), "opcode 03 ran");
	CHECK(strstr(fatalText, "03") != NULL, "the message: %s", fatalText);
}

int main(void) {
	testReset();
	testAlu();
	testCarryIn();
	testDivx();
	testBranches();
	testAddressing();
	testCalls();
	testIo();
	testInterrupts();
	testUnhandled();
	printf("v60test: %d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
