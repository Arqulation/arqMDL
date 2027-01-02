/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The TMS320C25 (src/cpu/tms320c25) on its own: each instruction, way of addressing and flag, against what Texas Instruments' TMS320C2x User's Guide says
// it does (chapter 4; the carry's examples in figure 3-14), and the cycles of its appendix D. The opcodes are the guide's.

#include "tms320c25.c"

#include <stdio.h>

enum {
	ADD = 0x0000, SUB = 0x1000, LAC = 0x2000, LAR = 0x3000, MPY = 0x3800, SQRA = 0x3900, MPYA = 0x3A00, MPYS = 0x3B00, LT = 0x3C00, LTA = 0x3D00,
	LTP = 0x3E00, LTD = 0x3F00, ZALH = 0x4000, ZALS = 0x4100, LACT = 0x4200, ADDC = 0x4300, SUBH = 0x4400, SUBS = 0x4500, SUBT = 0x4600, SUBC = 0x4700,
	ADDH = 0x4800, ADDS = 0x4900, ADDT = 0x4A00, RPT = 0x4B00, XOR = 0x4C00, OR = 0x4D00, AND = 0x4E00, SUBB = 0x4F00, LST = 0x5000, LST1 = 0x5100,
	LDP = 0x5200, LPH = 0x5300, PSHD = 0x5400, MAR = 0x5500, DMOV = 0x5600, BITT = 0x5700, TBLR = 0x5800, TBLW = 0x5900, SQRS = 0x5A00, LTS = 0x5B00,
	MACD = 0x5C00, MAC = 0x5D00, BC = 0x5E80, BNC = 0x5F80, SACL = 0x6000, SACH = 0x6800, SAR = 0x7000, SST = 0x7800, SST1 = 0x7900, POPD = 0x7A00,
	ZALR = 0x7B00, SPL = 0x7C00, SPH = 0x7D00, ADRK = 0x7E00, SBRK = 0x7F00, IN = 0x8000, BIT = 0x9000, MPYK = 0xA000, LARK = 0xC000, LDPK = 0xC800,
	LACK = 0xCA00, RPTK = 0xCB00, ADDK = 0xCC00, SUBK = 0xCD00, MPYU = 0xCF00, LRLK = 0xD000, LALK = 0xD001, ADLK = 0xD002, SBLK = 0xD003,
	ANDK = 0xD004, ORK = 0xD005, XORK = 0xD006, OUT = 0xE000, BV = 0xF080, BGZ = 0xF180, BLEZ = 0xF280, BLZ = 0xF380, BGEZ = 0xF480, BNZ = 0xF580,
	BZ = 0xF680, BNV = 0xF780, BBZ = 0xF880, BBNZ = 0xF980, BIOZ = 0xFA80, BANZ = 0xFB80, BLKP = 0xFC00, BLKD = 0xFD00, CALL = 0xFE80, B = 0xFF80,
	EINT = 0xCE00, DINT = 0xCE01, ROVM = 0xCE02, SOVM = 0xCE03, CNFD = 0xCE04, CNFP = 0xCE05, RSXM = 0xCE06, SSXM = 0xCE07, SPM = 0xCE08, RXF = 0xCE0C,
	SXF = 0xCE0D, FORT = 0xCE0E, PAC = 0xCE14, APAC = 0xCE15, SPAC = 0xCE16, SFL = 0xCE18, SFR = 0xCE19, ABS = 0xCE1B, PUSH = 0xCE1C, POP = 0xCE1D,
	TRAP = 0xCE1E, IDLE = 0xCE1F, RTXM = 0xCE20, STXM = 0xCE21, NEG = 0xCE23, CALA = 0xCE24, BACC = 0xCE25, RET = 0xCE26, CMPL = 0xCE27, RC = 0xCE30,
	SC = 0xCE31, RTC = 0xCE32, STC = 0xCE33, ROL = 0xCE34, ROR = 0xCE35, RFSM = 0xCE36, SFSM = 0xCE37, RHM = 0xCE38, SHM = 0xCE39, CMPR = 0xCE50,
	NORM = 0xCE82,
};
enum { STAY = 0x80, DOWN = 0x90, UP = 0xA0, DOWN_BR = 0xC0, DOWN_0 = 0xD0, UP_0 = 0xE0, UP_BR = 0xF0, NEXT = 8 };  // indirect, and a next ARP
enum { NONE, CARRY, OVER, BOTH };                     // what C and OV are after

static struct Tms25 p;
static struct Tms25Bus bus;
static uint16_t program[0x10000], data[0x10000], rom[TMS25_ROM], ports[16];
static int failures, reads, pinXf;
static bool pinBio;
static unsigned end;                                 // where the program is written to

#define CHECK(what, got, want) check(__LINE__, what, (long long)(got), (long long)(want))

static void check(int line, const char* what, long long got, long long want) {
	if (got != want && ++failures < 60) { printf("line %d, %s: %llx, not %llx\n", line, what, got, want); }
}

static uint16_t in(void* board, unsigned port) { (void)board; return ports[port]++; }
static void out(void* board, unsigned port, uint16_t word) { (void)board; ports[port] = word; }
static bool bio(void* board) { (void)board; return pinBio; }
static void xf(void* board, bool high) { (void)board; pinXf = high; }
static uint16_t readOther(void* board, uint16_t at) { (void)board; ++reads; return at ^ 0x5A5A; }

static void begin(void) {                            // at 1000h in the board's memory, DP at 300h-37Fh, AR1 at 380h
	tms25Power(&p);
	memset(program, 0, sizeof program);
	p.pc = end = 0x1000;
	p.st0 = 0x2400 | TMS25_INTM | 6;
	p.ar[1] = 0x380;
	bus.programWaits = bus.dataWaits = bus.portWaits = 0;
}

static void put(unsigned word) { program[end++] = (uint16_t)word; }

static int one(void) {                               // an instruction, and the cycles it took
	int64_t was = p.clock;
	tms25Run(&p, &bus, was + 1);
	return (int)(p.clock - was);
}

static int go1(unsigned op) { put(op); return one(); }
static int go2(unsigned op, unsigned word) { put(op); put(word); return one(); }
static bool flag(unsigned bit) { return p.st1 & bit; }

