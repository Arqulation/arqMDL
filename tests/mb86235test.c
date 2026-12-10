/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The MB86235 "TGPx4" (src/cpu/mb86235) on its own: small programs, assembled here from the encodings
// MAME's interpreter reads (mb86235ops.cpp), and what each must leave in the registers, RAM, FIFOs and
// on the external bus. The results were worked out by hand from MAME's mb86235ops.cpp and
// mb86235.cpp's execute_run, which the port follows, cycle counts included.

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static uint64_t prog[0x1000];

static uint32_t extWrites, extLastAddr, extLastData;

static uint32_t extRead(uint32_t a) {
	return 0x5a000000u ^ a;
}

static void extWrite(uint32_t a, uint32_t v) {
	extWrites++;
	extLastAddr = a;
	extLastData = v;
}

// A FIFO as MAME's gen_fifo keeps it (Model 2C's are 8 deep); popping it empty stalls the core.
struct Fifo {
	uint32_t v[16];
	int n;
};
static struct Fifo fin, fout;
static int pops, emptyPops, clears;

static int logs;

static void mb86235Stall(void);

static uint32_t fifoPop(void) {
	pops++;
	if (fin.n == 0) {
		emptyPops++;
		mb86235Stall();
		return 0;
	}
	uint32_t const v = fin.v[0];
	memmove(fin.v, fin.v + 1, sizeof fin.v[0] * (size_t) --fin.n);
	return v;
}

static void fifoPush(struct Fifo* f, uint32_t v) {
	if (f->n < 16) {
		f->v[f->n++] = v;
	}
}

#define mb86235 cpu
#define MB86235_PROGRAM_READ(a) prog[a]
#define MB86235_EXT_READ(a) extRead(a)
#define MB86235_EXT_WRITE(a, v) extWrite((a), (v))
#define MB86235_FIFOIN_EMPTY() (fin.n == 0)
#define MB86235_FIFOIN_FULL() (fin.n >= 8)
#define MB86235_FIFOIN_POP() fifoPop()
#define MB86235_FIFOIN_CLEAR() (clears++, fin.n = 0)
#define MB86235_FIFOOUT_EMPTY() (fout.n == 0)
#define MB86235_FIFOOUT_FULL() (fout.n >= 8)
#define MB86235_FIFOOUT_PUSH(v) fifoPush(&fout, (v))
#define MB86235_FIFOOUT_CLEAR() (clears++, fout.n = 0)
#define MB86235_LOG(...) (logs++, printf("  log: " __VA_ARGS__))
static struct MB86235 cpu;
#include "mb86235.inc"

/*****************************************************************************/
// The encodings.

// Transfer registers (get_transfer_reg and set_transfer_reg).
enum {
	MA0 = 0x00, AA0 = 0x08, EB = 0x10, EO = 0x13, SP = 0x14, AR0 = 0x18, MB0 = 0x20, AB0 = 0x28,
	PR = 0x30, FI = 0x31, FO0 = 0x32, PRP = 0x36, PWP = 0x37,
};
// ALU and multiplier sources (get_alureg, get_mulreg) and destinations (set_alureg).
enum { S_AA = 0x00, S_AB = 0x08, S_MA = 0x00, S_PR = 0x10, S_PRINC = 0x11, S_PRZERO = 0x13, S_C1 = 0x19, S_CM1 = 0x1a };
enum { D_MA = 0, D_MB = 8, D_AA = 16, D_AB = 24 };
enum {
	FADD = 0x00, FSUBZ = 0x03, NOP = 0x07, FEA = 0x08, CFI = 0x0e, CFIB = 0x0f, ADD = 0x10, ASR = 0x1e,
};
enum { C_NOP = 0x00, C_REP = 0x01, C_PUSH = 0x04, C_POP = 0x05, C_DBcc = 0x10, C_DBNcc = 0x11, C_DJMP = 0x12, C_DCALL = 0x1a, C_DRET = 0x1b };
enum { CC_OFE = 23 };

// Type 6: a control op with the ALU or the multiplier (do_alu1).
#define TYPE(t) ((uint64_t) (t) << 61)
#define ALU1(aop, s1, s2, d) (((uint64_t) 1 << 41) | ((uint64_t) (aop) << 56) | ((uint64_t) (s1) << 52) | ((uint64_t) (s2) << 47) | ((uint64_t) (d) << 42))
#define ALUNOP ALU1(NOP, S_AA, S_AA, 0)

