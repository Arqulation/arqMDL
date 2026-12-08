/* Copyright (c) 2026 Magnominus
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The V60 checked against MAME's own in lockstep, on random code (docs/ROADMAP.md, Model 1 step 1). A test
// program only: nothing here is in the core.
//
//   v60fuzz [-groups] seed count dir
//   v60fuzz -replay dir name
//
// makes count tests from seed and runs each on arqMDL's V60, writing dir/tests.bin (the tests),
// dir/ours.tr (a trace in tools/mametrace.lua's format, an "N index" line before each test's) and
// dir/ours.end (how each test ended, and the bytes it wrote). tools/v60fuzz.lua then has MAME 0.285 run
// the same tests on a Model 1 board (dir/mame.tr, dir/mame.end), and tools/v60fuzz.py compares the two.
// -groups starts each test with one of the two-byte instructions (floating point, strings, bit fields,
// decimal), which random bytes seldom make. -replay runs dir/tests.bin again, all of them, into
// dir/name.tr and dir/name.end.
//
// Built with -DV60FUZZ_MAME, the few instructions where the port does otherwise than MAME 0.285 by
// design (MUL, SHL, SHA, ADDC, SUBC: tools/v60fuzz-mame.inc) are MAME's: replayed with that build, a test
// that is still different from MAME is so for another reason. The CMake targets v60fuzz and
// v60fuzz-mame build both; by hand (from the repository's top):
//
//   cc -O2 -DNDEBUG -ffp-contract=off -Isrc/cpu/v60 tools/v60fuzz.c -o v60fuzz -lm
//   cc -O2 -DNDEBUG -ffp-contract=off -Isrc/cpu/v60 -DV60FUZZ_MAME tools/v60fuzz.c -o v60fuzz-mame -lm
//
// A test runs in Model 1's RAMB, 256 KB at 0x500000 that MAME's board has as plain RAM:
//   0x520000  the code: 64 random bytes, then NOPs
//   0x520100  END, where every vector of the system base table (0x521000) points: a branch to a branch to
//             itself (so that MAME's breakpoint at END is hit once)
//   0x520180  STOP, where tools/v60fuzz.lua sends MAME's V60 when it leaves the RAM: NOPs, then a branch
//             to itself
//   the rest  data and the five stacks: words from a fixed seed, a quarter of them addresses in the RAM
// (so that a branch lands in the RAM more often than not, and runs the data). The registers start
// random (five in eight of them addresses in the RAM), with the flags, the execution level and the
// interrupt-stack bit random and interrupts disabled. A test ends at END (after its code, or after an
// exception). Tests are kept that reach END or read outside the RAM within 256 instructions; ones that
// write outside it (MAME's board would act on the write), that reach an instruction MAME stops at
// (V60_FATAL) or where what MAME does is undefined (V60_UB), or that run longer are dropped. A test that reads outside the RAM, or that enables
// interrupts (MAME's board has one pending), is compared up to that instruction. The RAM is put back
// after each test.

#include <inttypes.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "v60.h"

enum {
	RAM_BASE = 0x500000,
	RAM_SIZE = 0x40000,
	CODE = 0x520000,
	CODE_BYTES = 64,
	END = 0x520100,
	STOP = 0x520180,
	SBR_TABLE = 0x521000,
	LIMIT = 256,
};

// How a test ended.
enum { STOP_END, STOP_READ, STOP_IE, STOP_WRITE, STOP_FATAL, STOP_LONG, STOP_UB };
static const char* const stopName[] = {"end", "read", "ie", "write", "fatal", "long", "ub"};

static struct V60 v60;
static uint8_t ram[RAM_SIZE];
static uint8_t image[RAM_SIZE];  // the RAM as each test starts it, but for the code
static jmp_buf stopJump;

// The bytes a test has written, in the order first written (each once).
static uint32_t written[RAM_SIZE];
static int writtenCount;
static bool isWritten[RAM_SIZE];

static bool inRam(uint32_t a, uint32_t size) {
	a &= 0xffffff;
	return a >= RAM_BASE && a + size <= RAM_BASE + RAM_SIZE;
}

static uint32_t escapedAt;  // where a test read outside the RAM

static uint32_t rdn(uint32_t a, uint32_t size) {
	if (!inRam(a, size)) {
		escapedAt = a;
		longjmp(stopJump, 1 + STOP_READ);
	}
	uint32_t v = 0;
	for (uint32_t i = 0; i < size; i++) {
		v |= (uint32_t) ram[((a & 0xffffff) - RAM_BASE) + i] << (8 * i);
	}
	return v;
}

static void wrn(uint32_t a, uint32_t size, uint32_t v) {
	if (!inRam(a, size)) {
		longjmp(stopJump, 1 + STOP_WRITE);
	}
	for (uint32_t i = 0; i < size; i++) {
		uint32_t const at = ((a & 0xffffff) - RAM_BASE) + i;
		ram[at] = (uint8_t) (v >> (8 * i));
		if (!isWritten[at]) {
			isWritten[at] = true;
			written[writtenCount++] = at;
		}
	}
}

static void hook(void);

// The board's I/O space has nothing in it: a read is a read outside the RAM, a write one outside it.
#define V60_READ8(a) ((uint8_t) rdn((a), 1))
#define V60_READ16(a) ((uint16_t) rdn((a), 2))
#define V60_READ32(a) rdn((a), 4)
#define V60_WRITE8(a, v) wrn((a), 1, (uint8_t) (v))
#define V60_WRITE16(a, v) wrn((a), 2, (uint16_t) (v))
#define V60_WRITE32(a, v) wrn((a), 4, (uint32_t) (v))
#define V60_IN8(p) ((uint8_t) (escapedAt = (p), longjmp(stopJump, 1 + STOP_READ), 0))
#define V60_IN16(p) ((uint16_t) (escapedAt = (p), longjmp(stopJump, 1 + STOP_READ), 0))
#define V60_IN32(p) ((uint32_t) (escapedAt = (p), longjmp(stopJump, 1 + STOP_READ), 0))
#define V60_OUT8(p, v) longjmp(stopJump, 1 + STOP_WRITE)
#define V60_OUT16(p, v) longjmp(stopJump, 1 + STOP_WRITE)
#define V60_OUT32(p, v) longjmp(stopJump, 1 + STOP_WRITE)
#define V60_IRQ_VECTOR() 0
#define V60_FATAL(...) longjmp(stopJump, 1 + STOP_FATAL)
#define V60_HOOK() hook()
#ifdef V60FUZZ_MAME
#define V60_EXTRA_OPS "../../../tools/v60fuzz-mame.inc"  // from src/cpu/v60, where v60.inc includes it
#endif
#define V60_UB() longjmp(stopJump, 1 + STOP_UB)

#include "v60.inc"

// ---- The random numbers: the generator's (splitmix64) and the data's (xorshift32, which
// tools/v60fuzz.lua repeats).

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
	uint32_t reg[32];  // R0 to R28, AP, FP, SP
	uint32_t psw, isp, lsp[4];
	uint8_t code[CODE_BYTES];
};

enum { TEST_BYTES = 32 * 4 + 6 * 4 + CODE_BYTES };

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
	put32(p, t->psw);
	put32(p + 4, t->isp);
	for (int i = 0; i < 4; i++) {
		put32(p + 8 + 4 * i, t->lsp[i]);
	}
	memcpy(p + 24, t->code, CODE_BYTES);
}

static uint32_t ramAddress(uint32_t r) {
	return RAM_BASE + r % (RAM_SIZE - 0x100);
}

static uint8_t groups[32 * 8][2];
static int groupCount;  // 0 but with -groups

static void makeTest(struct Test* t) {
	for (int i = 0; i < 31; i++) {
		uint32_t const r = rnd();
		switch (r & 7) {
		case 0:
		case 1:
		case 2:
		case 3:
		case 4:  // an address in the RAM, with a random top byte (the board's bus has 24 bits)
			t->reg[i] = (rnd() & 0xff000000) | ramAddress(rnd());
			break;
		case 5:  // a small number
			t->reg[i] = (uint32_t) ((int32_t) (rnd() % 33) - 16);
			break;
		default:
			t->reg[i] = rnd();
			break;
		}
	}
	// The stacks: SP and the five stack registers, a page apart, 4-aligned.
	t->reg[31] = 0x53f800 - (rnd() % 256) * 4;
	t->isp = 0x53e800 - (rnd() % 256) * 4;
	for (int i = 0; i < 4; i++) {
		t->lsp[i] = 0x53d800 - 0x1000 * (uint32_t) i - (rnd() % 256) * 4;
	}
	// The flags, the interrupt-stack bit (28) and the execution level (24 and 25, 0 half the time).
	uint32_t const r = rnd();
	t->psw = (r & 0xf) | (r & 0x10 ? 0x10000000 : 0) | (r & 0x20 ? ((r >> 6) & 3) << 24 : 0);
	for (int i = 0; i < CODE_BYTES; i++) {
		t->code[i] = (uint8_t) rnd();
	}
	if (groupCount) {
		// -groups: the first instruction one of the two-byte ones (the subop's top bits stay random).
		uint32_t const g = rnd() % (uint32_t) groupCount;
		t->code[0] = groups[g][0];
		t->code[1] = (uint8_t) ((t->code[1] & 0xe0) | groups[g][1]);
	}
}

// -groups' list: the two-byte instructions (0x58 to 0x5f, the second byte's low five bits saying
// which), that random bytes seldom make: floating point, strings, bit fields, decimal, conversions.
static void listGroups(void) {
	static const struct {
		uint8_t prefix;
		const am_func* table;
		am_func unhandled;
	} tables[] = {
		{0x58, s_Op58Table, op58UNHANDLED}, {0x59, s_Op59Table, op59UNHANDLED},
		{0x5a, s_Op5ATable, op5AUNHANDLED}, {0x5b, s_Op5BTable, op5BUNHANDLED},
		{0x5c, s_Op5CTable, op5CUNHANDLED}, {0x5d, s_Op5DTable, op5DUNHANDLED},
		{0x5f, s_Op5FTable, op5FUNHANDLED},
	};
	for (size_t i = 0; i < sizeof(tables) / sizeof(tables[0]); i++) {
		for (int sub = 0; sub < 32; sub++) {
			if (tables[i].table[sub] != tables[i].unhandled) {
				groups[groupCount][0] = tables[i].prefix;
				groups[groupCount][1] = (uint8_t) sub;
				groupCount++;
			}
		}
	}
}

// The RAM as every test starts it, but for the code (tools/v60fuzz.lua makes the same on MAME's board).
static void makeImage(void) {
	uint32_t x = 0x2545f491;
	for (uint32_t a = 0; a < RAM_SIZE; a += 4) {
		uint32_t v = xorshift32(&x);
		if ((v & 0xf) < 4) {
			v = ramAddress(v >> 8);
		}
		put32(image + a, v);
	}
	memset(image + CODE - RAM_BASE, 0xcd, END - CODE);  // NOP
	image[END - RAM_BASE] = 0x6a;                       // BR to the next, which branches to itself
	image[END - RAM_BASE + 1] = 0x02;
	image[END - RAM_BASE + 2] = 0x6a;
	image[END - RAM_BASE + 3] = 0x00;
	memset(image + STOP - RAM_BASE, 0xcd, 0x40);  // NOPs, then a branch to itself
	image[STOP - RAM_BASE + 0x40] = 0x6a;
	image[STOP - RAM_BASE + 0x41] = 0x00;
	for (uint32_t v = 0; v < 256; v++) {
		put32(image + SBR_TABLE - RAM_BASE + 4 * v, END);
	}
}

// The RAM and the processor as a test starts them (tools/v60fuzz.lua does the same on MAME's board).
static void setUp(const struct Test* t) {
	memcpy(ram, image, sizeof(ram));
	memcpy(ram + CODE - RAM_BASE, t->code, CODE_BYTES);
	for (int i = 0; i < writtenCount; i++) {
		isWritten[written[i]] = false;
	}
	writtenCount = 0;

	v60Power();
	v60WritePSW(t->psw);
	for (int i = 0; i < 32; i++) {
		v60.reg[i] = t->reg[i];
	}
	ISP = t->isp;
	L0SP = t->lsp[0];
	L1SP = t->lsp[1];
	L2SP = t->lsp[2];
	L3SP = t->lsp[3];
	SBR = SBR_TABLE;
	PC = CODE;
}

// ---- Running one: the trace goes to a buffer, kept if the test is.

static char trace[LIMIT * 400 + 4096];
static size_t traceLength;
static int lines;
static int32_t budget;

static void hook(void) {
	if (PSW & (1 << 18)) {
		longjmp(stopJump, 1 + STOP_IE);
	}
	if (lines == LIMIT) {
		longjmp(stopJump, 1 + STOP_LONG);
	}
	char* p = trace + traceLength;
	p += sprintf(p, "T %08X %08X", PC, v60ReadPSW());
	for (int r = 0; r < 32; r++) {
		p += sprintf(p, " %08X", v60.reg[r]);
	}
	p += sprintf(p, " %d\n", budget - v60.icount);
	traceLength = (size_t) (p - trace);
	lines++;
	if (PC == END) {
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
	budget = 8 * (LIMIT + 8);
	int stop = setjmp(stopJump);
	if (!stop) {
		v60Run(budget);
		return STOP_LONG;
	}
	return stop - 1;
}

static void unpack(const uint8_t* p, struct Test* t) {
	for (int i = 0; i < 32; i++, p += 4) {
		t->reg[i] = get32(p);
	}
	t->psw = get32(p);
	t->isp = get32(p + 4);
	for (int i = 0; i < 4; i++) {
		t->lsp[i] = get32(p + 8 + 4 * i);
	}
	memcpy(t->code, p + 24, CODE_BYTES);
}

// How test index ended, its lines, and (if it reached END) the bytes it wrote, by address: address=byte.
static void writeEnd(FILE* ends, long index, int stop) {
	fprintf(ends, "%ld %s %d", index, stopName[stop], lines);
	if (stop == STOP_READ) {
		fprintf(ends, " %08" PRIX32 " %08" PRIX32, escapedAt, v60.PPC);  // where, and the instruction's address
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
		fprintf(stderr, "v60fuzz: can't read %s/tests.bin or write %s's files\n", dir, name);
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
	if (argc == 5 && !strcmp(argv[1], "-groups")) {
		listGroups();
		argc--;
		argv++;
	}
	if (argc != 4) {
		fprintf(stderr, "usage: v60fuzz [-groups] seed count dir | v60fuzz -replay dir name\n");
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
		fprintf(stderr, "v60fuzz: can't write in %s\n", argv[3]);
		return 1;
	}
	long made = 0, tried = 0;
	long dropped[7] = {0};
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
		made++;
	}
	fclose(tests);
	fclose(tr);
	fclose(ends);
	printf("%ld tests from %ld tried (dropped: %ld wrote outside, %ld fatal, %ld long, %ld undefined in MAME, "
			"%ld too short)\n", made, tried, dropped[STOP_WRITE], dropped[STOP_FATAL], dropped[STOP_LONG],
			dropped[STOP_UB], tried - made - dropped[STOP_WRITE] - dropped[STOP_FATAL] - dropped[STOP_LONG] -
					dropped[STOP_UB]);
	return 0;
}