static void arithmetic(void) {
	static const struct { uint16_t op; uint8_t ovm, sxm, c; uint32_t acc; uint16_t word; uint32_t want; uint8_t after; } cases[] = {
		// Figure 3-14
		{ ADD, 0, 0, 0, 0xFFFFFFFF, 1, 0, CARRY }, { ADD, 0, 0, 1, 0x7FFFFFFF, 1, 0x80000000, OVER },
		{ ADDC, 0, 0, 1, 0xFFFFFFFF, 0, 0, CARRY }, { ADDC, 0, 0, 1, 0, 0, 1, NONE },
		{ SUB, 0, 0, 1, 0, 1, 0xFFFFFFFF, NONE }, { SUB, 0, 0, 0, 0x80000000, 1, 0x7FFFFFFF, BOTH },
		{ SUBB, 0, 0, 0, 0xFFFFFFFF, 0, 0xFFFFFFFE, CARRY }, { SUBB, 0, 0, 0, 0, 0, 0xFFFFFFFF, NONE }, { SUBB, 0, 0, 1, 5, 5, 0, CARRY },
		// A shift, with and without the sign
		{ ADD | 0x400, 0, 1, 0, 0x100, 0xFFF0, 0, CARRY }, { ADD | 0x400, 0, 0, 0, 0x100, 0xFFF0, 0x00100000, NONE },
		{ SUB | 0xF00, 0, 1, 0, 0, 0x8000, 0x40000000, NONE }, { SUB | 0xF00, 0, 0, 0, 0, 0x8000, 0xC0000000, NONE },
		{ LAC | 0x800, 0, 1, 1, 9, 0x8001, 0xFF800100, CARRY }, { LAC | 0x800, 0, 0, 0, 9, 0x8001, 0x00800100, NONE },
		// The overflow mode
		{ ADD, 1, 0, 0, 0x7FFFFFFF, 1, 0x7FFFFFFF, OVER }, { SUB, 1, 0, 0, 0x80000000, 1, 0x80000000, BOTH },
		{ ADD, 1, 1, 0, 0x80000000, 0xFFFF, 0x80000000, BOTH }, { SUB, 1, 1, 0, 0x7FFFFFFF, 0xFFFF, 0x7FFFFFFF, OVER },
		// The upper half: ADDH only sets C and SUBH only clears it
		{ ADDH, 0, 0, 1, 0x00010005, 1, 0x00020005, CARRY }, { ADDH, 0, 0, 0, 0xFFFF0005, 1, 5, CARRY }, { ADDH, 0, 0, 0, 0x7FFF0005, 1, 0x80000005, OVER },
		{ ADDH, 1, 0, 0, 0x7FFF0005, 1, 0x7FFFFFFF, OVER }, { SUBH, 0, 0, 0, 0x00020005, 1, 0x00010005, NONE },
		{ SUBH, 0, 0, 1, 0x00020005, 1, 0x00010005, CARRY }, { SUBH, 0, 0, 1, 5, 1, 0xFFFF0005, NONE },
		// Never with the sign
		{ ADDS, 0, 1, 1, 1, 0xFFFF, 0x10000, NONE }, { SUBS, 0, 1, 0, 0x10000, 0xFFFF, 1, CARRY }, { ADDC, 0, 1, 1, 0, 0xFFFF, 0x10000, NONE },
		// T's four low bits shift (T is 14h)
		{ ADDT, 0, 1, 0, 1, 0xFFFF, 0xFFFFFFF1, NONE }, { ADDT, 0, 0, 0, 1, 0xFFFF, 0x000FFFF1, NONE }, { SUBT, 0, 1, 0, 1, 0xFFFF, 0x11, NONE },
		{ LACT, 0, 1, 1, 1, 0x8000, 0xFFF80000, CARRY }, { LACT, 0, 0, 0, 1, 0x8000, 0x00080000, NONE },
		// A step of a division
		{ SUBC, 0, 1, 0, 0x00010000, 2, 1, CARRY }, { SUBC, 0, 1, 1, 0x00007FFF, 1, 0xFFFE, NONE },
		// Loads and logic leave C and OV
		{ ZALH, 0, 0, 1, 7, 0x8001, 0x80010000, CARRY }, { ZALS, 0, 1, 0, 7, 0x8001, 0x8001, NONE }, { ZALR, 0, 0, 1, 7, 0x8001, 0x80018000, CARRY },
		{ AND, 0, 1, 1, 0xFFFF0FF0, 0xFF00, 0x0F00, CARRY }, { OR, 0, 1, 0, 0xFFFF0FF0, 0xF00F, 0xFFFFFFFF, NONE }, { XOR, 0, 1, 1, 0x12340FF0, 0xFFFF, 0x1234F00F, CARRY },
	};
	for (unsigned i = 0; i < sizeof cases / sizeof *cases; ++i) {
		begin();
		p.t = 0x14;
		p.acc = cases[i].acc;
		p.b1[5] = cases[i].word;
		flag0(&p, TMS25_OVM, cases[i].ovm);
		flag1(&p, TMS25_SXM, cases[i].sxm);
		flag1(&p, TMS25_C, cases[i].c);
		int cycles = go1(cases[i].op | 5);
		char name[40];
		snprintf(name, sizeof name, "case %u, op %04X", i, cases[i].op);
		CHECK(name, p.acc, cases[i].want);
		CHECK(name, flag(TMS25_C) | (p.st0 & TMS25_OV ? 2 : 0), cases[i].after);
		CHECK(name, cycles, 1);
	}

	// SUBC overflows without being held at the limit: 80000000h - 8000h = 7FFF8000h, then doubled, and 1
	begin();
	p.acc = 0x80000000; p.b1[5] = 1; p.st0 |= TMS25_OVM;
	go1(SUBC | 5);
	CHECK("SUBC acc", p.acc, 0xFFFF0001); CHECK("SUBC OV", p.st0 & TMS25_OV, TMS25_OV); CHECK("SUBC C", flag(TMS25_C), 1);
	// 16 of them divide: 50000 / 123
	begin();
	p.acc = 50000; p.b1[5] = 123;
	go1(RPTK | 15); CHECK("SUBC x16", go1(SUBC | 5), 16);
	CHECK("quotient", p.acc & 0xFFFF, 50000 / 123); CHECK("remainder", p.acc >> 16, 50000 % 123);

	// OV stays until it's branched on
	begin();
	p.st0 |= TMS25_OV;
	go1(ADDK | 1);
	CHECK("OV stays", p.st0 & TMS25_OV, TMS25_OV); CHECK("ADDK", p.acc, 1);
	go1(SUBK | 2); CHECK("SUBK", p.acc, 0xFFFFFFFF); CHECK("SUBK C", flag(TMS25_C), 0);
	go1(ADDK | 0xFF); CHECK("ADDK FF", p.acc, 0xFE); CHECK("ADDK C", flag(TMS25_C), 1);
	go1(LACK | 0xFF); CHECK("LACK", p.acc, 0xFF);
}

