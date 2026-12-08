/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The i960 (src/cpu/i960) on its own: small programs, assembled here from the formats in Intel's 80960KB
// Programmer's Reference Manual (appendix B), and what each must leave in the registers and memory. The
// results were worked out by hand from the manual's descriptions of the instructions; the cycles are
// MAME's (the port charges what MAME's does). Where the port follows the manual rather than MAME
// (docs/OPEN-QUESTIONS.md), a test here says so: MAME's code fails it.

#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

// The memory: 1 MB of RAM (mirrored), but for a FIFO at one address that reads from one queue and writes
// to another, and stalls the processor at the accesses the test asks for.
enum { MEM_SIZE = 0x100000 };
enum { SAT = 0x1000, PRCB = 0x2000, INT_TAB = 0x3000, SYS_PROCS = 0x4000, INT_STACK = 0x8000, CODE = 0x10000,
	DATA = 0x20000, FIFO = 0x40000 };

static uint8_t mem[MEM_SIZE];
static uint32_t fifoIn[16], fifoOut[16];
static int fifoInStall[16], fifoOutStall[16];  // stalls before each access (each counts down)
static int fifoInPos, fifoOutPos, acks;

static jmp_buf fatalJump;
static char fatalText[200];

static uint32_t read32(uint32_t a);
static void write32(uint32_t a, uint32_t v);

#define I960_FETCH(a) read32(a)
#define I960_READ8(a) mem[(a) & (MEM_SIZE - 1)]
#define I960_READ16(a) (uint16_t) (mem[(a) & (MEM_SIZE - 1)] | mem[((a) + 1) & (MEM_SIZE - 1)] << 8)
#define I960_READ32(a) read32(a)
#define I960_WRITE8(a, v) (mem[(a) & (MEM_SIZE - 1)] = (uint8_t) (v))
#define I960_WRITE16(a, v) (mem[(a) & (MEM_SIZE - 1)] = (uint8_t) (v), mem[((a) + 1) & (MEM_SIZE - 1)] = (uint8_t) ((v) >> 8))
#define I960_WRITE32(a, v) write32(a, v)
#define I960_BURST(a) ((a) != FIFO)
#define I960_FATAL(...) (snprintf(fatalText, sizeof(fatalText), __VA_ARGS__), longjmp(fatalJump, 1))
#define I960_IRQ_ACK(line) (acks++)
static struct I960 i960;
#include "i960.inc"

static uint32_t read32(uint32_t a) {
	if (a == FIFO) {
		if (fifoInStall[fifoInPos] > 0) {
			fifoInStall[fifoInPos]--;
			i960Stall();
			return 0xdeadbeef;
		}
		return fifoIn[fifoInPos++ & 15];
	}
	a &= MEM_SIZE - 1;
	return (uint32_t) mem[a] | (uint32_t) mem[(a + 1) & (MEM_SIZE - 1)] << 8 |
		(uint32_t) mem[(a + 2) & (MEM_SIZE - 1)] << 16 | (uint32_t) mem[(a + 3) & (MEM_SIZE - 1)] << 24;
}

static void write32(uint32_t a, uint32_t v) {
	if (a == FIFO) {
		if (fifoOutStall[fifoOutPos] > 0) {
			fifoOutStall[fifoOutPos]--;
			i960Stall();
			return;
		}
		fifoOut[fifoOutPos++ & 15] = v;
		return;
	}
	for (int i = 0; i < 4; i++) {
		mem[(a + (uint32_t) i) & (MEM_SIZE - 1)] = (uint8_t) (v >> (8 * i));
	}
}

// ---- An assembler

// The registers: r0 to r15 (r0 PFP, r1 SP, r2 RIP), g0 to g15 (g15 FP).
#define R(n) (n)
#define G(n) (16 + (n))
// Or'd into an operand: a literal (0 to 31), or for a floating-point operand fp0 to fp3, +0.0 (0x10)
// or +1.0 (0x16).
enum { LIT = 0x100, F0 = 0x10, F1 = 0x16 };

// REG: a 12-bit opcode (0x591 addi), src1 and src2 (registers or literals), src/dst.
static uint32_t reg(unsigned op, unsigned src1, unsigned src2, unsigned dst) {
	return (op >> 4) << 24 | (dst & 0x1f) << 19 | (src2 & 0x1f) << 14 | ((dst & LIT) ? 1u << 13 : 0) |
		((src2 & LIT) ? 1u << 12 : 0) | ((src1 & LIT) ? 1u << 11 : 0) | (op & 0xf) << 7 | (src1 & 0x1f);
}
// COBR: src1 (a register or a literal), src2, and the branch's displacement in bytes from this instruction.
static uint32_t cobr(unsigned op, unsigned src1, unsigned src2, int disp) {
	return op << 24 | (src1 & 0x1f) << 19 | (src2 & 0x1f) << 14 | ((src1 & LIT) ? 1u << 13 : 0) |
		((uint32_t) disp & 0x1ffc);
}
// CTRL: the displacement in bytes from this instruction.
static uint32_t ctrl(unsigned op, int disp) {
	return op << 24 | ((uint32_t) disp & 0xfffffc);
}
// MEMA: offset (abase < 0), or (abase) + offset.
static uint32_t mema(unsigned op, unsigned reg, int abase, unsigned offset) {
	return op << 24 | reg << 19 | (abase >= 0 ? (unsigned) abase << 14 | 1u << 13 : 0) | (offset & 0xfff);
}
// MEMB: modes 4 (abase), 5 (IP + displacement + 8), 7 (abase + index * 2^scale), 0xc (displacement),
// 0xd (abase + displacement), 0xe (index * 2^scale + displacement), 0xf (all three). The displacement is
// the next word, for 5 and 0xc to 0xf.
static uint32_t memb(unsigned op, unsigned reg, unsigned abase, unsigned mode, unsigned scale, unsigned index) {
	return op << 24 | reg << 19 | abase << 14 | mode << 10 | scale << 7 | index;
}
#define LDA_WORD(reg, v) memb(0x8c, reg, 0, 0xc, 0, 0), (uint32_t) (v)  // lda v, reg (two words)