static uint64_t alu(uint32_t aop, uint32_t s1, uint32_t s2, uint32_t d) {
	return TYPE(6) | ALU1(aop, s1, s2, d);
}

static uint64_t mul(int fmul, uint32_t s1, uint32_t s2, uint32_t d) {
	return TYPE(6) | ((uint64_t) (fmul ? 1 : 0) << 56) | ((uint64_t) s1 << 52) | ((uint64_t) s2 << 47) | ((uint64_t) d << 42);
}

static uint64_t ctl(uint32_t cop, uint32_t ef1, uint32_t ef2) {
	return TYPE(6) | ALUNOP | ((uint64_t) cop << 22) | ((uint64_t) ef1 << 16) | ef2;
}

// Type 7: an immediate to a register.
static uint64_t imm(uint32_t dr, uint32_t v) {
	return TYPE(7) | ((uint64_t) v << 27) | ((uint64_t) dr << 19);
}

// Type 5, no external transfer: register or address (sr, dr 0x40 and up: A bus, 0x60 B bus) to
// register or address, the address mode in bits 0-3, ARy in 4-6.
static uint64_t xfer(uint32_t sr, uint32_t dr, uint32_t mode) {
	return TYPE(5) | ALUNOP | ((uint64_t) sr << 31) | ((uint64_t) dr << 24) | mode;
}

// Type 5, external: EB + EO to dr (toInt) or sr to EB + EO, then EO += disp (6 bits, signed).
static uint64_t xferExt(int toInt, uint32_t reg, uint32_t disp) {
	return TYPE(5) | ALUNOP | ((uint64_t) 1 << 38) | ((uint64_t) (toInt ? 1 : 0) << 37) | ((uint64_t) (disp & 0x3f) << 31) | ((uint64_t) reg << 24);
}

/*****************************************************************************/

static int failures;

static void check(const char* what, uint64_t got, uint64_t want) {
	if (got != want) {
		printf("FAIL %s: %llx, want %llx\n", what, (unsigned long long) got, (unsigned long long) want);
		failures++;
	}
}

static void start(void) {
	memset(prog, 0, sizeof prog);
	mb86235Power();
	mb86235Reset();
	fin.n = fout.n = 0;
	pops = emptyPops = clears = 0;
	extWrites = 0;
	logs = 0;
}

static void testFloat(void) {
	start();
	prog[0] = imm(AA0, 0x3fc00000);                      // 1.5
	prog[1] = imm(AA0 + 1, 0x40100000);                  // 2.25
	prog[2] = alu(FADD, S_AA + 0, S_AA + 1, D_AA + 2);    // 3.75
	prog[3] = alu(FSUBZ, S_AA + 1, S_AA + 0, D_AA + 3);   // 1.5 - 2.25 < 0: ZC, 0
	prog[4] = alu(FEA, S_AA + 0, 2, D_AA + 4);            // exponent 0x7f | 0x81: 0x7f800000
	mb86235Run(5);
	check("float: AA2", cpu.aa[2], 0x40700000);
	check("float: AA3", cpu.aa[3], 0);
	check("float: AA4", cpu.aa[4], 0x7f800000);
	check("float: ST", cpu.st, MB86235_ZC);
	check("float: PC", cpu.pc, 5);
	check("float: icount", (uint32_t) cpu.icount, 0);
}

static void testInteger(void) {
	start();
	prog[0] = imm(AA0, 5);
	prog[1] = alu(ADD, S_AA + 0, S_CM1, D_AA + 1);        // 5 + -1
	prog[2] = imm(AA0 + 2, 0x43960000);                  // 300.0
	prog[3] = alu(CFIB, S_AA + 2, 0, D_AA + 3);           // AV, 255
	prog[4] = imm(AA0 + 4, 0xc0000000);                  // -2.0
	prog[5] = alu(CFIB, S_AA + 4, 0, D_AA + 5);           // AU, AZ, 0 (AV stays)
	prog[6] = alu(CFI, S_AA + 2, 0, D_AA + 6);            // 300
	prog[7] = imm(AB0, 0x80000010);
	prog[8] = alu(ASR, S_AB + 0, 4, D_AA + 7);            // 0xf8000001, AN
	mb86235Run(9);
	check("integer: AA1", cpu.aa[1], 4);
	check("integer: AA3", cpu.aa[3], 0xff);
	check("integer: AA5", cpu.aa[5], 0);
	check("integer: AA6", cpu.aa[6], 300);
	check("integer: AA7", cpu.aa[7], 0xf8000001);
	check("integer: ST", cpu.st, MB86235_AV | MB86235_AU | MB86235_AN);
}