static void longOnes(void) {
	begin();
	CHECK("LALK cycles", go2(LALK | 0x400, 0x8000), 2); CHECK("LALK", p.acc, 0xFFF80000);
	go1(RSXM); CHECK("RSXM", flag(TMS25_SXM), 0);
	go2(LALK | 0x400, 0x8000); CHECK("LALK, no sign", p.acc, 0x80000);
	go1(SSXM); CHECK("SSXM", flag(TMS25_SXM), 1);
	go2(ADLK | 0x300, 0xFFFF); CHECK("ADLK", p.acc, 0x7FFF8); CHECK("ADLK C", flag(TMS25_C), 1);
	go2(SBLK | 0x300, 0xFFFF); CHECK("SBLK", p.acc, 0x80000); CHECK("SBLK C", flag(TMS25_C), 0);
	p.acc = 0xFFFFFFFF; go2(ANDK | 0xF00, 0xFFFF); CHECK("ANDK 15", p.acc, 0x7FFF8000);
	p.acc = 0xFFFFFFFF; go2(ANDK, 0x1234); CHECK("ANDK", p.acc, 0x1234);
	p.acc = 1; go2(ORK | 0xF00, 0xFFFF); CHECK("ORK", p.acc, 0x7FFF8001);
	p.acc = 0xFFFFFFFF; go2(XORK | 0xF00, 0xFFFF); CHECK("XORK", p.acc, 0x80007FFF);
	go2(LRLK | 0x500, 0x8765); CHECK("LRLK", p.ar[5], 0x8765);
	go1(LARK | 0x6FF); CHECK("LARK", p.ar[6], 0xFF);
	go1(LDPK | 0x1AB); CHECK("LDPK", p.st0, 0x2400 | TMS25_INTM | 0x1AB);
}

static void accumulator(void) {
	static const struct { uint16_t op; uint8_t ovm, sxm, c; uint32_t acc, want; uint8_t after; } cases[] = {
		{ ABS, 0, 0, 1, 5, 5, NONE }, { ABS, 0, 0, 1, 0xFFFFFFFB, 5, NONE }, { ABS, 0, 0, 1, 0x80000000, 0x80000000, OVER }, { ABS, 1, 0, 1, 0x80000000, 0x7FFFFFFF, OVER },
		{ NEG, 0, 0, 0, 0, 0, CARRY }, { NEG, 0, 0, 1, 5, 0xFFFFFFFB, NONE }, { NEG, 0, 0, 1, 0x80000000, 0x80000000, OVER }, { NEG, 1, 0, 1, 0x80000000, 0x7FFFFFFF, OVER },
		{ CMPL, 0, 0, 1, 0x12345678, 0xEDCBA987, CARRY },
		{ SFL, 0, 0, 0, 0x80000001, 2, CARRY }, { SFL, 0, 0, 1, 1, 2, NONE },
		{ SFR, 0, 0, 0, 0x80000001, 0x40000000, CARRY }, { SFR, 0, 1, 1, 0x80000002, 0xC0000001, NONE },
		{ ROL, 0, 0, 1, 0x40000000, 0x80000001, NONE }, { ROL, 0, 0, 0, 0x80000000, 0, CARRY },
		{ ROR, 0, 0, 1, 2, 0x80000001, NONE }, { ROR, 0, 0, 0, 1, 0, CARRY },
	};
	for (unsigned i = 0; i < sizeof cases / sizeof *cases; ++i) {
		begin();
		p.acc = cases[i].acc;
		flag0(&p, TMS25_OVM, cases[i].ovm);
		flag1(&p, TMS25_SXM, cases[i].sxm);
		flag1(&p, TMS25_C, cases[i].c);
		CHECK("cycles", go1(cases[i].op), 1);
		char name[40];
		snprintf(name, sizeof name, "case %u, op %04X", i, cases[i].op);
		CHECK(name, p.acc, cases[i].want);
		CHECK(name, flag(TMS25_C) | (p.st0 & TMS25_OV ? 2 : 0), cases[i].after);
	}

	begin();                                           // NORM: 0 is done, and AR counts the shifts
	go1(NORM | UP); CHECK("NORM 0", flag(TMS25_TC), 1); CHECK("NORM 0 AR", p.ar[1], 0x380);
	p.acc = 0x00012345;
	go1(RPTK | 30); CHECK("NORM cycles", go1(NORM | UP), 31);
	CHECK("NORM", p.acc, 0x48D14000); CHECK("NORM AR", p.ar[1], 0x380 + 14); CHECK("NORM TC", flag(TMS25_TC), 1);
	p.acc = 0xFFFF0000; go1(NORM | DOWN); CHECK("NORM below 0", p.acc, 0xFFFE0000); CHECK("NORM TC 0", flag(TMS25_TC), 0); CHECK("NORM down", p.ar[1], 0x380 + 13);

	begin();                                           // storing it
	p.acc = 0x89ABCDEF;
	go1(SACL | 0x300 | 1); CHECK("SACL", p.b1[1], 0x6F78);
	go1(SACH | 0x700 | 2); CHECK("SACH", p.b1[2], 0xD5E6);
	CHECK("SACL cycles", go1(SACL | 1), 1); CHECK("SACL 0", p.b1[1], 0xCDEF); CHECK("acc stays", p.acc, 0x89ABCDEF);
}

