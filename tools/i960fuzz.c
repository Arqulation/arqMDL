/* Copyright (c) 2026 Magnominus
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The i960 checked against MAME's own in lockstep, on random code (docs/ROADMAP.md, Model 2 step 1), as
// tools/v60fuzz.c checks the V60. A test program only: nothing here is in the core.
//
//   i960fuzz [-op hex] seed count dir
//   i960fuzz -replay dir name
//
// makes count tests from seed and runs each on arqMDL's i960, writing dir/tests.bin (the tests),
// dir/ours.tr (a trace, an "N index" line before each test's) and dir/ours.end (how each test ended, and
// the bytes it wrote). tools/i960fuzz.lua then has MAME 0.285 run the same tests on a Model 2 board
// (dir/mame.tr, dir/mame.end), and tools/i960fuzz.py compares the two. -op makes every test's first
// instruction the one given (its opcode as the manual writes it: 591 for addi, 90 for ld). -replay runs
// dir/tests.bin again, all of them, into dir/name.tr and dir/name.end.
//
// Built with -DI960FUZZ_MAME, the few places where the port follows Intel's manual rather than MAME 0.285
// (tools/i960fuzz-mame.inc) are MAME's: replayed with that build, a test that is still different from
// MAME is so for another reason. The CMake targets i960fuzz and i960fuzz-mame build both; by hand (from
// the repository's top):
//
//   cc -O2 -DNDEBUG -ffp-contract=off -Isrc/cpu/i960 tools/i960fuzz.c -o i960fuzz -lm
//   cc -O2 -DNDEBUG -ffp-contract=off -Isrc/cpu/i960 -DI960FUZZ_MAME tools/i960fuzz.c -o i960fuzz-mame -lm
//
// A test runs in 256 KB of Model 2's work RAM (0x500000 to 0x5fffff, plain RAM on MAME's board):
//   0x5e0000  the code: 16 words of random instructions (any displacement words among them), then
//             branches to END
//   0x5e0100  END: a branch to the next word, which MAME's breakpoint at END is hit before; then what
//             leaves MAME's i960 as the next test starts it (flushreg, so that no registers are kept on
//             the chip, and 0.0 in the floating-point registers), and a branch to itself
//   0x5e0180  STOP, where tools/i960fuzz.lua sends MAME's i960 when it leaves the RAM: the same
//   0x5e1000  the system address table, the processor control block, the interrupt table (no interrupt
//             pending, every vector END) and the system procedure table (half its entries END, half
//             into the code)
//   0x5f0000  the stack frames
//   the rest  data: words from a fixed seed, a quarter of them addresses in the RAM
// The instructions are drawn from those MAME's i960 has, their operands random: registers, literals,
// addressing modes, small branch displacements. The registers start random (five in eight of them
// addresses in the RAM; FP, SP and PFP a frame in the stack area, PFP's return type 0 or, a quarter of
// the time, 7), the arithmetic controls random, the process controls at priority 31 (MAME's board's
// interrupts, which tools/i960fuzz.lua turns off, could only wait) in a random state and mode. A test ends
// at END. Tests are kept that reach END, read outside the RAM, or lower the priority (MAME's board
// could take an interrupt), within 256 instructions; the last two are compared up to that instruction.
// Ones that write outside the RAM (MAME's board would act on the write) or over END's or STOP's code
// (MAME runs it after the test), that reach an instruction MAME stops at (I960_FATAL, MAME's fatalerror
// or a host's divide error) or where MAME reads or writes past its registers (I960_UB), or that run
// longer are dropped. The RAM is put back after each test.

#include <inttypes.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "i960.h"

enum {
	RAM_BASE = 0x5c0000,
	RAM_SIZE = 0x40000,
	CODE = 0x5e0000,
	CODE_WORDS = 16,
	END = 0x5e0100,
	STOP = 0x5e0180,
	SAT_AT = 0x5e1000,
	PRCB_AT = 0x5e1100,
	INT_TABLE = 0x5e1200,  // 36 bytes of pending interrupts, then 248 vectors
	SYS_PROCS = 0x5e1800,  // 48 bytes, then 32 procedures
	INT_STACK = 0x5fc000,
	FRAMES = 0x5f0000,
	LIMIT = 256,
};

// How a test ended.
enum { STOP_END, STOP_READ, STOP_PRIORITY, STOP_WRITE, STOP_FATAL, STOP_LONG, STOP_UB };
static const char* const stopName[] = {"end", "read", "priority", "write", "fatal", "long", "ub"};

static struct I960 i960;
static uint8_t ram[RAM_SIZE];
static uint8_t image[RAM_SIZE];  // the RAM as each test starts it, but for the code
static jmp_buf stopJump;

// The bytes a test has written, in the order first written (each once).
static uint32_t written[RAM_SIZE];
static int writtenCount;
static bool isWritten[RAM_SIZE];

static bool inRam(uint32_t a, uint32_t size) {
	return a >= RAM_BASE && a - RAM_BASE + size <= RAM_SIZE;
}

static uint32_t escapedAt;  // where a test read outside the RAM

static uint32_t rdn(uint32_t a, uint32_t size) {
	if (!inRam(a, size)) {
		escapedAt = a;
		longjmp(stopJump, 1 + STOP_READ);
	}
	uint32_t v = 0;
	for (uint32_t i = 0; i < size; i++) {
		v |= (uint32_t) ram[a - RAM_BASE + i] << (8 * i);
	}
	return v;
}

static void wrn(uint32_t a, uint32_t size, uint32_t v) {
	// Over END's or STOP's code, too: MAME runs it after the test.
	if (!inRam(a, size) || (a + size > END && a < STOP + 0x40)) {
		longjmp(stopJump, 1 + STOP_WRITE);
	}
	for (uint32_t i = 0; i < size; i++) {
		uint32_t const at = a - RAM_BASE + i;
		ram[at] = (uint8_t) (v >> (8 * i));
		if (!isWritten[at]) {
			isWritten[at] = true;
			written[writtenCount++] = at;
		}
	}
}

static void hook(void);

#define I960_FETCH(a) rdn((a), 4)
#define I960_READ8(a) ((uint8_t) rdn((a), 1))
#define I960_READ16(a) ((uint16_t) rdn((a), 2))
#define I960_READ32(a) rdn((a), 4)
#define I960_WRITE8(a, v) wrn((a), 1, (uint8_t) (v))
#define I960_WRITE16(a, v) wrn((a), 2, (uint16_t) (v))
#define I960_WRITE32(a, v) wrn((a), 4, (uint32_t) (v))
#define I960_BURST(a) true
#define I960_FATAL(...) longjmp(stopJump, 1 + STOP_FATAL)
#define I960_UB() longjmp(stopJump, 1 + STOP_UB)
#define I960_HOOK() hook()
#ifdef I960FUZZ_MAME
#define I960_EXTRA_OPS "../../../tools/i960fuzz-mame.inc"  // from src/cpu/i960, where i960.inc includes it
#endif

#include "i960.inc"

// ---- The random numbers: the generator's (splitmix64) and the data's (xorshift32, which
// tools/i960fuzz.lua repeats).

static uint64_t genState;

static uint32_t rnd(void) {
	uint64_t z = (genState += 0x9e3779b97f4a7c15u);
	z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9u;
	z = (z ^ (z >> 27)) * 0x94d049bb133111ebu;
	return (uint32_t) ((z ^ (z >> 31)) >> 32);
}

static uint32_t xorshift32(uint32_t* x) {
	*x ^= *x << 13;
	*x ^= *x >> 17;
	*x ^= *x << 5;
	return *x;
}

// ---- A test

struct Test {
	uint32_t reg[32];  // r0 to r15, g0 to g15
	uint32_t ac, pc;
	uint32_t code[CODE_WORDS];
};

enum { TEST_BYTES = 32 * 4 + 2 * 4 + CODE_WORDS * 4 };

static uint32_t get32(const uint8_t* p) {
	return (uint32_t) p[0] | (uint32_t) p[1] << 8 | (uint32_t) p[2] << 16 | (uint32_t) p[3] << 24;
}

static void put32(uint8_t* p, uint32_t v) {
	for (int i = 0; i < 4; i++) {
		p[i] = (uint8_t) (v >> (8 * i));
	}
}

static void pack(const struct Test* t, uint8_t* p) {
	for (int i = 0; i < 32; i++, p += 4) {
		put32(p, t->reg[i]);
	}
	put32(p, t->ac);
	put32(p + 4, t->pc);
	for (int i = 0; i < CODE_WORDS; i++) {
		put32(p + 8 + 4 * i, t->code[i]);
	}
}

static void unpack(const uint8_t* p, struct Test* t) {
	for (int i = 0; i < 32; i++, p += 4) {
		t->reg[i] = get32(p);
	}
	t->ac = get32(p);
	t->pc = get32(p + 4);
	for (int i = 0; i < CODE_WORDS; i++) {
		t->code[i] = get32(p + 8 + 4 * i);
	}
}

static uint32_t ramAddress(uint32_t r) {
	return RAM_BASE + r % (RAM_SIZE - 0x100);
}

// The instructions MAME's i960 has. REG ones by their 12-bit opcode, the others by their 8-bit one; for
// REG, which operands are floating point (a literal one is then fp0 to fp3, +0.0 or +1.0, and a literal
// destination fp0 to fp3).
enum { REG, COBR, CTRL, MEM };
enum { F1 = 1, F2 = 2, FD = 4 };
struct Op {
	uint16_t op;
	uint8_t format, fp;
};

static const struct Op ops[] = {
	// logic, arithmetic, compares, moves
	{0x580, REG, 0}, {0x581, REG, 0}, {0x582, REG, 0}, {0x583, REG, 0}, {0x584, REG, 0}, {0x586, REG, 0},
	{0x587, REG, 0}, {0x588, REG, 0}, {0x589, REG, 0}, {0x58a, REG, 0}, {0x58b, REG, 0}, {0x58c, REG, 0},
	{0x58d, REG, 0}, {0x58e, REG, 0}, {0x58f, REG, 0}, {0x590, REG, 0}, {0x591, REG, 0}, {0x592, REG, 0},
	{0x593, REG, 0}, {0x598, REG, 0}, {0x59a, REG, 0}, {0x59b, REG, 0}, {0x59c, REG, 0}, {0x59d, REG, 0},
	{0x59e, REG, 0}, {0x5a0, REG, 0}, {0x5a1, REG, 0}, {0x5a2, REG, 0}, {0x5a3, REG, 0}, {0x5a4, REG, 0},
	{0x5a5, REG, 0}, {0x5a6, REG, 0}, {0x5a7, REG, 0}, {0x5ac, REG, 0}, {0x5ae, REG, 0}, {0x5b0, REG, 0},
	{0x5b2, REG, 0}, {0x5cc, REG, 0}, {0x5dc, REG, 0}, {0x5ec, REG, 0}, {0x5fc, REG, 0}, {0x600, REG, 0},
	{0x602, REG, 0}, {0x640, REG, 0}, {0x641, REG, 0}, {0x644, REG, 0}, {0x645, REG, 0}, {0x655, REG, 0},
	{0x660, REG, 0}, {0x66d, REG, 0}, {0x670, REG, 0}, {0x671, REG, 0}, {0x701, REG, 0}, {0x708, REG, 0},
	{0x70b, REG, 0}, {0x741, REG, 0}, {0x748, REG, 0}, {0x749, REG, 0}, {0x74b, REG, 0},
	// floating point
	{0x674, REG, FD}, {0x675, REG, FD}, {0x676, REG, F2 | FD}, {0x677, REG, F2 | FD},
	{0x680, REG, F1 | F2 | FD}, {0x681, REG, F1 | F2 | FD}, {0x682, REG, F1 | F2 | FD},
	{0x683, REG, F1 | F2 | FD}, {0x685, REG, F1 | F2}, {0x688, REG, F1 | FD}, {0x689, REG, F1 | FD},
	{0x68a, REG, F1 | FD}, {0x68b, REG, F1 | FD}, {0x68c, REG, F1 | FD}, {0x68d, REG, F1 | FD},
	{0x68e, REG, F1 | FD}, {0x690, REG, F1 | F2 | FD}, {0x692, REG, F1 | F2 | FD}, {0x695, REG, F1 | F2},
	{0x698, REG, F1 | FD}, {0x699, REG, F1 | FD}, {0x69a, REG, F1 | FD}, {0x69b, REG, F1 | FD},
	{0x69c, REG, F1 | FD}, {0x69d, REG, F1 | FD}, {0x69e, REG, F1 | FD}, {0x6c0, REG, F1}, {0x6c1, REG, F1},
	{0x6c2, REG, F1}, {0x6c3, REG, F1}, {0x6c9, REG, F1 | FD}, {0x6d9, REG, F1 | FD}, {0x6e1, REG, F1 | FD},
	{0x6e2, REG, F1 | F2 | FD}, {0x78b, REG, F1 | F2 | FD}, {0x78c, REG, F1 | F2 | FD},
	{0x78d, REG, F1 | F2 | FD}, {0x78f, REG, F1 | F2 | FD}, {0x79b, REG, F1 | F2 | FD},
	{0x79c, REG, F1 | F2 | FD}, {0x79d, REG, F1 | F2 | FD}, {0x79f, REG, F1 | F2 | FD},
	// tests, compares and branches
	{0x20, COBR, 0}, {0x21, COBR, 0}, {0x22, COBR, 0}, {0x23, COBR, 0}, {0x24, COBR, 0}, {0x25, COBR, 0},
	{0x26, COBR, 0}, {0x27, COBR, 0}, {0x30, COBR, 0}, {0x31, COBR, 0}, {0x32, COBR, 0}, {0x33, COBR, 0},
	{0x34, COBR, 0}, {0x35, COBR, 0}, {0x36, COBR, 0}, {0x37, COBR, 0}, {0x39, COBR, 0}, {0x3a, COBR, 0},
	{0x3b, COBR, 0}, {0x3c, COBR, 0}, {0x3d, COBR, 0}, {0x3e, COBR, 0},
	{0x08, CTRL, 0}, {0x09, CTRL, 0}, {0x0a, CTRL, 0}, {0x0b, CTRL, 0}, {0x10, CTRL, 0}, {0x11, CTRL, 0},
	{0x12, CTRL, 0}, {0x13, CTRL, 0}, {0x14, CTRL, 0}, {0x15, CTRL, 0}, {0x16, CTRL, 0}, {0x17, CTRL, 0},
	{0x18, CTRL, 0}, {0x19, CTRL, 0}, {0x1a, CTRL, 0}, {0x1b, CTRL, 0}, {0x1c, CTRL, 0}, {0x1d, CTRL, 0},
	{0x1e, CTRL, 0}, {0x1f, CTRL, 0},
	// loads, stores, lda, bx, balx, callx
	{0x80, MEM, 0}, {0x82, MEM, 0}, {0x84, MEM, 0}, {0x85, MEM, 0}, {0x86, MEM, 0}, {0x88, MEM, 0},
	{0x8a, MEM, 0}, {0x8c, MEM, 0}, {0x90, MEM, 0}, {0x92, MEM, 0}, {0x98, MEM, 0}, {0x9a, MEM, 0},
	{0xa0, MEM, 0}, {0xa2, MEM, 0}, {0xb0, MEM, 0}, {0xb2, MEM, 0}, {0xc0, MEM, 0}, {0xc2, MEM, 0},
	{0xc8, MEM, 0}, {0xca, MEM, 0},
};
enum { OPS = sizeof(ops) / sizeof(ops[0]) };

static int onlyOp = -1;  // -op: the index in ops of every test's first instruction

// A REG operand field (a register, or with its mode bit a literal): for a floating-point one, a literal
// is mostly fp0 to fp3, +0.0 or +1.0.
static uint32_t operand(bool fp, bool* literal) {
	*literal = rnd() & 1;
	if (*literal && fp && rnd() % 4) {
		static const uint8_t f[] = {0, 1, 2, 3, 0x10, 0x16};
		return f[rnd() % 6];
	}
	return rnd() & 0x1f;
}

// A displacement for a branch, in words from the instruction: mostly into the code, or a little past.
static int32_t branchWords(int at) {
	return (int32_t) (rnd() % (CODE_WORDS + 4)) - at;
}

// Fills code[at...]: one instruction (two words for a MEMB one with a displacement). The number of words.
static int makeInstruction(uint32_t* code, int at, int which) {
	struct Op const* op = &ops[which];
	uint32_t w = 0;
	switch (op->format) {
	case REG: {
		bool m1, m2;
		uint32_t const s1 = operand(op->fp & F1, &m1);
		uint32_t const s2 = operand(op->fp & F2, &m2);
		uint32_t dst = rnd() & 0x1f;
		bool m3 = false;
		if (op->fp & FD) {
			m3 = rnd() & 1;
			if (m3 && rnd() % 8) {
				dst &= 3;  // fp0 to fp3
			}
		} else {
			m3 = rnd() % 16 == 0;
		}
		w = (uint32_t) (op->op >> 4) << 24 | dst << 19 | s2 << 14 | (m3 ? 1u << 13 : 0) | (m2 ? 1u << 12 : 0) |
			(m1 ? 1u << 11 : 0) | (uint32_t) (op->op & 0xf) << 7 | s1;
		code[at] = w;
		return 1;
	}
	case COBR:
		w = (uint32_t) op->op << 24 | (rnd() & 0x1f) << 19 | (rnd() & 0x1f) << 14 | (rnd() & 1 ? 1u << 13 : 0) |
			((uint32_t) (branchWords(at) * 4) & 0x1ffc);
		code[at] = w;
		return 1;
	case CTRL:
		w = (uint32_t) op->op << 24 | ((uint32_t) (branchWords(at) * 4) & 0xfffffc);
		code[at] = w;
		return 1;
	default: {  // MEM
		uint32_t const reg = rnd() & 0x1f, abase = rnd() & 0x1f;
		if (rnd() % 3 == 0) {  // MEMA: offset, or (abase) + offset
			code[at] = (uint32_t) op->op << 24 | reg << 19 | abase << 14 | (rnd() & 1 ? 1u << 13 : 0) | (rnd() & 0xfff);
			return 1;
		}
		static const uint8_t modes[] = {4, 5, 7, 0xc, 0xd, 0xe, 0xf};
		uint32_t const mode = modes[rnd() % 7];
		uint32_t const scale = rnd() % 8 ? rnd() % 5 : rnd() % 8;
		code[at] = (uint32_t) op->op << 24 | reg << 19 | abase << 14 | mode << 10 | scale << 7 | (rnd() & 0x1f);
		if (mode == 4 || mode == 7 || at + 1 >= CODE_WORDS) {
			return 1;  // (a displacement past the code is the branch to END after it)
		}
		uint32_t d;
		switch (rnd() % 4) {
		case 0:
			d = ramAddress(rnd());
			break;
		case 1:
			d = (uint32_t) ((int32_t) (rnd() % 512) - 256);
			break;
		case 2:
			d = (uint32_t) branchWords(at) * 4 - 8;  // for mode 5, into the code
			break;
		default:
			d = rnd();
			break;
		}
		code[at + 1] = d;
		return 2;
	}
	}
}

static void makeTest(struct Test* t) {
	for (int i = 0; i < 32; i++) {
		uint32_t const r = rnd();
		switch (r & 7) {
		case 0:
		case 1:
		case 2:
		case 3:
		case 4:  // an address in the RAM
			t->reg[i] = ramAddress(rnd());
			break;
		case 5:  // a small number
			t->reg[i] = (uint32_t) ((int32_t) (rnd() % 33) - 16);
			break;
		default:
			t->reg[i] = rnd();
			break;
		}
	}
	// FP and SP a frame in the stack area; PFP the caller's, its return type 0 or (a quarter) 7.
	uint32_t const frame = FRAMES + 0x40 + (rnd() % 0x200) * 0x40;
	t->reg[I960_FP] = frame;
	t->reg[I960_SP] = frame + 0x40 + (rnd() % 16) * 4;
	t->reg[I960_PFP] = frame - 0x40 * (1 + rnd() % 2) + (rnd() % 4 ? 0 : 7);
	t->ac = rnd();
	// priority 31; the state (interrupted, 13) and the mode (supervisor, 1) random
	uint32_t const r = rnd();
	t->pc = 0x001f0000 | (r & 1 ? 0x2000 : 0) | (r & 2 ? 2 : 0);
	int at = 0;
	if (onlyOp >= 0) {
		at += makeInstruction(t->code, at, onlyOp);
	}
	while (at < CODE_WORDS) {
		// REG half the time, MEM a quarter, the branches the rest
		uint32_t const f = rnd() % 8;
		int which;
		do {
			which = (int) (rnd() % OPS);
		} while (ops[which].format != (f < 4 ? REG : f < 6 ? MEM : f < 7 ? COBR : CTRL));
		at += makeInstruction(t->code, at, which);
	}
}

static uint32_t branch(uint32_t from, uint32_t to) {
	return 0x08000000u | ((to - from) & 0xfffffc);
}

// The RAM as every test starts it, but for the code (tools/i960fuzz.lua makes the same on MAME's board).
static void makeImage(void) {
	uint32_t x = 0x2545f491;
	for (uint32_t a = 0; a < RAM_SIZE; a += 4) {
		uint32_t v = xorshift32(&x);
		if ((v & 0xf) < 4) {
			v = ramAddress(v >> 8) & ~3u;
		}
		put32(image + a, v);
	}
	for (uint32_t a = CODE + 4 * CODE_WORDS; a < END; a += 4) {
		put32(image + a - RAM_BASE, branch(a, END));
	}
	// END and STOP: no registers kept on the chip, fp0 to fp3 0.0 (cvtir 0), then a branch to itself
	static const uint32_t settle[] = {0x66000680, 0x67002a00, 0x67082a00, 0x67102a00, 0x67182a00, 0x08000000};
	put32(image + END - RAM_BASE, branch(END, END + 4));
	for (int i = 0; i < 6; i++) {
		put32(image + END + 4 - RAM_BASE + 4 * (uint32_t) i, settle[i]);
		put32(image + STOP - RAM_BASE + 4 * (uint32_t) i, settle[i]);
	}
	put32(image + SAT_AT + 152 - RAM_BASE, SYS_PROCS);
	put32(image + PRCB_AT + 20 - RAM_BASE, INT_TABLE);
	put32(image + PRCB_AT + 24 - RAM_BASE, INT_STACK);
	for (uint32_t a = 0; a < 36; a += 4) {
		put32(image + INT_TABLE + a - RAM_BASE, 0);
	}
	for (uint32_t v = 0; v < 248; v++) {
		put32(image + INT_TABLE + 36 + 4 * v - RAM_BASE, END);
	}
	for (uint32_t p = 0; p < 32; p++) {
		put32(image + SYS_PROCS + 48 + 4 * p - RAM_BASE, p & 1 ? CODE + 4 * (p / 2 % CODE_WORDS) : END);
	}
}

// The RAM and the processor as a test starts them (tools/i960fuzz.lua does the same on MAME's board).
static void setUp(const struct Test* t) {
	memcpy(ram, image, sizeof(ram));
	for (int i = 0; i < CODE_WORDS; i++) {
		put32(ram + CODE - RAM_BASE + 4 * (uint32_t) i, t->code[i]);
	}
	for (int i = 0; i < writtenCount; i++) {
		isWritten[written[i]] = false;
	}
	writtenCount = 0;

	memset(&i960, 0, sizeof(i960));
	memcpy(i960.r, t->reg, sizeof(i960.r));
	i960.AC = t->ac;
	i960.PC = t->pc;
	i960.SAT = SAT_AT;
	i960.PRCB = PRCB_AT;
	i960.ICR = 0xff000000;
	i960.IP = CODE;
}

// ---- Running one: the trace goes to a buffer, kept if the test is.

static char trace[LIMIT * 400 + 4096];
static size_t traceLength;
static int lines;
static int32_t budget;

static void hook(void) {
	if (((i960.PC >> 16) & 0x1f) != 31) {
		longjmp(stopJump, 1 + STOP_PRIORITY);
	}
	if (lines == LIMIT) {
		longjmp(stopJump, 1 + STOP_LONG);
	}
	char* p = trace + traceLength;
	p += sprintf(p, "T %08X %08X %08X", i960.IP, i960.AC, i960.PC);
	for (int r = 0; r < 32; r++) {
		p += sprintf(p, " %08X", i960.r[r]);
	}
	p += sprintf(p, " %d\n", budget - i960.icount);
	traceLength = (size_t) (p - trace);
	lines++;
	if (i960.IP == END) {
		longjmp(stopJump, 1 + STOP_END);
	}
}

static int byAddress(const void* a, const void* b) {
	uint32_t const x = *(const uint32_t*) a, y = *(const uint32_t*) b;
	return (x > y) - (x < y);
}

static int run(const struct Test* t) {
	setUp(t);
	traceLength = 0;
	lines = 0;
	budget = 500 * (LIMIT + 8);
	int stop = setjmp(stopJump);
	if (!stop) {
		i960Run(budget);
		return STOP_LONG;
	}
	return stop - 1;
}

// How test index ended, its lines, and (if it reached END) the bytes it wrote, by address: address=byte.
static void writeEnd(FILE* ends, long index, int stop) {
	fprintf(ends, "%ld %s %d", index, stopName[stop], lines);
	if (stop == STOP_READ) {
		fprintf(ends, " %08" PRIX32 " %08" PRIX32, escapedAt, i960.PIP);  // where, and the instruction's address
	}
	if (stop == STOP_END) {
		qsort(written, (size_t) writtenCount, sizeof(written[0]), byAddress);
		for (int i = 0; i < writtenCount; i++) {
			fprintf(ends, " %06" PRIX32 "=%02X", RAM_BASE + written[i], ram[written[i]]);
		}
	}
	fputc('\n', ends);
}

static int replay(const char* dir, const char* name) {
	makeImage();
	char path[4096];
	snprintf(path, sizeof(path), "%s/tests.bin", dir);
	FILE* tests = fopen(path, "rb");
	snprintf(path, sizeof(path), "%s/%s.tr", dir, name);
	FILE* tr = fopen(path, "w");
	snprintf(path, sizeof(path), "%s/%s.end", dir, name);
	FILE* ends = fopen(path, "w");
	if (!tests || !tr || !ends) {
		fprintf(stderr, "i960fuzz: can't read %s/tests.bin or write %s's files\n", dir, name);
		return 1;
	}
	uint8_t packed[TEST_BYTES];
	long index = 0;
	while (fread(packed, 1, sizeof(packed), tests) == sizeof(packed)) {
		struct Test t;
		unpack(packed, &t);
		int const stop = run(&t);
		fprintf(tr, "N %ld\n", index);
		fwrite(trace, 1, traceLength, tr);
		writeEnd(ends, index, stop);
		index++;
	}
	fclose(tests);
	fclose(tr);
	fclose(ends);
	printf("%ld tests replayed\n", index);
	return 0;
}

int main(int argc, char** argv) {
	if (argc == 4 && !strcmp(argv[1], "-replay")) {
		return replay(argv[2], argv[3]);
	}
	if (argc == 6 && !strcmp(argv[1], "-op")) {
		unsigned long const want = strtoul(argv[2], NULL, 16);
		for (int i = 0; i < OPS; i++) {
			if (ops[i].op == want) {
				onlyOp = i;
			}
		}
		if (onlyOp < 0) {
			fprintf(stderr, "i960fuzz: no instruction %s\n", argv[2]);
			return 2;
		}
		argc -= 2;
		argv += 2;
	}
	if (argc != 4) {
		fprintf(stderr, "usage: i960fuzz [-op hex] seed count dir | i960fuzz -replay dir name\n");
		return 2;
	}
	genState = strtoull(argv[1], NULL, 0);
	makeImage();
	long const count = strtol(argv[2], NULL, 0);
	char path[4096];
	snprintf(path, sizeof(path), "%s/tests.bin", argv[3]);
	FILE* tests = fopen(path, "wb");
	snprintf(path, sizeof(path), "%s/ours.tr", argv[3]);
	FILE* tr = fopen(path, "w");
	snprintf(path, sizeof(path), "%s/ours.end", argv[3]);
	FILE* ends = fopen(path, "w");
	if (!tests || !tr || !ends) {
		fprintf(stderr, "i960fuzz: can't write in %s\n", argv[3]);
		return 1;
	}
	long made = 0, tried = 0;
	long dropped[7] = {0};
	long kept[3] = {0};
	while (made < count) {
		struct Test t;
		makeTest(&t);
		tried++;
		int const stop = run(&t);
		if (stop >= STOP_WRITE) {
			dropped[stop]++;
			continue;
		}
		if (lines < 2) {
			continue;
		}
		uint8_t packed[TEST_BYTES];
		pack(&t, packed);
		fwrite(packed, 1, sizeof(packed), tests);
		fprintf(tr, "N %ld\n", made);
		fwrite(trace, 1, traceLength, tr);
		writeEnd(ends, made, stop);
		kept[stop]++;
		made++;
	}
	fclose(tests);
	fclose(tr);
	fclose(ends);
	printf("%ld tests from %ld tried (%ld reach END, %ld read outside, %ld lower the priority; dropped: %ld "
			"wrote outside or over END, %ld fatal, %ld long, %ld undefined in MAME, %ld too short)\n", made, tried,
			kept[STOP_END], kept[STOP_READ], kept[STOP_PRIORITY], dropped[STOP_WRITE], dropped[STOP_FATAL],
			dropped[STOP_LONG], dropped[STOP_UB], tried - made - dropped[STOP_WRITE] - dropped[STOP_FATAL] -
					dropped[STOP_LONG] - dropped[STOP_UB]);
	return 0;
}
