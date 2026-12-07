/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The MB86233 (src/cpu/mb86233) on its own: small programs, assembled here from the encodings MAME's
// decoder reads, and what each must leave in the registers and RAM, with its count of cycles. The
// results were worked out by hand from MAME's mb86233.cpp, which the port follows.

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static uint32_t prog[0x800], ram[0x10000], io[0x10000];
static int fifoStalls;  // reads of 0x100 that find the FIFO empty before it has fifoValue
static uint32_t fifoValue;

static uint32_t dataRead(uint16_t a);

#define tgp cpu
#define MB86233_FETCH(a) prog[(a) & 0x7ff]
#define MB86233_PROGRAM(a) prog[(a) & 0x7ff]
#define MB86233_DATA_READ(a) dataRead(a)
#define MB86233_DATA_WRITE(a, v) (ram[(uint16_t) (a)] = (v))
#define MB86233_IO_READ(a) io[(uint16_t) (a)]
#define MB86233_IO_WRITE(a, v) (io[(uint16_t) (a)] = (v))
static struct MB86233 cpu;
#include "mb86233.inc"

static uint32_t dataRead(uint16_t a) {
	if (a == 0x100) {
		if (fifoStalls) {
			fifoStalls--;
			mb86233Stall();
			return 0;
		}
		return fifoValue;
	}
	return ram[a];
}

// The registers' numbers (read_reg and write_reg).
enum { B0 = 0x00, B1 = 0x01, X0 = 0x02, X1 = 0x03, I0 = 0x05, I1 = 0x06, C0 = 0x0c, A = 0x10, AEXP = 0x11,
	AMANT = 0x12, B = 0x13, D = 0x19, P = 0x1c, SFT = 0x1f };

// The ALU operations.
enum { ADDD = 0x1a, SUBD = 0x1b, LSLD = 0x17, ASRD = 0x18, FADD = 0x06, FML = 0x08, FDVD = 0x10, CFXD = 0x0f,
	CXFD = 0x0e, FNED = 0x11 };

// The conditions.
enum { ZRD = 0x00, GED = 0x01, LED = 0x02, ZC0 = 0x10, ALW = 0x16 };

// reg = [r1] ("mov mem, reg"), [r1] = reg ("mov reg, mem"), to = from ("mov reg, reg"), each with an ALU op.
static uint32_t movMemReg(unsigned r1, unsigned reg, unsigned alu) {
	return 0x1c000000u | alu << 21 | 7u << 18 | (3u << 6 | reg) << 9 | r1;
}
static uint32_t movRegMem(unsigned reg, unsigned r1, unsigned alu) {
	return 0x1c000000u | alu << 21 | 7u << 18 | reg << 9 | r1;
}
static uint32_t movRegReg(unsigned from, unsigned to, unsigned alu) {
	return 0x1c000000u | alu << 21 | 7u << 18 | (6u << 6 | to) << 9 | from;
}
static uint32_t ldi(unsigned reg, uint32_t v) {
	return 0x40000000u | reg << 24 | (v & 0xffffff);
}
// lipl (0), lia (1), lib (2), lid (3).
static uint32_t li(unsigned which, uint32_t v) {
	return 0x38000000u | which << 24 | (v & 0xffffff);
}
// brif (0), bsif (2), rtif (5); invert for the condition's opposite.
static uint32_t branch(unsigned cond, unsigned subtype, int invert, uint32_t to) {
	return (invert ? 0xfc000000u : 0xbc000000u) | cond << 20 | subtype << 17 | to;
}
static uint32_t rep(unsigned n) {
	return 0x3c000000u | 2u << 17 | n;
}

static int failures;

static void check(const char* what, uint32_t got, uint32_t want) {
	if (got != want) {
		printf("FAIL %s: %08X, not %08X\n", what, got, want);
		failures++;
	}
}

// Loads a program and runs it an instruction at a time to `end`; the cycles it took.
static int run(const uint32_t* code, int n, uint16_t end) {
	memset(prog, 0, sizeof(prog));
	memcpy(prog, code, (size_t) n * sizeof(*code));
	mb86233Power();
	int cycles = 0;
	for (int guard = 0; cpu.pc != end && guard < 10000; guard++) {
		cpu.icount = 1;
		mb86233Run();
		cycles += 1 - cpu.icount;
	}
	return cycles;
}

static void arithmetic(void) {
	memset(ram, 0, sizeof(ram));
	ram[0] = 0x3fc00000;  // 1.5
	ram[1] = 0x40100000;  // 2.25
	ram[2] = 0x40800000;  // 4.0
	const uint32_t code[] = {
		movMemReg(0x00, D, 0),
		movMemReg(0x01, A, 0),
		movMemReg(0x02, B, 0),
		movRegReg(B0, B0, FADD),  // d = 1.5 + 2.25
		movRegMem(D, 0x10, 0),
		movRegReg(B0, B0, FML),   // p = 2.25 * 4
		movRegMem(P, 0x11, 0),
		movRegReg(B0, B0, FDVD),  // d = 3.75 / 2.25
		movRegMem(D, 0x12, 0),
		movRegReg(B0, B0, CFXD),  // d = 2 (rounded: m's rounding bits are 0)
		movRegMem(D, 0x13, 0),
		movRegReg(B0, B0, CXFD),  // d = 2.0
		movRegMem(D, 0x14, 0),
		movRegReg(B0, B0, FNED),  // d = -2.0
		movRegMem(D, 0x15, 0),
		movMemReg(0x01, D, FADD),  // the transfer writes d, then the float op: d = -2 + 2.25
		movRegMem(D, 0x16, 0),
		movMemReg(0x00, D, ADDD),  // the integer op writes d, then the transfer
		movRegMem(D, 0x17, 0),
	};
	int const cycles = run(code, sizeof(code) / sizeof(*code), sizeof(code) / sizeof(*code));
	check("fadd", ram[0x10], 0x40700000);
	check("fml", ram[0x11], 0x41100000);
	check("fdvd", ram[0x12], 0x3fd55555);
	check("cfxd", ram[0x13], 2);
	check("cxfd", ram[0x14], 0x40000000);
	check("fned", ram[0x15], 0xc0000000);
	check("float op after transfer", ram[0x16], 0x3e800000);
	check("transfer after integer op", ram[0x17], 0x3fc00000);
	check("arithmetic cycles", (uint32_t) cycles, 24);
}