static void products(void) {
	begin();
	p.b1[0] = 0xFFFE; p.b1[1] = 3; p.b1[2] = 0x8000;
	go1(LT | 0); CHECK("LT", p.t, 0xFFFE);
	go1(MPY | 1); CHECK("MPY", p.product, 0xFFFFFFFA);
	go1(MPYU | 1); CHECK("MPYU", p.product, 0x2FFFA);
	go1(MPYK | 0x1FFF); CHECK("MPYK -1", p.product, 2);
	go1(MPYK | 0xFFF); CHECK("MPYK 4095", p.product, (uint32_t)-8190);
	go1(LT | 2); go1(MPY | 2); CHECK("8000 squared", p.product, 0x40000000);
	// The shifter, and what is stored through it
	p.product = 0x87654321;
	go1(PAC); CHECK("PAC", p.acc, 0x87654321);
	go1(SPM | 1); go1(PAC); CHECK("PM 1", p.acc, 0x0ECA8642);
	go1(SPM | 2); go1(PAC); CHECK("PM 2", p.acc, 0x76543210); go1(SPL | 9); CHECK("SPL", p.b1[9], 0x3210);
	go1(SPM | 3); go1(PAC); CHECK("PM 3", p.acc, 0xFE1D950C); go1(SPH | 9); CHECK("SPH", p.b1[9], 0xFE1D); go1(SPL | 9); CHECK("SPL 3", p.b1[9], 0x950C);
	go1(LPH | 1); CHECK("LPH", p.product, 0x00034321);
	go1(SPM);

	static const struct { uint16_t op; uint32_t acc; uint16_t t; uint32_t product; } cases[] = {  // ACC 100, P 7, T 2, the word 5
		{ APAC, 107, 2, 7 }, { SPAC, 93, 2, 7 }, { LTA | 5, 107, 5, 7 }, { LTP | 5, 7, 5, 7 }, { LTS | 5, 93, 5, 7 }, { LTD | 5, 107, 5, 7 },
		{ MPYA | 5, 107, 2, 10 }, { MPYS | 5, 93, 2, 10 }, { SQRA | 5, 107, 5, 25 }, { SQRS | 5, 93, 5, 25 },
	};
	for (unsigned i = 0; i < sizeof cases / sizeof *cases; ++i) {
		begin();
		p.acc = 100; p.product = 7; p.t = 2; p.b1[5] = 5; p.b1[6] = 99;
		go1(cases[i].op);
		char name[40];
		snprintf(name, sizeof name, "op %04X", cases[i].op);
		CHECK(name, p.acc, cases[i].acc); CHECK(name, p.t, cases[i].t); CHECK(name, p.product, cases[i].product);
		CHECK(name, p.b1[6], (cases[i].op & 0xFF00) == LTD ? 5 : 99);
		// and P is added with overflow and carry
		begin();
		p.acc = 0x7FFFFFFF; p.product = 0xFFFFFFFF;
		flag1(&p, TMS25_C, false);
		go1(cases[i].op);
		unsigned kind = cases[i].op & 0xFF00;
		bool less = cases[i].op == SPAC || kind == LTS || kind == MPYS || kind == SQRS;
		if (kind != LTP) {
			CHECK(name, p.acc, less ? 0x80000000 : 0x7FFFFFFE); CHECK(name, flag(TMS25_C), !less); CHECK(name, p.st0 & TMS25_OV, less ? TMS25_OV : 0);
		}
	}

	// MAC over four words, its coefficients in the program
	begin();
	for (int i = 0; i < 4; ++i) { program[0x2000 + i] = (uint16_t)(i + 1); p.b1[0x80 + i] = (uint16_t)(10 * (i + 1)); }
	go1(RPTK | 3);
	CHECK("MAC cycles", go2(MAC | UP, 0x2000), 7);
	CHECK("MAC acc", p.acc, 10 + 40 + 90); CHECK("MAC P", p.product, 160); CHECK("MAC T", p.t, 40); CHECK("MAC AR", p.ar[1], 0x384); CHECK("pc", p.pc, end);
	// MACD, a filter: from the top down, each word moved up by one, its coefficients in B0 as program
	begin();
	for (int i = 0; i < 4; ++i) { p.b0[i] = (uint16_t)(i + 1); p.b1[0x80 + i] = (uint16_t)(10 * (i + 1)); }
	go1(CNFP); p.ar[1] = 0x383;
	go1(RPTK | 3); CHECK("MACD cycles", go2(MACD | DOWN, 0xFF00), 7); go1(APAC);
	CHECK("filter", p.acc, 40 + 60 + 60 + 40);
	for (int i = 0; i < 4; ++i) { CHECK("moved", p.b1[0x81 + i], 10 * (i + 1)); }
}