// The opcodes.
enum { NOTBIT = 0x580, AND = 0x581, ANDNOT = 0x582, SETBIT = 0x583, XOR = 0x586, OR = 0x587, NOR = 0x588,
	NOT = 0x58a, CLRBIT = 0x58c, NAND = 0x58e, ALTERBIT = 0x58f, ADDO = 0x590, SUBO = 0x592, SHRO = 0x598,
	SHRDI = 0x59a, SHRI = 0x59b, SHLO = 0x59c, ROTATE = 0x59d, CMPO = 0x5a0, CMPI = 0x5a1, CONCMPI = 0x5a3,
	CMPINCO = 0x5a4, CMPDECI = 0x5a7, SCANBYTE = 0x5ac, CHKBIT = 0x5ae, ADDC = 0x5b0, SUBC = 0x5b2,
	MOV = 0x5cc, MOVL = 0x5dc, MOVQ = 0x5fc, SYNMOV = 0x600, SPANBIT = 0x640, SCANBIT = 0x641, DMOVT = 0x644,
	MODAC = 0x645, MODPC = 0x655, CALLS = 0x660, FLUSHREG = 0x66d, EMUL = 0x670, EDIV = 0x671, CVTIR = 0x674,
	CMPR = 0x685, SQRTR = 0x688, CVTRI = 0x6c0, CVTZRI = 0x6c2, MOVR = 0x6c9, MOVRL = 0x6d9, MULO = 0x701,
	REMO = 0x708, DIVO = 0x70b, MULI = 0x741, REMI = 0x748, MODI = 0x749, DIVI = 0x74b, DIVR = 0x78b,
	MULR = 0x78c, SUBR = 0x78d, ADDR = 0x78f };
enum { B = 0x08, CALL = 0x09, RET = 0x0a, BAL = 0x0b, BE = 0x12, BNE = 0x15, TESTNO = 0x20, TESTG = 0x21,
	TESTE = 0x22, TESTL = 0x24, TESTNE = 0x25, BBC = 0x30, CMPOBG = 0x31, BBS = 0x37, CMPIBE = 0x3a,
	CMPIBL = 0x3c, CMPIBNE = 0x3d };
enum { LDOB = 0x80, STOB = 0x82, BX = 0x84, LDOS = 0x88, STOS = 0x8a, LDA = 0x8c, LD = 0x90, ST = 0x92,
	LDL = 0x98, STL = 0x9a, LDT = 0xa0, STT = 0xa2, LDQ = 0xb0, STQ = 0xb2, LDIB = 0xc0, LDIS = 0xc8,
	STIS = 0xca };

// ---- Running

static int failures;

static void check(const char* what, uint32_t got, uint32_t want) {
	if (got != want) {
		printf("FAIL %s: %08X, not %08X\n", what, got, want);
		failures++;
	}
}

// The memory as each test starts: the system address table, the processor control block, the interrupt
// table and stack, the system procedure table; the reset vector to CODE.
static void setup(void) {
	memset(mem, 0, sizeof(mem));
	memset(fifoInStall, 0, sizeof(fifoInStall));
	memset(fifoOutStall, 0, sizeof(fifoOutStall));
	fifoInPos = fifoOutPos = acks = 0;
	write32(0, SAT);
	write32(4, PRCB);
	write32(12, CODE);
	write32(PRCB + 20, INT_TAB);
	write32(PRCB + 24, INT_STACK);
	write32(SAT + 152, SYS_PROCS);
}

static void put(uint32_t at, const uint32_t* words, size_t n) {
	for (size_t i = 0; i < n; i++) {
		write32(at + 4 * (uint32_t) i, words[i]);
	}
}
#define PUT(at, words) put(at, words, sizeof(words) / sizeof(*(words)))

// Runs an instruction at a time to stop: the cycles it took, or -1 if it stopped at I960_FATAL (or ran
// too long).
static int runTo(uint32_t stop) {
	static int cycles;
	cycles = 0;
	if (setjmp(fatalJump)) {
		return -1;
	}
	for (int guard = 0; i960.IP != stop; guard++) {
		if (guard == 100000) {
			snprintf(fatalText, sizeof(fatalText), "ran on at %08X", i960.IP);
			return -1;
		}
		i960.icount = 0;
		cycles += 1 - i960Run(1);
	}
	return cycles;
}

static void runOrFail(const char* what, uint32_t stop) {
	if (runTo(stop) < 0) {
		printf("FAIL %s: stopped: %s", what, fatalText);
		failures++;
	}
}

// ---- The tests