static void testMultiplier(void) {
	start();
	prog[0] = imm(MA0, 0x40400000);                      // 3.0
	prog[1] = mul(1, S_MA + 0, 0x19, D_AB + 0);           // 3.0 * 0.0: MZ, MU
	prog[2] = mul(0, S_MA + 0, S_CM1, D_AB + 1);          // 0x40400000 * -1: MN (MU stays)
	mb86235Run(3);
	check("multiplier: AB0", cpu.ab[0], 0);
	check("multiplier: AB1", cpu.ab[1], 0xbfc00000);
	check("multiplier: ST", cpu.st, MB86235_MU | MB86235_MN);
}

static void testPr(void) {
	start();
	prog[0] = imm(PR, 11);
	prog[1] = imm(PR, 22);
	prog[2] = imm(PR, 33);
	prog[3] = alu(ADD, S_AA + 0, S_PRINC, D_AA + 0);      // 0 + 11
	prog[4] = alu(ADD, S_AA + 0, S_PRINC, D_AA + 0);      // 11 + 22
	prog[5] = alu(ADD, S_AA + 0, S_PRZERO, D_AA + 0);     // 33 + 33, PRP back to 0
	prog[6] = imm(PRP, 30);                              // MAME stops here
	mb86235Run(7);
	check("pr: AA0", cpu.aa[0], 66);
	check("pr: PRP", cpu.prp, 0);
	check("pr: PWP", cpu.pwp, 3);
	check("pr: fatal", cpu.fatal, 1);
	check("pr: logs", (uint32_t) logs, 1);
}

static void testBranches(void) {
	start();
	prog[0x00] = ctl(C_DJMP, 0, 0x10);    // 2 cycles
	prog[0x01] = imm(AA0, 1);             // its delay slot
	prog[0x02] = imm(AA0, 2);             // jumped over
	prog[0x10] = imm(AA0 + 1, 3);
	prog[0x11] = ctl(C_DCALL, 0, 0x20);   // pushes 0x13
	prog[0x12] = imm(AA0 + 2, 4);
	prog[0x20] = ctl(C_DRET, 0, 0);
	prog[0x21] = imm(AA0 + 3, 5);
	prog[0x13] = imm(AA0 + 4, 6);
	mb86235Run(9);
	check("branches: AA0", cpu.aa[0], 1);
	check("branches: AA1", cpu.aa[1], 3);
	check("branches: AA2", cpu.aa[2], 4);
	check("branches: AA3", cpu.aa[3], 5);
	check("branches: AA4", cpu.aa[4], 6);
	check("branches: PC", cpu.pc, 0x14);
	check("branches: PCP", cpu.pcp, 0);
	check("branches: PCS0", cpu.pcs[0], 0x13);
	check("branches: icount", (uint32_t) cpu.icount, 0);
}

static void testRepeat(void) {
	start();
	prog[0] = imm(AA0, 0);
	prog[1] = ctl(C_REP, 0, 3);
	prog[2] = alu(ADD, S_AA + 0, S_C1, D_AA + 0);   // three times
	prog[3] = imm(AA0 + 1, 7);
	mb86235Run(6);
	check("repeat: AA0", cpu.aa[0], 3);
	check("repeat: AA1", cpu.aa[1], 7);
	check("repeat: PC", cpu.pc, 4);
	check("repeat: RPC", cpu.rpc, 1);
	check("repeat: ST", cpu.st & MB86235_RP, 0);
}