static void addresses(void) {
	static const struct { uint16_t how; uint16_t at, by, want; } cases[] = {
		{ STAY, 0x380, 7, 0x380 }, { DOWN, 0x380, 7, 0x37F }, { UP, 0x380, 7, 0x381 }, { DOWN_0, 0x380, 7, 0x379 }, { UP_0, 0x380, 7, 0x387 },
		{ UP_BR, 0x380, 8, 0x388 }, { UP_BR, 0x388, 8, 0x384 }, { UP_BR, 0x38C, 8, 0x382 }, { DOWN_BR, 0x382, 8, 0x38C }, { DOWN_BR, 0x388, 8, 0x380 }, { 0xB0, 0x380, 7, 0x380 },
	};
	for (unsigned i = 0; i < sizeof cases / sizeof *cases; ++i) {
		begin();
		p.ar[0] = cases[i].by; p.ar[1] = cases[i].at;
		p.b1[cases[i].at & 0xFF] = 0x77;
		go1(ZALS | cases[i].how);
		CHECK("read before the step", p.acc, 0x77); CHECK("step", p.ar[1], cases[i].want); CHECK("ARP stays", arp(&p), 1);
		go1(ZALS | cases[i].how | NEXT | 4); CHECK("next ARP", arp(&p), 4); CHECK("ARB", p.st1 >> 13, 1);
	}
	begin();
	go1(MAR | UP | NEXT | 3); CHECK("MAR", p.ar[1], 0x381); CHECK("MAR ARP", arp(&p), 3);
	go1(MAR | STAY | NEXT | 7); CHECK("LARP", arp(&p), 7); CHECK("LARP ARB", p.st1 >> 13, 3);
	struct Tms25 was = p;
	CHECK("NOP", go1(MAR), 1); was.pc = p.pc; was.clock = p.clock; CHECK("NOP does nothing", memcmp(&was, &p, sizeof p), 0);
	p.ar[7] = 0xFFF0; go1(ADRK | 0xFF); CHECK("ADRK", p.ar[7], 0xEF); go1(SBRK | 0xF0); CHECK("SBRK", p.ar[7], 0xFFFF);

	// AR(ARP) itself: SAR stores it before the step, LAR's word stays
	begin();
	go1(SAR | 0x100 | UP); CHECK("SAR", p.b1[0x80], 0x380); CHECK("SAR's step", p.ar[1], 0x381);
	p.b1[0x81] = 0x1111; go1(LAR | 0x100 | UP); CHECK("LAR", p.ar[1], 0x1111);
	p.b1[2] = 0x2222; go1(LAR | 0x500 | 2); CHECK("LAR 5", p.ar[5], 0x2222);

	static const struct { uint16_t a, zero; uint8_t want; } compares[] = { { 5, 5, 1 }, { 4, 5, 2 | 8 }, { 0x8000, 5, 4 | 8 } };  // without signs
	for (unsigned i = 0; i < 3; ++i) {
		for (unsigned mode = 0; mode < 4; ++mode) {
			begin();
			p.ar[0] = compares[i].zero; p.ar[1] = compares[i].a;
			go1(CMPR | mode); CHECK("CMPR", flag(TMS25_TC), compares[i].want >> mode & 1);
		}
	}
	for (unsigned code = 0; code < 16; ++code) {
		begin();
		p.b1[3] = (uint16_t)(0x8000 >> code);
		go1(BIT | code << 8 | 3); CHECK("BIT", flag(TMS25_TC), 1);
		go1(BIT | (code ^ 1) << 8 | 3); CHECK("BIT 0", flag(TMS25_TC), 0);
		p.t = (uint16_t)(0xFFF0 | code); go1(BITT | 3); CHECK("BITT", flag(TMS25_TC), 1);
	}
}

static void status(void) {
	static const struct { uint16_t off, on, bit; } bits[] = {
		{ RSXM, SSXM, TMS25_SXM }, { RXF, SXF, TMS25_XF }, { FORT, FORT | 1, TMS25_FO }, { RTXM, STXM, TMS25_TXM }, { RC, SC, TMS25_C }, { RTC, STC, TMS25_TC },
		{ RFSM, SFSM, TMS25_FSM }, { RHM, SHM, TMS25_HM }, { CNFD, CNFP, TMS25_CNF },
	};
	for (unsigned i = 0; i < sizeof bits / sizeof *bits; ++i) {
		begin();
		uint16_t rest = p.st1 & (uint16_t)~bits[i].bit;
		go1(bits[i].off); CHECK("off first", p.st1, rest);
		go1(bits[i].on); CHECK("on", p.st1, rest | bits[i].bit);
		if (bits[i].on == SXF) { CHECK("XF", pinXf, 1); }
		go1(bits[i].off); CHECK("off", p.st1, rest);
		if (bits[i].on == SXF) { CHECK("XF", pinXf, 0); }
	}
	begin();
	go1(SOVM); CHECK("SOVM", p.st0 & TMS25_OVM, TMS25_OVM); go1(ROVM); CHECK("ROVM", p.st0 & TMS25_OVM, 0);
	go1(EINT); CHECK("EINT", p.st0 & TMS25_INTM, 0); go1(DINT); CHECK("DINT", p.st0 & TMS25_INTM, TMS25_INTM);

	// LST leaves INTM and ARB, and a next ARP is ignored; the AR still steps
	begin();
	p.st1 |= 0xA000; p.b1[0x80] = 0xD955;              // ARP 6, OV, OVM, INTM 0, DP 155
	go1(LST | UP | NEXT | 2);
	CHECK("LST", p.st0, 0xD955 | 0x0400 | TMS25_INTM); CHECK("LST ARB", p.st1 >> 13, 5); CHECK("LST AR", p.ar[1], 0x381);
	begin();
	p.b1[0x80] = 0x8EBF & ~0x0180;                     // ARB 4
	go1(LST1 | UP | NEXT | 2);
	CHECK("LST1", p.st1, 0x8EBF | 0x0180); CHECK("LST1 ARP", arp(&p), 4); CHECK("LST1 AR", p.ar[1], 0x381);
	// SST goes to page 0 whatever DP is, but not through an AR
	begin();
	go1(SST | 0x60); CHECK("SST", p.b2[0], p.st0); go1(SST1 | 0x61); CHECK("SST1", p.b2[1], p.st1);
	go1(SST | UP); CHECK("SST *", p.b1[0x80], p.st0);
	p.b1[7] = 0xFFAA; go1(LDP | 7); CHECK("LDP", p.st0 & 0xFFF, 0x0400 | TMS25_INTM | 0x1AA);
}