static void integer(void) {
	setup();
	const uint32_t code[] = {
		mema(LDA, G(0), -1, 0x123),            // g0 = 0x123
		LDA_WORD(G(1), 0x7fffffff),
		reg(ADDO, G(0), G(1), G(2)),           // g2 = g1 + g0
		reg(SUBO, LIT | 1, G(0), G(3)),        // g3 = g0 - 1
		reg(MULO, G(0), G(0), G(4)),
		reg(DIVO, LIT | 10, G(4), G(5)),       // g5 = g4 / 10
		reg(REMO, LIT | 10, G(4), G(6)),
		reg(SHLO, LIT | 4, G(0), G(7)),
		reg(SHRO, LIT | 31, G(2), G(8)),
		reg(SUBO, LIT | 7, LIT | 0, G(9)),     // g9 = -7
		reg(SHRI, LIT | 1, G(9), G(10)),       // an arithmetic shift: -4
		reg(SHRDI, LIT | 1, G(9), G(11)),      // a division, toward 0: -3
		reg(ROTATE, LIT | 28, G(0), G(12)),
		reg(MODI, LIT | 3, G(9), G(13)),       // -7 modulo 3: 2, the divisor's sign
		reg(REMI, LIT | 3, G(9), G(14)),       // -7 remainder 3: -1, the dividend's
		reg(DIVI, LIT | 3, G(9), R(4)),        // -2
		reg(MODI, G(9), LIT | 10, R(5)),       // 10 modulo -7: -4
		reg(MULI, G(9), G(9), R(6)),
		reg(AND, LIT | 15, G(0), R(7)),
		reg(ANDNOT, LIT | 15, G(0), R(8)),     // g0 & ~15
		reg(OR, LIT | 12, G(0), R(9)),
		reg(XOR, G(0), G(7), R(10)),
		reg(NOTBIT, LIT | 0, G(0), R(11)),
		reg(SETBIT, LIT | 31, G(0), R(12)),
		reg(CLRBIT, LIT | 8, G(0), R(13)),
		reg(NOT, G(0), 0, R(14)),
		LDA_WORD(R(15), 0x40000000),
		reg(SUBO, LIT | 3, LIT | 0, R(3)),     // r3 = -3
		// 0x40000000 modulo -3: -2. The product of the two is past 32 bits, and its low 32 positive: MAME
		// tests its sign there, and leaves 1.
		reg(MODI, R(3), R(15), R(3)),
	};
	PUT(CODE, code);
	i960Reset();
	runOrFail("integer", CODE + sizeof(code));
	check("lda offset", i960.r[G(0)], 0x123);
	check("lda displacement", i960.r[G(1)], 0x7fffffff);
	check("addo", i960.r[G(2)], 0x80000122);
	check("subo", i960.r[G(3)], 0x122);
	check("mulo", i960.r[G(4)], 0x14ac9);
	check("divo", i960.r[G(5)], 8468);
	check("remo", i960.r[G(6)], 1);
	check("shlo", i960.r[G(7)], 0x1230);
	check("shro", i960.r[G(8)], 1);
	check("subo from a literal", i960.r[G(9)], 0xfffffff9);
	check("shri", i960.r[G(10)], 0xfffffffc);
	check("shrdi", i960.r[G(11)], 0xfffffffd);
	check("rotate", i960.r[G(12)], 0x30000012);
	check("modi", i960.r[G(13)], 2);
	check("remi", i960.r[G(14)], 0xffffffff);
	check("divi", i960.r[R(4)], 0xfffffffe);
	check("modi by a negative", i960.r[R(5)], 0xfffffffc);
	check("muli", i960.r[R(6)], 49);
	check("and", i960.r[R(7)], 3);
	check("andnot", i960.r[R(8)], 0x120);
	check("or", i960.r[R(9)], 0x12f);
	check("xor", i960.r[R(10)], 0x1313);
	check("notbit", i960.r[R(11)], 0x122);
	check("setbit", i960.r[R(12)], 0x80000123);
	check("clrbit", i960.r[R(13)], 0x23);
	check("not", i960.r[R(14)], 0xfffffedc);
	check("modi, the product past 32 bits", i960.r[R(3)], 0xfffffffe);
}

// The manual's example of a 64-bit add (addc), and a 64-bit subtract (subc: src2 - src1 - 1 + the carry,
// a carry set being no borrow). MAME's addc never sets the carry, and its subc subtracts the carry.
static void carry(void) {
	setup();
	const uint32_t code[] = {
		reg(SUBO, LIT | 1, LIT | 0, G(0)),     // g1:g0 = 0x1_ffffffff
		mema(LDA, G(1), -1, 1),
		mema(LDA, G(2), -1, 1),                // g3:g2 = 0x2_00000001
		mema(LDA, G(3), -1, 2),
		reg(CMPO, LIT | 1, LIT | 0, 0),        // the carry clear
		reg(ADDC, G(0), G(2), G(0)),           // the low words: 0, a carry
		reg(MODAC, LIT | 0, LIT | 0, G(4)),    // the arithmetic controls, unchanged
		reg(ADDC, G(1), G(3), G(1)),           // the high words: 4
		reg(MODAC, LIT | 0, LIT | 0, G(5)),
		mema(LDA, G(6), -1, 5),                // g6:g7 = 0x5_00000000
		mema(LDA, G(7), -1, 0),
		mema(LDA, G(8), -1, 1),                // g9:g8 = 0x1_00000001
		mema(LDA, G(9), -1, 1),
		reg(CMPO, LIT | 0, LIT | 0, 0),        // the carry set: no borrow
		reg(SUBC, G(8), G(7), G(7)),           // 0 - 1: 0xffffffff, a borrow
		reg(SUBC, G(9), G(6), G(6)),           // 5 - 1 - the borrow: 3, no borrow
		reg(MODAC, LIT | 0, LIT | 0, G(10)),
		LDA_WORD(G(11), 0x7fffffff),
		reg(CMPO, LIT | 1, LIT | 0, 0),
		reg(ADDC, LIT | 1, G(11), G(12)),      // an integer overflow
		reg(MODAC, LIT | 0, LIT | 0, G(13)),
	};
	PUT(CODE, code);
	i960Reset();
	runOrFail("carry", CODE + sizeof(code));
	check("addc low", i960.r[G(0)], 0);
	check("addc low's carry", i960.r[G(4)] & 7, 2);
	check("addc high", i960.r[G(1)], 4);
	check("addc high's carry", i960.r[G(5)] & 7, 0);
	check("subc low", i960.r[G(7)], 0xffffffff);
	check("subc high", i960.r[G(6)], 3);
	check("subc high's carry", i960.r[G(10)] & 7, 2);
	check("addc overflow", i960.r[G(12)], 0x80000000);
	check("addc overflow's condition", i960.r[G(13)] & 7, 1);
}