static void testStall(void) {
	start();
	prog[0] = xfer(FI, AA0 + 1, 0);
	prog[1] = imm(AA0 + 2, 9);
	prog[2] = imm(AR0, 5);
	prog[3] = xfer(FI, 0x40, 1);           // FI to A RAM [AR0++]
	cpu.aa[1] = 0x1111;
	mb86235Run(1);                          // empty: stalls, writes 0
	check("stall: AA1 first", cpu.aa[1], 0);
	check("stall: stalled", cpu.has_stalled, 1);
	check("stall: fifo_pc", cpu.fifo_pc, 0);
	check("stall: PC", cpu.pc, 1);
	mb86235Run(1);                          // again
	check("stall: empty pops", (uint32_t) emptyPops, 2);
	check("stall: PC again", cpu.pc, 1);
	fifoPush(&fin, 0xabc);
	mb86235Run(1);
	check("stall: AA1", cpu.aa[1], 0xabc);
	check("stall: cleared", cpu.has_stalled, 0);
	check("stall: PC after", cpu.pc, 1);
	mb86235Run(2);
	check("stall: AA2", cpu.aa[2], 9);
	cpu.ram_a[5] = 0x2222;
	mb86235Run(1);                          // empty: [AR0] gets 0, AR0 stays
	check("stall: RAM first", cpu.ram_a[5], 0);
	check("stall: AR0 kept", cpu.ar[0], 5);
	fifoPush(&fin, 0x77);
	mb86235Run(1);
	check("stall: RAM", cpu.ram_a[5], 0x77);
	check("stall: AR0 stepped", cpu.ar[0], 6);
	check("stall: PC end", cpu.pc, 4);
	check("stall: pops", (uint32_t) pops, 5);
}

static void testFifoOutStack(void) {
	start();
	prog[0] = imm(AA0, 0x1234);
	prog[1] = xfer(AA0, FO0, 0);
	prog[2] = imm(SP, 0x10);
	prog[3] = ctl(C_PUSH, 0, AA0 << 6);
	prog[4] = ctl(C_POP, 0, MB0 << 6);
	prog[5] = ctl(C_DBcc, CC_OFE, 0x30);    // not empty: no branch
	prog[6] = ctl(C_DBNcc, CC_OFE, 0x30);   // branch
	prog[7] = imm(AA0 + 1, 1);
	prog[0x30] = imm(AA0 + 2, 2);
	mb86235Run(11);
	check("fifo out: count", (uint32_t) fout.n, 1);
	check("fifo out: value", fout.v[0], 0x1234);
	check("stack: RAM B", cpu.ram_b[0xf], 0x1234);
	check("stack: MB0", cpu.mb[0], 0x1234);
	check("stack: SP", cpu.sp, 0x10);
	check("fifo out: AA1", cpu.aa[1], 1);
	check("fifo out: AA2", cpu.aa[2], 2);
	check("fifo out: PC", cpu.pc, 0x31);
	check("fifo out: icount", (uint32_t) cpu.icount, 0);
}

static void testExternal(void) {
	start();
	prog[0] = imm(EB, 0x800000);
	prog[1] = imm(EO, 4);
	prog[2] = xferExt(1, AA0 + 1, 2);                   // EB + EO to AA1, EO 6
	prog[3] = xferExt(0, AA0 + 1, 0x3f);                // AA1 to EB + EO, EO 5
	prog[4] = imm(AR0, 0x500);
	prog[5] = xfer(0x40, AA0 + 2, 0);                   // A bus [AR0]: outside, EB's top bits
	prog[6] = 0x6000000000000000u;                       // type 3: MAME stops
	mb86235Run(7);
	check("external: AA1", cpu.aa[1], 0x5a800004);
	check("external: writes", extWrites, 1);
	check("external: write address", extLastAddr, 0x800006);
	check("external: write data", extLastData, 0x5a800004);
	check("external: AA2", cpu.aa[2], 0x5a800500);
	check("external: EO", cpu.eo, 5);
	check("external: fatal", cpu.fatal, 1);
	check("external: PC", cpu.pc, 7);
}

int main(void) {
	testFloat();
	testInteger();
	testMultiplier();
	testPr();
	testBranches();
	testRepeat();
	testStall();
	testFifoOutStack();
	testExternal();
	if (failures) {
		printf("mb86235test: %d failures\n", failures);
		return 1;
	}
	printf("mb86235test: all passed\n");
	return 0;
}