static void memory(void) {
	// DMOV stays on the chip, and goes from B0 to B1
	begin();
	p.b0[0xFF] = 0x1234; p.ar[1] = 0x2FF; go1(DMOV | STAY); CHECK("DMOV", p.b1[0], 0x1234);
	p.b1[0xFF] = 0x5678; data[0x400] = 1; p.ar[1] = 0x3FF; go1(DMOV | STAY); CHECK("DMOV off the chip", data[0x400], 1);
	data[0x500] = 2; data[0x501] = 3; p.ar[1] = 0x500; go1(DMOV | STAY); CHECK("DMOV outside", data[0x501], 3);
	// The registers in page 0
	begin();
	p.st0 &= 0xFE00;
	p.acc = 0x1234; go1(SACL | 4); go1(ZALS | 4); CHECK("IMR", p.acc, 0xFFF4);
	go1(SACL | 5); go1(ZALS | 5); CHECK("GREG", p.acc, 0xFFF4);
	p.acc = 500; go1(SACL | 3); go1(SACL | 2); go1(ZALS | 2); CHECK("TIM", p.acc, 499); go1(ZALS | 3); CHECK("PRD", p.acc, 500);
	go1(SACL | 1); go1(ZALS | 1); CHECK("DXR", p.acc, 500);

	// Tables and blocks, one and four words
	for (int n = 1; n < 5; n += 3) {
		begin();
		for (int i = 0; i < 4; ++i) { program[0x3000 + i] = (uint16_t)(0xA0 + i); data[0x600 + i] = (uint16_t)(0xB0 + i); p.b2[i] = (uint16_t)(0xC0 + i); }
		p.acc = 0x3000;
		if (n > 1) { go1(RPTK | (n - 1)); }
		CHECK("TBLR cycles", go1(TBLR | UP), 3 + n); CHECK("TBLR", p.b1[0x80 + n - 1], 0xA0 + n - 1); CHECK("TBLR AR", p.ar[1], 0x380 + n); CHECK("acc stays", p.acc, 0x3000);
		p.acc = 0x3100; p.ar[1] = 0x380;
		if (n > 1) { go1(RPTK | (n - 1)); }
		CHECK("TBLW cycles", go1(TBLW | UP), 2 + n); CHECK("TBLW", program[0x3100 + n - 1], 0xA0 + n - 1);
		p.ar[1] = 0x390;
		if (n > 1) { go1(RPTK | (n - 1)); }
		CHECK("BLKP cycles", go2(BLKP | UP, 0x3000), 3 + n); CHECK("BLKP", p.b1[0x90 + n - 1], 0xA0 + n - 1); CHECK("pc", p.pc, end);
		p.ar[1] = 0x3A0;
		if (n > 1) { go1(RPTK | (n - 1)); }
		CHECK("BLKD cycles", go2(BLKD | UP, 0x600), 3 + n); CHECK("BLKD", p.b1[0xA0 + n - 1], 0xB0 + n - 1);
		p.ar[1] = 0x700;
		if (n > 1) { go1(RPTK | (n - 1)); }
		CHECK("BLKD out, cycles", go2(BLKD | UP, 0x60), 2 + n); CHECK("BLKD out", data[0x700 + n - 1], 0xC0 + n - 1);
		CHECK("RPTC", p.rptc, 0);
	}

	// Ports
	begin();
	ports[9] = 0x4321;
	CHECK("IN cycles", go1(IN | 0x900 | 5), 2); CHECK("IN", p.b1[5], 0x4321);
	CHECK("OUT cycles", go1(OUT | 0xA00 | 5), 2); CHECK("OUT", ports[10], 0x4321);
	go1(RPTK | 3); CHECK("IN x4", go1(IN | 0x900 | UP), 5); CHECK("IN's last", p.b1[0x83], 0x4325);

	// B0 turns into program two fetches after CNFP, and back
	begin();
	p.pc = 0xFF00; program[0xFF00] = CNFP; program[0xFF01] = LACK | 1; program[0xFF02] = ADDK | 1; program[0xFF03] = LACK | 9;
	p.b0[1] = LACK | 7; p.b0[2] = LACK | 8; p.b0[3] = CNFD; p.b0[4] = ADDK | 3; p.b0[5] = ADDK | 4; p.b0[6] = LACK | 0; program[0xFF06] = ADDK | 5;
	one(); one(); one(); CHECK("the old program", p.acc, 2);
	one(); one(); one(); CHECK("B0's", p.acc, 9);
	one(); CHECK("the old one again", p.acc, 14);

	// A board without pages there, and only one read for an instruction
	begin();
	bus.read[0x8000 >> TMS25_PAGE] = NULL; reads = 0;
	p.ar[1] = 0x8001; go1(LTD | STAY); CHECK("a read", reads, 1); CHECK("its word", p.t, 0xDA5B);
	bus.read[0x8000 >> TMS25_PAGE] = data + 0x8000;
}

static void jumps(void) {
	static const struct { uint16_t op; uint32_t acc; uint16_t st0, st1; bool goes; } cases[] = {
		{ B, 0, 0, 0, true }, { BZ, 0, 0, 0, true }, { BZ, 1, 0, 0, false }, { BNZ, 0, 0, 0, false }, { BNZ, 1, 0, 0, true },
		{ BGZ, 0, 0, 0, false }, { BGZ, 1, 0, 0, true }, { BGZ, 0x80000000, 0, 0, false }, { BGEZ, 0, 0, 0, true }, { BGEZ, 0x80000000, 0, 0, false },
		{ BLZ, 0, 0, 0, false }, { BLZ, 0x80000000, 0, 0, true }, { BLEZ, 0, 0, 0, true }, { BLEZ, 1, 0, 0, false }, { BLEZ, 0xFFFFFFFF, 0, 0, true },
		{ BC, 0, 0, TMS25_C, true }, { BC, 0, 0, 0, false }, { BNC, 0, 0, TMS25_C, false }, { BNC, 0, 0, 0, true },
		{ BBNZ, 0, 0, TMS25_TC, true }, { BBNZ, 0, 0, 0, false }, { BBZ, 0, 0, TMS25_TC, false }, { BBZ, 0, 0, 0, true },
		{ BV, 0, TMS25_OV, 0, true }, { BV, 0, 0, 0, false }, { BNV, 0, TMS25_OV, 0, false }, { BNV, 0, 0, 0, true },
	};
	for (unsigned i = 0; i < sizeof cases / sizeof *cases; ++i) {
		begin();
		p.acc = cases[i].acc; p.st0 |= cases[i].st0; p.st1 = (uint16_t)((p.st1 & ~(TMS25_C | TMS25_TC)) | cases[i].st1);
		char name[40];
		snprintf(name, sizeof name, "jump %u, op %04X", i, cases[i].op);
		CHECK(name, go2(cases[i].op | UP | NEXT | 3, 0x2345), cases[i].goes ? 3 : 2);
		CHECK(name, p.pc, cases[i].goes ? 0x2345 : 0x1002); CHECK(name, p.ar[1], 0x381); CHECK(name, arp(&p), 3); CHECK(name, p.st0 & TMS25_OV, 0);
	}
	begin();
	p.ar[1] = 1; go2(BANZ | DOWN, 0x1000); CHECK("BANZ", p.pc, 0x1000); CHECK("BANZ AR", p.ar[1], 0);
	one(); CHECK("BANZ at 0", p.pc, 0x1002); CHECK("BANZ AR", p.ar[1], 0xFFFF);
	begin();
	pinBio = true; go2(BIOZ, 0x2000); CHECK("BIOZ", p.pc, 0x2000);
	begin();
	pinBio = false; go2(BIOZ, 0x2000); CHECK("BIOZ high", p.pc, 0x1002);

	// Calls and the stack: eight deep, and the last stays as it's popped
	begin();
	go2(CALL, 0x2000); CHECK("CALL", p.pc, 0x2000); CHECK("CALL's stack", p.stack[0], 0x1002);
	program[0x2000] = RET; CHECK("RET cycles", one(), 3); CHECK("RET", p.pc, 0x1002);
	p.acc = 0xFFFF3000; go1(CALA); CHECK("CALA", p.pc, 0x3000); CHECK("CALA's stack", p.stack[0], 0x1003);
	p.pc = (uint16_t)end; go1(BACC); CHECK("BACC", p.pc, 0x3000);
	p.pc = (uint16_t)end; go1(TRAP); CHECK("TRAP", p.pc, 0x1E); CHECK("TRAP's stack", p.stack[0], end); CHECK("TRAP INTM", p.st0 & TMS25_INTM, TMS25_INTM);
	begin();
	for (int i = 1; i < 10; ++i) { p.acc = 0xFFFF0000u | i; go1(PUSH); }
	for (int i = 9; i > 1; --i) { go1(POP); CHECK("POP", p.acc, i); }
	go1(POP); CHECK("POP again", p.acc, 2);
	p.b1[4] = 0x99; go1(PSHD | 4); CHECK("PSHD", p.stack[0], 0x99); go1(POPD | 6); CHECK("POPD", p.b1[6], 0x99); CHECK("popped", p.stack[0], 2);
}