static void branches(void) {
	setup();
	const uint32_t code[] = {
		/* 0x00 */ mema(LDA, G(0), -1, 5),
		/* 0x04 */ mema(LDA, G(1), -1, 0),
		/* 0x08 */ reg(ADDO, LIT | 1, G(1), G(1)),     // g1 counts to 5
		/* 0x0c */ cobr(CMPIBL, G(1), G(0), -4),       // while g1 < g0
		/* 0x10 */ cobr(BBS, LIT | 2, G(0), 8),        // bit 2 of 5: set
		/* 0x14 */ mema(LDA, G(2), -1, 0x99),
		/* 0x18 */ cobr(BBC, LIT | 1, G(0), 8),        // bit 1: clear
		/* 0x1c */ mema(LDA, G(3), -1, 0x98),
		/* 0x20 */ reg(CMPO, G(0), G(1), 0),           // equal
		/* 0x24 */ cobr(TESTE, G(4), 0, 0),
		/* 0x28 */ cobr(TESTL, G(5), 0, 0),
		/* 0x2c */ ctrl(BNE, 8),                       // not taken
		/* 0x30 */ mema(LDA, G(6), -1, 0x11),
		/* 0x34 */ ctrl(BE, 8),                        // taken
		/* 0x38 */ mema(LDA, G(7), -1, 0x22),
		/* 0x3c */ ctrl(BAL, 8),                       // g14 = 0x40
		/* 0x40 */ ctrl(B, 12),
		/* 0x44 */ mema(LDA, G(8), -1, 0x33),
		/* 0x48 */ memb(BX, 0, G(14), 4, 0, 0),        // back to 0x40
		/* 0x4c */ reg(SUBO, LIT | 1, LIT | 0, G(9)),  // -1
		/* 0x50 */ reg(CMPI, G(9), LIT | 0, 0),        // less
		/* 0x54 */ cobr(TESTL, G(10), 0, 0),
		/* 0x58 */ reg(CMPO, G(9), LIT | 0, 0),        // greater, as an ordinal
		/* 0x5c */ cobr(TESTG, G(11), 0, 0),
		/* 0x60 */ reg(CONCMPI, LIT | 3, G(0), 0),     // not less before: 3 <= 5, equal (010)
		/* 0x64 */ cobr(TESTE, G(12), 0, 0),
		/* 0x68 */ cobr(CMPOBG, LIT | 7, G(0), 8),     // 7 > 5
		/* 0x6c */ mema(LDA, G(13), -1, 0x44),
		/* 0x70 */ reg(CHKBIT, LIT | 0, G(0), 0),      // set: 010
		/* 0x74 */ reg(ALTERBIT, LIT | 4, G(0), R(4)), // the condition's bit 1 set: bit 4 set
		/* 0x78 */ reg(SCANBIT, G(0), 0, R(5)),        // the highest bit set: 2
		/* 0x7c */ reg(SPANBIT, G(9), 0, R(6)),        // no bit clear: -1, the condition 000
		/* 0x80 */ cobr(TESTNO, R(7), 0, 0),
		/* 0x84 */ LDA_WORD(R(8), 0x12345678),
		/* 0x8c */ LDA_WORD(R(9), 0x00ff5600),
		/* 0x94 */ reg(SCANBYTE, R(9), R(8), 0),       // their second bytes are the same
		/* 0x98 */ cobr(TESTE, R(10), 0, 0),
		/* 0x9c */ reg(CMPINCO, LIT | 5, G(0), R(11)), // equal; r11 = 6
		/* 0xa0 */ cobr(TESTNE, R(12), 0, 0),
		/* 0xa4 */ reg(CMPDECI, LIT | 6, G(0), R(13)), // greater; r13 = 4
		/* 0xa8 */ cobr(TESTG, R(14), 0, 0),
	};
	PUT(CODE, code);
	i960Reset();
	runOrFail("branches", CODE + sizeof(code));
	check("loop", i960.r[G(1)], 5);
	check("bbs", i960.r[G(2)], 0);
	check("bbc", i960.r[G(3)], 0);
	check("teste", i960.r[G(4)], 1);
	check("testl", i960.r[G(5)], 0);
	check("bne not taken", i960.r[G(6)], 0x11);
	check("be taken", i960.r[G(7)], 0);
	check("bal", i960.r[G(14)], CODE + 0x40);
	check("bal's subroutine", i960.r[G(8)], 0x33);
	check("cmpi", i960.r[G(10)], 1);
	check("cmpo", i960.r[G(11)], 1);
	check("concmpi", i960.r[G(12)], 1);
	check("cmpobg", i960.r[G(13)], 0);
	check("alterbit", i960.r[R(4)], 0x15);
	check("scanbit", i960.r[R(5)], 2);
	check("spanbit", i960.r[R(6)], 0xffffffff);
	check("testno", i960.r[R(7)], 1);
	check("scanbyte", i960.r[R(10)], 1);
	check("cmpinco", i960.r[R(11)], 6);
	check("cmpinco's condition", i960.r[R(12)], 0);
	check("cmpdeci", i960.r[R(13)], 4);
	check("cmpdeci's condition", i960.r[R(14)], 1);
}