static void flow(void) {
	memset(ram, 0, sizeof(ram));
	const uint32_t code[] = {
		/*  0 */ ldi(C0, 4),
		/*  1 */ li(1, 1),
		/*  2 */ li(3, 0),
		/*  3 */ movRegReg(B0, B0, ADDD),    // d += a, four times
		/*  4 */ branch(ZC0, 0, 0, 3),       // while c0 != 1, counting it down
		/*  5 */ movRegMem(D, 0x20, 0),
		/*  6 */ li(1, 4),
		/*  7 */ movRegReg(B0, B0, SUBD),    // d = 0
		/*  8 */ branch(ZRD, 0, 0, 10),
		/*  9 */ ldi(B0, 0x99),              // passed over
		/* 10 */ li(1, 1),
		/* 11 */ movRegReg(B0, B0, SUBD),    // d = -1
		/* 12 */ branch(GED, 0, 0, 14),      // not taken
		/* 13 */ ldi(B1, 0x77),
		/* 14 */ branch(LED, 0, 1, 16),      // not taken (d <= 0, inverted)
		/* 15 */ ldi(X0, 0x33),
		/* 16 */ branch(ALW, 2, 0, 20),      // call 20
		/* 17 */ ldi(X1, 0x44),
		/* 18 */ branch(ALW, 0, 0, 22),
		/* 19 */ 0,
		/* 20 */ ldi(I0, 0x11),
		/* 21 */ branch(ALW, 5, 0, 0),       // return
	};
	int const cycles = run(code, sizeof(code) / sizeof(*code), 22);
	check("counted loop", ram[0x20], 4);
	check("zrd taken", cpu.b0, 0);
	check("ged not taken", cpu.b1, 0x77);
	check("inverted led not taken", cpu.x0, 0x33);
	check("return", cpu.x1, 0x44);
	check("subroutine", cpu.i0, 0x11);
	check("d", cpu.d, 0xffffffff);
	check("sgd", cpu.st & (MB86233_SGD | MB86233_ZRD), MB86233_SGD);
	check("c0", cpu.c0, 1);
	check("flow cycles", (uint32_t) cycles, 26);
}

static void addressing(void) {
	memset(ram, 0, sizeof(ram));
	fifoStalls = 2;
	fifoValue = 0x12345678;
	const uint32_t code[] = {
		/*  0 */ ldi(I1, 1),
		/*  1 */ ldi(B1, 0x200),
		/*  2 */ li(1, 3),
		/*  3 */ li(3, 0),
		/*  4 */ rep(5),
		/*  5 */ movRegMem(A, 0x110, ADDD),  // [0x10 + b1 + x1] = a, x1 += i1; d += a: five times
		/*  6 */ movRegMem(D, 0x21, 0),
		/*  7 */ ldi(X1, 0x100),
		/*  8 */ movMemReg(0x1a0, B, 0),     // b = [x1]: the FIFO, empty twice
		/*  9 */ ldi(SFT, 4),
		/* 10 */ li(3, 0x123),
		/* 11 */ movRegReg(B0, B0, LSLD),
		/* 12 */ movRegMem(D, 0x22, 0),
		/* 13 */ li(3, 0xfffff0),
		/* 14 */ movRegReg(B0, B0, ASRD),
		/* 15 */ movRegMem(D, 0x23, 0),
		/* 16 */ ldi(AEXP, 0x80),            // a's exponent
		/* 17 */ movRegMem(AMANT, 0x24, 0),
		/* 18 */ li(0, 0xabcdef),            // p's low 24 bits
		/* 19 */ movRegMem(P, 0x25, 0),
	};
	int const cycles = run(code, sizeof(code) / sizeof(*code), sizeof(code) / sizeof(*code));
	for (int i = 0; i < 5; i++) {
		check("repeated store", ram[0x210 + i], 3);
	}
	check("past the repeats", ram[0x215], 0);
	check("repeated add", ram[0x21], 15);
	check("fifo read", cpu.b, 0x12345678);
	check("lsld", ram[0x22], 0x1230);
	check("asrd", ram[0x23], 0xffffffff);
	check("set_exp", cpu.a, 0x40000003);
	check("get_mant", ram[0x24], 3);
	check("lipl", ram[0x25], 0x00abcdef);
	check("addressing cycles", (uint32_t) cycles, 26);
}

int main(void) {
	arithmetic();
	flow();
	addressing();
	if (failures) {
		printf("%d failed\n", failures);
		return 1;
	}
	printf("mb86233: all passed\n");
	return 0;
}