static void interruptsAndTimer(void) {
	static const uint8_t at[6] = { 2, 4, 6, 0x18, 0x1A, 0x1C };
	for (unsigned line = 0; line < 6; ++line) {
		begin();
		p.imr = 0x3F; p.st0 &= ~TMS25_INTM;
		tms25Irq(&p, line, true); tms25Irq(&p, line, false);
		if (line < 5) { tms25Irq(&p, TMS25_XINT, true); tms25Irq(&p, TMS25_XINT, false); }
		CHECK("taken", one(), 3); CHECK("vector", p.pc, at[line]); CHECK("INTM", p.st0 & TMS25_INTM, TMS25_INTM); CHECK("return", p.stack[0], 0x1000);
		CHECK("IFR", p.ifr, line < 5 ? 0x20 : 0);
	}
	begin();                                           // masked, it waits
	p.st0 &= ~TMS25_INTM; p.imr = 2; tms25Irq(&p, TMS25_INT0, true); go1(MAR); CHECK("masked", p.pc, 0x1001); CHECK("kept", p.ifr, 1);
	p.imr = 1; one(); CHECK("then taken", p.pc, 2); p.st0 &= ~TMS25_INTM; one(); CHECK("still held", p.stack[1], 0x1001);

	begin();                                           // EINT; RET is not interrupted
	p.imr = 1; tms25Irq(&p, TMS25_INT0, true); tms25Irq(&p, TMS25_INT0, false); p.stack[0] = 0x2000;
	go1(EINT); go1(RET); CHECK("after EINT", p.pc, 0x2000); one(); CHECK("then", p.pc, 2); CHECK("its return", p.stack[0], 0x2000);

	begin();                                           // nor is a repeat
	p.imr = 1; p.st0 &= ~TMS25_INTM; go1(RPTK | 2); tms25Irq(&p, TMS25_INT0, true); go1(ADDK | 1); CHECK("ADDK can't repeat", p.acc, 1); one(); CHECK("then", p.pc, 2);
	begin();
	p.b1[3] = 0xFF02; p.acc = 1; go1(RPT | 3); CHECK("RPT", go1(SFL), 3); CHECK("SFL x3", p.acc, 8); go1(SFL); CHECK("once", p.acc, 16);

	begin();                                           // IDLE lets interrupts in and waits
	p.imr = 1; go1(IDLE); CHECK("IDLE INTM", p.st0 & TMS25_INTM, 0);
	tms25Run(&p, &bus, 5000); CHECK("waits", p.clock, 5000); CHECK("pc", p.pc, 0x1001);
	tms25Irq(&p, TMS25_INT0, true); one(); CHECK("wakes", p.pc, 2); CHECK("return", p.stack[0], 0x1001);

	begin();                                           // the timer: every PRD + 1 cycles, and the interrupt once each
	p.imr = 8; p.prd = 99; p.timerZero = 50; p.st0 &= ~TMS25_INTM; program[0x18] = EINT; program[0x19] = RET;
	program[0x1000] = B; program[0x1001] = 0x1000;
	int times = 0;
	while (p.clock < 10050) { times += p.pc == 0x18; one(); }
	CHECK("timer", times, 100);
	begin();
	p.imr = 8; p.prd = 99; p.timerZero = 50; go1(IDLE); tms25Run(&p, &bus, 51); CHECK("wakes at 0", p.pc, 0x18); CHECK("clock", p.clock, 53);
	tms25Frame(&p, 53); CHECK("frame", p.timerZero, 97); CHECK("TIM", tms25Timer(&p), 97);

	// What a reset sets and leaves
	begin();
	p.st0 = 0xBFFF & ~TMS25_INTM; p.st1 = 0xBBAF & ~0x0400; p.acc = 5; p.imr = 3; p.ifr = 1; p.ar[3] = 9; p.prd = 7; p.rptc = 2;
	tms25Reset(&p);
	CHECK("ST0", p.st0, 0xAFFF); CHECK("ST1", p.st1, 0xAFF0); CHECK("pc", p.pc, 0); CHECK("IFR", p.ifr, 0); CHECK("IMR", p.imr, 3); CHECK("AR3", p.ar[3], 9);
	CHECK("acc", p.acc, 5); CHECK("PRD", p.prd, 0xFFFF); CHECK("TIM", tms25Timer(&p), 0xFFFF);
}