static void addressing(void) {
	setup();
	write32(DATA + 0x00, 0x8a7b6c5d);
	write32(DATA + 0x04, 0xc3d2e1f0);
	write32(DATA + 0x10, 0x10101010);
	write32(DATA + 0x14, 0x20202020);
	write32(DATA + 0x18, 0x30303030);
	for (uint32_t i = 0; i < 4; i++) {
		write32(DATA + 0x20 + 4 * i, 0x41 + i);
	}
	const uint32_t code[] = {
		/* 0x00 */ LDA_WORD(G(0), DATA),
		/* 0x08 */ mema(LDA, G(1), -1, 8),
		/* 0x0c */ mema(LDA, G(2), G(0), 0x10),             // (abase) + offset
		/* 0x10 */ memb(LDA, G(3), G(0), 4, 0, 0),          // (abase)
		/* 0x14 */ memb(LDA, G(4), G(0), 7, 2, G(1)),       // (abase) + (index) * 4
		/* 0x18 */ memb(LDA, G(5), G(0), 0xd, 0, 0), 0x100, // (abase) + displacement
		/* 0x20 */ memb(LDA, G(6), 0, 0xe, 1, G(1)), 0x200, // (index) * 2 + displacement
		/* 0x28 */ memb(LDA, G(7), G(0), 0xf, 4, G(1)), 0x300,
		/* 0x30 */ memb(LDA, G(8), 0, 5, 0, 0), 0x40,       // this instruction + 8 + displacement
		/* 0x38 */ mema(LD, G(9), G(0), 4),
		/* 0x3c */ mema(LDOB, G(10), G(0), 2),
		/* 0x40 */ mema(LDIB, G(11), G(0), 3),
		/* 0x44 */ mema(LDOS, G(12), G(0), 6),
		/* 0x48 */ mema(LDIS, G(13), G(0), 6),
		/* 0x4c */ mema(LD, G(14), G(0), 1),                // a word not aligned
		/* 0x50 */ memb(LDL, R(4), G(0), 4, 0, 0),
		/* 0x54 */ mema(LDT, R(8), G(0), 0x10),
		/* 0x58 */ mema(LDQ, R(12), G(0), 0x20),
		/* 0x5c */ mema(STOB, G(1), G(0), 0x40),
		/* 0x60 */ mema(STOS, G(9), G(0), 0x42),
		/* 0x64 */ mema(ST, G(9), G(0), 0x45),
		/* 0x68 */ mema(STL, R(4), G(0), 0x50),
		/* 0x6c */ mema(STT, R(8), G(0), 0x60),
		/* 0x70 */ mema(STQ, R(12), G(0), 0x70),
		/* 0x74 */ mema(STIS, G(13), G(0), 0x80),
	};
	PUT(CODE, code);
	i960Reset();
	runOrFail("addressing", CODE + sizeof(code));
	check("mema abase", i960.r[G(2)], DATA + 0x10);
	check("memb abase", i960.r[G(3)], DATA);
	check("memb abase index", i960.r[G(4)], DATA + 32);
	check("memb abase displacement", i960.r[G(5)], DATA + 0x100);
	check("memb index displacement", i960.r[G(6)], 0x210);
	check("memb all", i960.r[G(7)], DATA + 0x300 + 128);
	check("memb ip", i960.r[G(8)], CODE + 0x30 + 8 + 0x40);
	check("ld", i960.r[G(9)], 0xc3d2e1f0);
	check("ldob", i960.r[G(10)], 0x7b);
	check("ldib", i960.r[G(11)], 0xffffff8a);
	check("ldos", i960.r[G(12)], 0xc3d2);
	check("ldis", i960.r[G(13)], 0xffffc3d2);
	check("ld unaligned", i960.r[G(14)], 0xf08a7b6c);
	check("ldl 0", i960.r[R(4)], 0x8a7b6c5d);
	check("ldl 1", i960.r[R(5)], 0xc3d2e1f0);
	check("ldt 2", i960.r[R(10)], 0x30303030);
	check("ldq 0", i960.r[R(12)], 0x41);
	check("ldq 3", i960.r[R(15)], 0x44);
	check("stob and stos", read32(DATA + 0x40), 0xe1f00008);
	check("st unaligned 0", read32(DATA + 0x44), 0xd2e1f000);
	check("st unaligned 1", read32(DATA + 0x48), 0x000000c3);
	check("stl", read32(DATA + 0x54), 0xc3d2e1f0);
	check("stt", read32(DATA + 0x68), 0x30303030);
	check("stq", read32(DATA + 0x7c), 0x44);
	check("stis", read32(DATA + 0x80), 0x0000c3d2);
}