// Appendix D, tables D-2 and D-3, in the order PI/DI PI/DE PE/DI PE/DE PR/DI PR/DE, with p = 10, d = 100, i = 1000: once, and three times
static void cycles(void) {
	enum { RAM_, ROM_, EXT_ };
	static const struct { uint16_t op; int table; int once[6], thrice[6]; } cases[] = {
		{ ADD, 0, { 1, 102, 11, 112, 1, 102 }, { 3, 304, 13, 314, 3, 304 } },
		{ LAR | 0x200, 0, { 1, 102, 11, 112, 1, 102 }, { 3, 306, 13, 316, 3, 306 } },
		{ SACL, 0, { 1, 101, 11, 112, 1, 101 }, { 3, 303, 13, 314, 3, 303 } },
		{ MAR, 0, { 1, 1, 11, 11, 1, 1 }, { 3, 3, 13, 13, 3, 3 } },
		{ MAC, RAM_, { 3, 104, 24, 125, 4, 105 }, { 5, 308, 26, 329, 6, 309 } },
		{ MAC, ROM_, { 4, 105, 24, 125, 4, 105 }, { 6, 309, 26, 329, 6, 309 } },
		{ MAC, EXT_, { 14, 115, 34, 135, 14, 115 }, { 36, 339, 56, 359, 36, 339 } },
		{ IN, 0, { 1002, 1102, 1012, 1113, 1002, 1102 }, { 3004, 3306, 3014, 3317, 3004, 3306 } },
		{ OUT, 0, { 1001, 1102, 1012, 1113, 1001, 1102 }, { 3003, 3306, 3014, 3317, 3003, 3306 } },
		{ TBLR, RAM_, { 2, 102, 13, 113, 3, 103 }, { 4, 304, 15, 315, 5, 305 } },
		{ TBLR, ROM_, { 3, 103, 14, 114, 4, 104 }, { 5, 305, 16, 316, 6, 306 } },
		{ TBLR, EXT_, { 13, 113, 24, 124, 14, 114 }, { 35, 337, 46, 348, 36, 338 } },
		{ TBLW, RAM_, { 2, 103, 13, 114, 3, 104 }, { 4, 305, 15, 316, 5, 306 } },
		{ TBLW, EXT_, { 12, 113, 23, 124, 13, 114 }, { 34, 337, 45, 348, 35, 338 } },
		{ BLKP, RAM_, { 3, 103, 24, 124, 4, 104 }, { 5, 305, 26, 326, 6, 306 } },
		{ BLKP, ROM_, { 4, 104, 24, 124, 4, 104 }, { 6, 306, 26, 326, 6, 306 } },
		{ BLKP, EXT_, { 14, 114, 34, 134, 14, 114 }, { 36, 338, 56, 358, 36, 338 } },
		{ BLKD, RAM_, { 3, 103, 23, 123, 3, 103 }, { 5, 305, 25, 325, 5, 305 } },
		{ BLKD, EXT_, { 104, 204, 124, 224, 104, 204 }, { 306, 608, 326, 628, 306, 608 } },
	};
	static const uint16_t tables[3] = { 0xFF40, 0x0800, 0x3000 }, places[3] = { 0xFF00, 0x1000, 0x0100 };
	for (unsigned i = 0; i < sizeof cases / sizeof *cases; ++i) {
		for (int column = 0; column < 6; ++column) {
			for (int n = 1; n < 4; n += 2) {
				begin();
				bus.rom = rom; bus.programWaits = 10; bus.dataWaits = 100; bus.portWaits = 1000;
				setCnf(&p, true); p.fetchCnf = 1; p.fetchDelay = 0;
				int place = column / 2;
				uint16_t* code = place == 0 ? p.b0 : place == 1 ? program + 0x1000 : rom + 0x100;
				bool two = cases[i].op == MAC || cases[i].op == BLKP || cases[i].op == BLKD;
				code[0] = cases[i].op | UP;
				if (two) { code[1] = cases[i].op == BLKD ? (cases[i].table == EXT_ ? 0x600 : 0x300) : tables[cases[i].table]; }
				p.acc = tables[cases[i].table];
				p.ar[1] = column & 1 ? 0x700 : 0x380;
				p.pc = places[place];
				if (n > 1) { p.repeats = 1; p.rptc = (uint8_t)(n - 1); }
				char name[80];
				snprintf(name, sizeof name, "cycles of %04X, table %d, column %d, x%d", cases[i].op, cases[i].table, column, n);
				CHECK(name, one(), n == 1 ? cases[i].once[column] : cases[i].thrice[column]);
			}
		}
	}
	// Jumps, from and to each of the three: two words, one word, and not taken
	static const int jump[3][3] = { { 2, 13, 3 }, { 22, 33, 23 }, { 2, 13, 3 } }, ret[3][3] = { { 2, 13, 3 }, { 12, 23, 13 }, { 2, 13, 3 } };
	for (int from = 0; from < 3; ++from) {
		for (int to = 0; to < 3; ++to) {
			for (int kind = 0; kind < 3; ++kind) {
				begin();
				bus.programWaits = 10;
				setCnf(&p, true); p.fetchCnf = 1; p.fetchDelay = 0;
				uint16_t* code = from == 0 ? p.b0 : from == 1 ? program + 0x1000 : rom + 0x100;
				code[0] = kind == 0 ? B : kind == 1 ? RET : BNZ; code[1] = places[to];
				p.stack[0] = places[to]; p.pc = places[from];
				CHECK("cycles of a jump", one(), kind == 0 ? jump[from][to] : kind == 1 ? ret[from][to] : from == 1 ? 22 : 2);
			}
		}
	}
	bus.rom = NULL;
}

int main(void) {
	for (unsigned i = 0; i < TMS25_PAGES; ++i) {
		bus.program[i] = bus.programWrite[i] = program + (i << TMS25_PAGE);
		bus.read[i] = bus.write[i] = data + (i << TMS25_PAGE);
	}
	bus.in = in; bus.out = out; bus.bio = bio; bus.xf = xf; bus.readOther = readOther;
	arithmetic();
	longOnes();
	accumulator();
	products();
	addresses();
	status();
	memory();
	jumps();
	interruptsAndTimer();
	cycles();
	printf(failures ? "%d failed\n" : "all passed\n", failures);
	return failures != 0;
}