// A function that calls itself six deep, each call's local r4 its depth, the depths gathered on the way
// out (g1 = g1 * 8 + r4): four calls keep the caller's registers on the chip, the fifth and sixth put
// them in their frames. With flush, the sixth flushes the registers on the chip to their frames
// (flushreg) before it returns, so that every return reads them from memory. Then a call through the
// system procedure table (calls).
static void calls(bool flush) {
	setup();
	const uint32_t main[] = {
		/* 0x00 */ mema(LDA, G(0), -1, 0),
		/* 0x04 */ mema(LDA, G(1), -1, 0),
		/* 0x08 */ mema(LDA, R(4), -1, 0x100),
		/* 0x0c */ ctrl(CALL, 0x14),
		/* 0x10 */ reg(MOV, R(4), 0, G(2)),
		/* 0x14 */ reg(CALLS, LIT | 2, 0, 0),
		/* 0x18 */ ctrl(B, 0x4c - 0x18),
	};
	const uint32_t f[] = {
		/* 0x20 */ reg(ADDO, LIT | 1, G(0), G(0)),
		/* 0x24 */ reg(MOV, G(0), 0, R(4)),
		/* 0x28 */ cobr(CMPIBE, LIT | 6, G(0), 8),
		/* 0x2c */ ctrl(CALL, -0xc),
		/* 0x30 */ reg(SHLO, LIT | 3, G(1), G(1)),
		/* 0x34 */ reg(ADDO, R(4), G(1), G(1)),
		/* 0x38 */ ctrl(RET, 0),
	};
	const uint32_t fFlush[] = {
		/* 0x20 */ reg(ADDO, LIT | 1, G(0), G(0)),
		/* 0x24 */ reg(MOV, G(0), 0, R(4)),
		/* 0x28 */ cobr(CMPIBNE, LIT | 6, G(0), 0xc),
		/* 0x2c */ reg(FLUSHREG, 0, 0, 0),
		/* 0x30 */ ctrl(B, 8),
		/* 0x34 */ ctrl(CALL, -0x14),
		/* 0x38 */ reg(SHLO, LIT | 3, G(1), G(1)),
		/* 0x3c */ reg(ADDO, R(4), G(1), G(1)),
		/* 0x40 */ ctrl(RET, 0),
	};
	const uint32_t g[] = {
		/* 0x44 */ mema(LDA, G(3), -1, 0x77),
		/* 0x48 */ ctrl(RET, 0),
	};
	PUT(CODE, main);
	if (flush) {
		PUT(CODE + 0x20, fFlush);
	} else {
		PUT(CODE + 0x20, f);
	}
	PUT(CODE + 0x44, g);
	write32(SYS_PROCS + 48 + 2 * 4, CODE + 0x44);
	i960Reset();
	char what[40];
	snprintf(what, sizeof(what), flush ? "calls, flushed" : "calls");
	runOrFail(what, CODE + 0x4c);
	check("depth", i960.r[G(0)], 6);
	check("locals on the way out", i960.r[G(1)], 0654321);
	check("main's local", i960.r[G(2)], 0x100);
	check("calls", i960.r[G(3)], 0x77);
	check("FP", i960.r[I960_FP], INT_STACK);
	check("SP", i960.r[I960_SP], INT_STACK + 64);
	check("cache", (uint32_t) i960.rcachePos, 0);
	// The frames at depths 4 and 5, put in memory by the calls from them: PFP, SP, RIP and r4.
	check("frame 4 PFP", read32(INT_STACK + 4 * 64), INT_STACK + 3 * 64);
	check("frame 4 SP", read32(INT_STACK + 4 * 64 + 4), INT_STACK + 5 * 64);
	check("frame 4 RIP", read32(INT_STACK + 4 * 64 + 8), CODE + (flush ? 0x38 : 0x30));
	check("frame 4 r4", read32(INT_STACK + 4 * 64 + 16), 4);
	check("frame 5 r4", read32(INT_STACK + 5 * 64 + 16), 5);
	// main's frame and the first's, flushed from the chip
	check("main's frame r4", read32(INT_STACK + 16), flush ? 0x100 : 0);
	check("frame 1 r4", read32(INT_STACK + 64 + 16), flush ? 1 : 0);
}

// An interrupt that waits in the table (the processor's priority is 31 from reset) until modpc lowers
// the priority to 0; another, of a higher priority, taken at once in the first's handler. The handlers
// read what the processor saved in the frame, and the processor's priority: the interrupt's (MAME's ors
// the second's into the first's).
static void interrupts(void) {
	setup();
	write32(DATA, 0x00006252);                          // the interrupt control register: lines 0 and 1
	write32(INT_TAB + 36 + (0x52 - 8) * 4, CODE + 0x100);  // the handlers
	write32(INT_TAB + 36 + (0x62 - 8) * 4, CODE + 0x140);
	const uint32_t main[] = {
		/* 0x00 */ LDA_WORD(G(0), 0xff000004),
		/* 0x08 */ LDA_WORD(G(1), DATA),
		/* 0x10 */ reg(SYNMOV, G(0), G(1), 0),
		/* 0x14 */ LDA_WORD(G(2), 0x001f0000),
		/* 0x1c */ mema(LDA, G(3), -1, 0),
		/* 0x20 */ reg(MODPC, LIT | 0, G(2), G(3)),       // the priority to 0; g3 = the PC
		/* 0x24 */ mema(LDA, G(4), -1, 0x11),
		/* 0x28 */ mema(LDA, G(5), -1, 0x12),
		/* 0x2c */ mema(LDA, G(6), -1, 0x13),
	};
	const uint32_t handler1[] = {
		/* 0x100 */ memb(LD, G(7), I960_FP, 0xd, 0, 0), (uint32_t) -8,   // the vector - 8
		/* 0x108 */ reg(MODPC, LIT | 0, LIT | 0, G(8)),                 // the PC
		/* 0x10c */ memb(LD, G(9), I960_FP, 0xd, 0, 0), (uint32_t) -16,  // the PC interrupted
		/* 0x114 */ ctrl(RET, 0),
	};
	const uint32_t handler2[] = {
		/* 0x140 */ mema(LDA, G(10), -1, 0x21),
		/* 0x144 */ memb(LD, G(11), I960_FP, 0xd, 0, 0), (uint32_t) -16,
		/* 0x14c */ reg(MODPC, LIT | 0, LIT | 0, G(12)),
		/* 0x150 */ ctrl(RET, 0),
	};
	PUT(CODE, main);
	PUT(CODE + 0x100, handler1);
	PUT(CODE + 0x140, handler2);
	i960Reset();
	runOrFail("interrupts to modpc", CODE + 0x20);
	i960SetInput(I960_IRQ0, 1);
	check("pending priority", read32(INT_TAB), 1u << 10);
	check("pending vector", read32(INT_TAB + 4 + 8), 1u << 18);
	runOrFail("interrupts after modpc", CODE + 0x108);  // in the first handler
	i960SetInput(I960_IRQ1, 1);
	runOrFail("interrupts to the end", CODE + sizeof(main));
	check("modpc", i960.r[G(3)], 0x001f2002);
	check("back from the first", i960.r[G(4)], 0x11);
	check("back from the second", i960.r[G(5)], 0x12);
	check("the end", i960.r[G(6)], 0x13);
	check("vector saved", i960.r[G(7)], 0x52 - 8);
	check("PC in the handler", i960.r[G(8)], 0x000a2002);
	check("PC saved", i960.r[G(9)], 0x00002002);
	check("the second's handler", i960.r[G(10)], 0x21);
	check("PC saved, second", i960.r[G(11)], 0x000a2002);
	check("PC in the second handler", i960.r[G(12)], 0x000c2002);
	check("pending priority taken", read32(INT_TAB), 0);
	check("pending vector taken", read32(INT_TAB + 12), 0);
	check("PC restored", i960.PC, 0x00002002);
	check("FP restored", i960.r[I960_FP], INT_STACK);
	check("interrupts acknowledged", (uint32_t) acks, 2);
}

// Loads and stores at a FIFO (one address, MAME's regions without BURST), which stalls the processor
// part way: each goes on from the word it stalled at.
static void stalls(void) {
	setup();
	for (int i = 0; i < 8; i++) {
		fifoIn[i] = 0x100 + (uint32_t) i;
	}
	fifoInStall[2] = 2;  // ldq's third word, twice
	fifoInStall[4] = 1;  // ld
	fifoInStall[6] = 1;  // ldt's second word
	fifoOutStall[1] = 1; // stq's second word
	for (uint32_t i = 0; i < 4; i++) {
		write32(DATA + 4 * i, 0x200 + i);
	}
	const uint32_t code[] = {
		/* 0x00 */ LDA_WORD(G(0), FIFO),
		/* 0x08 */ LDA_WORD(G(1), DATA),
		/* 0x10 */ memb(LDQ, G(4), G(0), 4, 0, 0),
		/* 0x14 */ memb(LD, G(8), G(0), 4, 0, 0),
		/* 0x18 */ memb(LDQ, R(4), G(1), 0xd, 0, 0), 0,
		/* 0x20 */ memb(STQ, G(4), G(0), 4, 0, 0),
		/* 0x24 */ memb(LDT, R(8), G(0), 0xd, 0, 0), 0,
	};
	PUT(CODE, code);
	i960Reset();
	runOrFail("stalls", CODE + sizeof(code));
	check("ldq 0", i960.r[G(4)], 0x100);
	check("ldq 2, stalled", i960.r[G(6)], 0x102);
	check("ldq 3", i960.r[G(7)], 0x103);
	check("ld, stalled", i960.r[G(8)], 0x104);
	check("ldq from RAM", i960.r[R(7)], 0x203);
	check("stq 0", fifoOut[0], 0x100);
	check("stq 1, stalled", fifoOut[1], 0x101);
	check("stq 3", fifoOut[3], 0x103);
	check("stq's writes", (uint32_t) fifoOutPos, 4);
	check("ldt 0", i960.r[R(8)], 0x105);
	check("ldt 1, stalled", i960.r[R(9)], 0x106);
	check("ldt 2", i960.r[R(10)], 0x107);
	check("FIFO reads", (uint32_t) fifoInPos, 8);
}

// Floating point: the floating-point registers and literals, conversions by the rounding modes (to the
// nearest, ties to even, where MAME's rounds them away from 0), compares.
static void floating(void) {
	setup();
	const uint32_t code[] = {
		/* 0x00 */ reg(CVTIR, LIT | 3, 0, LIT | 0),            // fp0 = 3.0
		/* 0x04 */ reg(CVTIR, LIT | 2, 0, LIT | 1),            // fp1 = 2.0
		/* 0x08 */ reg(DIVR, LIT | 1, LIT | 0, LIT | 2),       // fp2 = fp0 / fp1
		/* 0x0c */ reg(MOVR, LIT | 2, 0, G(0)),
		/* 0x10 */ reg(MOVRL, LIT | 2, 0, G(2)),
		/* 0x14 */ reg(CVTRI, LIT | 2, 0, G(4)),               // 1.5: 2
		/* 0x18 */ reg(ADDR, LIT | 2, LIT | F1, LIT | 3),      // fp3 = 1.0 + 1.5
		/* 0x1c */ reg(CVTRI, LIT | 3, 0, G(5)),               // 2.5: 2
		/* 0x20 */ reg(CVTZRI, LIT | 3, 0, G(6)),
		/* 0x24 */ reg(SUBR, LIT | 3, LIT | F0, LIT | 3),      // fp3 = 0.0 - 2.5
		/* 0x28 */ reg(CVTZRI, LIT | 3, 0, G(7)),
		/* 0x2c */ reg(CVTRI, LIT | 3, 0, G(8)),               // -2.5: -2
		/* 0x30 */ LDA_WORD(R(4), 0xc0000000),
		/* 0x38 */ LDA_WORD(R(5), 0x40000000),
		/* 0x40 */ reg(MODAC, R(4), R(5), R(6)),               // rounding down
		/* 0x44 */ reg(CVTRI, LIT | 3, 0, G(9)),
		/* 0x48 */ reg(CVTRI, LIT | 2, 0, G(10)),
		/* 0x4c */ reg(CMPR, LIT | 0, LIT | 1, 0),             // 3.0 against 2.0
		/* 0x50 */ cobr(TESTG, G(11), 0, 0),
		/* 0x54 */ reg(MULR, LIT | 0, LIT | 0, G(12)),         // to a register: single precision
		/* 0x58 */ reg(SQRTR, G(12), 0, G(13)),
		/* 0x5c */ reg(CVTZRI, LIT | F1, 0, G(14)),
		/* 0x60 */ mema(LDA, R(7), -1, '5'),
		/* 0x64 */ reg(DMOVT, R(7), 0, R(8)),                  // a digit: 000; the rounding mode kept
		/* 0x68 */ cobr(TESTNO, R(9), 0, 0),
		/* 0x6c */ reg(CVTRI, LIT | 2, 0, R(10)),              // still down: 1.5 to 1
		/* 0x70 */ mema(LDA, R(11), -1, 'A'),
		/* 0x74 */ reg(DMOVT, R(11), 0, R(12)),                // not a digit: 010
		/* 0x78 */ cobr(TESTE, R(13), 0, 0),
	};
	PUT(CODE, code);
	i960Reset();
	runOrFail("floating point", CODE + sizeof(code));
	check("movr", i960.r[G(0)], 0x3fc00000);
	check("movrl low", i960.r[G(2)], 0);
	check("movrl high", i960.r[G(3)], 0x3ff80000);
	check("cvtri 1.5", i960.r[G(4)], 2);
	check("cvtri 2.5, to even", i960.r[G(5)], 2);
	check("cvtzri 2.5", i960.r[G(6)], 2);
	check("cvtzri -2.5", i960.r[G(7)], 0xfffffffe);
	check("cvtri -2.5, to even", i960.r[G(8)], 0xfffffffe);
	check("modac", i960.r[R(6)] >> 30, 0);
	check("cvtri -2.5 down", i960.r[G(9)], 0xfffffffd);
	check("cvtri 1.5 down", i960.r[G(10)], 1);
	check("cmpr", i960.r[G(11)], 1);
	check("mulr", i960.r[G(12)], 0x41100000);
	check("sqrtr", i960.r[G(13)], 0x40400000);
	check("1.0", i960.r[G(14)], 1);
	check("fp1", (uint32_t) (i960.fp[1] == 2.0), 1);
	check("dmovt", i960.r[R(8)], '5');
	check("dmovt of a digit", i960.r[R(9)], 1);
	check("dmovt keeps the rounding mode", i960.r[R(10)], 1);
	check("dmovt of a letter", i960.r[R(13)], 1);
}

// A program's cycles, MAME's for each instruction.
static void cycles(void) {
	setup();
	const uint32_t code[] = {
		/* 0x00 */ mema(LDA, G(0), -1, 5),         // 1
		/* 0x04 */ reg(ADDO, LIT | 1, G(0), G(0)), // 1
		/* 0x08 */ reg(MULO, G(0), G(0), G(1)),    // 18
		/* 0x0c */ cobr(CMPIBE, LIT | 7, G(0), 8), // 4, not taken
		/* 0x10 */ mema(ST, G(1), -1, 0x100),      // 2
		/* 0x14 */ mema(LD, G(3), -1, 0x100),      // 4
		/* 0x18 */ ctrl(CALL, 8),                  // 9
		/* 0x1c */ ctrl(B, 8),                     // 1
		/* 0x20 */ ctrl(RET, 0),                   // 7
	};
	PUT(CODE, code);
	i960Reset();
	int const n = runTo(CODE + 0x24);
	check("cycles", (uint32_t) n, 47);
	check("ld after st", i960.r[G(3)], 36);
}

// What the port can't run stops at I960_FATAL: an opcode MAME doesn't have, a division by 0, a fault.
static void fatal(void) {
	setup();
	const uint32_t code[] = {0};
	PUT(CODE, code);
	i960Reset();
	check("unknown opcode stops", (uint32_t) runTo(CODE + 4), (uint32_t) -1);
	setup();
	const uint32_t divide[] = {reg(DIVI, LIT | 0, LIT | 1, G(0))};
	PUT(CODE, divide);
	i960Reset();
	check("divi by 0 stops", (uint32_t) runTo(CODE + 4), (uint32_t) -1);
	// faultno where the condition code is 000: a fault, not emulated (MAME's branches)
	setup();
	const uint32_t faultno[] = {reg(CHKBIT, LIT | 1, LIT | 0, 0), ctrl(0x18, 8), mema(LDA, G(0), -1, 1)};
	PUT(CODE, faultno);
	i960Reset();
	check("faultno stops", (uint32_t) runTo(CODE + 12), (uint32_t) -1);
}

int main(void) {
	integer();
	carry();
	branches();
	addressing();
	calls(false);
	calls(true);
	interrupts();
	stalls();
	floating();
	cycles();
	fatal();
	if (failures) {
		printf("%d failed\n", failures);
		return 1;
	}
	printf("i960 tests passed\n");
	return 0;
}
