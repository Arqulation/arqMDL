/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The PowerPC 603e (src/cpu/ppc) on its own: what tools/ppcfuzz.c can't check against qemu-ppc, which
// runs user programs only. Exceptions and their SRR0, SRR1, DAR and DSISR, the BATs, the page tables
// walked by TLB-miss handlers in software (written after the 603e manual's own, section 5.5.2), the
// temporary GPRs, the decrementer and time base, the input lines, tracing, the instruction address
// breakpoint and the power-saving modes. Programs are assembled here from the PEM's instruction
// formats; what each must leave was worked out by hand from the PEM and the 603e manual.

#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum { MEM_SIZE = 0x1000000 };
static uint8_t mem[MEM_SIZE];

static uint32_t rd32(uint32_t a) {
	a &= MEM_SIZE - 1;
	return (uint32_t) mem[a] << 24 | (uint32_t) mem[a + 1] << 16 | (uint32_t) mem[a + 2] << 8 | mem[a + 3];
}
static void wr32(uint32_t a, uint32_t v) {
	a &= MEM_SIZE - 1;
	mem[a] = (uint8_t) (v >> 24);
	mem[a + 1] = (uint8_t) (v >> 16);
	mem[a + 2] = (uint8_t) (v >> 8);
	mem[a + 3] = (uint8_t) v;
}

#define ppc cpu
#define PPC_FETCH(a) rd32(a)
#define PPC_READ8(a) mem[(a) & (MEM_SIZE - 1)]
#define PPC_READ16(a) (uint32_t) (mem[(a) & (MEM_SIZE - 1)] << 8 | mem[((a) + 1) & (MEM_SIZE - 1)])
#define PPC_READ32(a) rd32(a)
#define PPC_READ64(a) ((uint64_t) rd32(a) << 32 | rd32((a) + 4))
#define PPC_WRITE8(a, v) (mem[(a) & (MEM_SIZE - 1)] = (uint8_t) (v))
#define PPC_WRITE16(a, v) (mem[(a) & (MEM_SIZE - 1)] = (uint8_t) ((v) >> 8), mem[((a) + 1) & (MEM_SIZE - 1)] = (uint8_t) (v))
#define PPC_WRITE32(a, v) wr32(a, v)
#define PPC_WRITE64(a, v) (wr32(a, (uint32_t) ((uint64_t) (v) >> 32)), wr32((a) + 4, (uint32_t) (v)))
static struct PPC cpu;
#include "ppc.inc"

// ---- The assembler: the PEM's instruction formats

static uint32_t D(unsigned op, unsigned rt, unsigned ra, uint32_t imm) {
	return op << 26 | rt << 21 | ra << 16 | (imm & 0xffff);
}
static uint32_t X(unsigned op, unsigned rt, unsigned ra, unsigned rb, unsigned xo) {
	return op << 26 | rt << 21 | ra << 16 | rb << 11 | xo << 1;
}
#define LI(rt, v) D(14, rt, 0, v)
#define ADDI(rt, ra, v) D(14, rt, ra, v)
#define LIS(rt, v) D(15, rt, 0, v)
#define ORI(ra, rs, v) D(24, rs, ra, v)
#define ANDI_(ra, rs, v) D(28, rs, ra, v)
#define LWZ(rt, d, ra) D(32, rt, ra, d)
#define LWZU(rt, d, ra) D(33, rt, ra, d)
#define STW(rs, d, ra) D(36, rs, ra, d)
#define LFD(ft, d, ra) D(50, ft, ra, d)
#define LMW(rt, d, ra) D(46, rt, ra, d)
#define LWARX(rt, ra, rb) X(31, rt, ra, rb, 20)
#define CMPW(crf, ra, rb) X(31, (crf) << 2, ra, rb, 0)
#define TW(to, ra, rb) X(31, to, ra, rb, 4)
#define MFMSR(rt) X(31, rt, 0, 0, 83)
#define MTMSR(rs) X(31, rs, 0, 0, 146)
#define MFSPR(rt, spr) X(31, rt, (spr) & 31, (spr) >> 5, 339)
#define MTSPR(spr, rs) X(31, rs, (spr) & 31, (spr) >> 5, 467)
#define MFTB(rt) X(31, rt, 268 & 31, 268 >> 5, 371)
#define MTCRF(crm, rs) (31u << 26 | (rs) << 21 | (crm) << 12 | 144 << 1)
#define TLBLD(rb) X(31, 0, 0, rb, 978)
#define TLBLI(rb) X(31, 0, 0, rb, 1010)
#define B(off) (18u << 26 | ((uint32_t) (off) & 0x3fffffc))
#define BC(bo, bi, off) (16u << 26 | (bo) << 21 | (bi) << 16 | ((uint32_t) (off) & 0xfffc))
#define SELF B(0)
#define SC 0x44000002u
#define RFI 0x4c000064u
#define NOP ORI(0, 0, 0)

enum { SRR0 = 26, SRR1 = 27, DEC = 22, CTR = 9, DMISS = 976, DCMP = 977, HASH1 = 978, HASH2 = 979, IMISS = 980,
	ICMP = 981, RPA = 982, HTAB = 0x400000, CODE = 0x2000, DATA = 0x3000 };

static void put(uint32_t a, int n, const uint32_t *code) {
	for (int i = 0; i < n; i++) {
		wr32(a + 4 * (uint32_t) i, code[i]);
	}
}
#define PUT(a, ...) put(a, (int) (sizeof((uint32_t[]) {__VA_ARGS__}) / 4), (uint32_t[]) {__VA_ARGS__})

static int failures;
static const char *test;
#define CHECK(what, got, want)                                                                              \
	do {                                                                                                    \
		uint64_t const g_ = (got), w_ = (want);                                                             \
		if (g_ != w_) {                                                                                     \
			printf("%s: %s is %llx, not %llx\n", test, what, (unsigned long long) g_, (unsigned long long) w_); \
			failures++;                                                                                     \
		}                                                                                                   \
	} while (0)

// A fresh processor, out of reset with its vectors at 0, each vector a loop on itself; the program at
// CODE, run with the MSR given.
static void start(const char *name, uint32_t msr) {
	test = name;
	memset(mem, 0, sizeof(mem));
	for (uint32_t v = 0x100; v <= 0x1400; v += 0x100) {
		wr32(v, SELF);
	}
	ppcPower(PPC_PVR_603E, 4);
	cpu.msr = msr;
	cpu.pc = CODE;
}

static void run(int32_t cycles) {
	ppcRun(cycles);
}

// ---- The tests

static void resetState(void) {
	test = "reset";
	memset(mem, 0, sizeof(mem));
	PUT(0xfff00100 & (MEM_SIZE - 1), LI(3, 5), SELF);
	ppcPower(PPC_PVR_603E, 4);
	CHECK("pc", cpu.pc, 0xfff00100);
	CHECK("msr", cpu.msr, PPC_MSR_IP);
	CHECK("dec", ppc_dec(), 0xffffffff);
	run(100);
	CHECK("r3", cpu.gpr[3], 5);
	CHECK("pc after", cpu.pc, 0xfff00104);
}

static void systemCall(void) {
	uint32_t const msr = PPC_MSR_PR | PPC_MSR_FP | PPC_MSR_ME | PPC_MSR_EE;
	start("sc and rfi", msr);
	PUT(CODE, LI(3, 1), SC, ADDI(3, 3, 10), SELF);
	PUT(0xc00, ADDI(3, 3, 100), MFSPR(4, SRR0), MFSPR(5, SRR1), MFMSR(6), RFI);
	run(200);
	CHECK("r3", cpu.gpr[3], 111);
	CHECK("srr0", cpu.gpr[4], CODE + 8);
	CHECK("srr1", cpu.gpr[5], msr);
	CHECK("handler's msr", cpu.gpr[6], PPC_MSR_ME);
	CHECK("msr", cpu.msr, msr);
	CHECK("pc", cpu.pc, CODE + 12);
}

static void program(void) {
	start("privileged", PPC_MSR_PR | PPC_MSR_ME);
	PUT(CODE, NOP, MFMSR(3));
	run(100);
	CHECK("pc", cpu.pc, 0x700);
	CHECK("srr0", cpu.srr0, CODE + 4);
	CHECK("srr1", cpu.srr1, 0x00040000 | PPC_MSR_PR | PPC_MSR_ME);
	CHECK("msr", cpu.msr, PPC_MSR_ME);

	start("supervisor SPR from user", PPC_MSR_PR);
	PUT(CODE, MFSPR(3, SRR0));
	run(100);
	CHECK("pc", cpu.pc, 0x700);
	CHECK("srr1", cpu.srr1, 0x00040000 | PPC_MSR_PR);

	start("illegal", 0);
	PUT(CODE, 0);
	run(100);
	CHECK("pc", cpu.pc, 0x700);
	CHECK("srr0", cpu.srr0, CODE);
	CHECK("srr1", cpu.srr1, 0x00080000);

	start("unknown SPR", 0);
	PUT(CODE, MFSPR(3, 1023));
	run(100);
	CHECK("pc", cpu.pc, 0x700);
	CHECK("srr1", cpu.srr1, 0x00080000);

	start("trap", 0);
	PUT(CODE, TW(4, 3, 3));
	run(100);
	CHECK("pc", cpu.pc, 0x700);
	CHECK("srr0", cpu.srr0, CODE);
	CHECK("srr1", cpu.srr1, 0x00020000);

	start("trap not taken", 0);
	PUT(CODE, TW(8, 3, 3), LI(4, 9), SELF);
	run(100);
	CHECK("r4", cpu.gpr[4], 9);

	start("FP unavailable", 0);
	PUT(CODE, LFD(1, 0, 0));
	run(100);
	CHECK("pc", cpu.pc, 0x800);
	CHECK("srr0", cpu.srr0, CODE);

	start("FP enabled exception", PPC_MSR_FP | PPC_MSR_FE0 | PPC_MSR_FE1);
	cpu.fpscr = 0x10;   // ZE
	cpu.fpr[1] = 0x3ff0000000000000u;
	PUT(CODE, X(63, 3, 1, 2, 18), SELF);   // fdiv f3, f1, f2 (by +0)
	run(100);
	CHECK("pc", cpu.pc, 0x700);
	CHECK("srr0", cpu.srr0, CODE);
	CHECK("srr1", cpu.srr1, 0x00100000 | PPC_MSR_FP | PPC_MSR_FE0 | PPC_MSR_FE1);
	CHECK("f3 (suppressed)", cpu.fpr[3], 0);
	CHECK("fpscr", cpu.fpscr, 0xc4000010);   // FX FEX ZX ZE
}

static void alignment(void) {
	start("unaligned lwz", 0);
	PUT(DATA, 0x11223344, 0x55667788);
	PUT(CODE, LI(3, DATA + 1), LWZ(4, 0, 3), SELF);
	run(100);
	CHECK("r4", cpu.gpr[4], 0x22334455);

	start("unaligned lfd", PPC_MSR_FP);
	PUT(CODE, LI(3, DATA + 2), LFD(1, 0, 3));
	run(100);
	CHECK("pc", cpu.pc, 0x600);
	CHECK("srr0", cpu.srr0, CODE + 4);
	CHECK("dar", cpu.dar, DATA + 2);
	CHECK("dsisr", cpu.dsisr, 0x2400 | 1 << 5 | 3);   // the PEM's table 6-11: lfd's opcode bits, rD, rA

	start("unaligned lmw", 0);
	PUT(CODE, LI(3, DATA + 2), LMW(30, 0, 3));
	run(100);
	CHECK("pc", cpu.pc, 0x600);
	CHECK("dar", cpu.dar, DATA + 2);

	start("unaligned lwarx", 0);
	PUT(CODE, LI(3, DATA + 2), LWARX(4, 0, 3));
	run(100);
	CHECK("pc", cpu.pc, 0x600);
	CHECK("dsisr", cpu.dsisr, 4 << 5);   // lwarx's extended opcode's bits (none set), rD, rA (0)
}

// Block address translation: EA 0x80000000-0x8001ffff onto PA 0x00100000, read-write for the
// supervisor; then read-only.
static void bats(void) {
	start("BAT", PPC_MSR_DR);
	cpu.dbat[0] = 0x80000002;   // BEPI 0x8000, 128 KB, Vs
	cpu.dbat[1] = 0x00100002;   // BRPN 0x0010, PP read-write
	wr32(0x100010, 0xdeadbeef);
	PUT(CODE, LIS(3, 0x8000), LWZ(4, 0x10, 3), STW(4, 0x20, 3), SELF);
	run(100);
	CHECK("r4", cpu.gpr[4], 0xdeadbeef);
	CHECK("stored", rd32(0x100020), 0xdeadbeef);

	start("BAT read-only", PPC_MSR_DR);
	cpu.dbat[0] = 0x80000002;
	cpu.dbat[1] = 0x00100001;
	PUT(CODE, LIS(3, 0x8000), STW(4, 0x20, 3));
	run(100);
	CHECK("pc", cpu.pc, 0x300);
	CHECK("srr0", cpu.srr0, CODE + 4);
	CHECK("dar", cpu.dar, 0x80000020);
	CHECK("dsisr", cpu.dsisr, 0x0a000000);

	start("BAT user", PPC_MSR_DR | PPC_MSR_PR);   // Vs alone: no match for the user, so on to a segment
	cpu.dbat[0] = 0x80000002;
	cpu.dbat[1] = 0x00100002;
	cpu.sr[8] = 0x80000000;   // a direct-store segment
	PUT(CODE, LIS(3, 0x8000), LWZ(4, 0x10, 3));
	run(100);
	CHECK("pc", cpu.pc, 0x300);
	CHECK("dsisr", cpu.dsisr, 0x04000000);
}

// The TLB-miss handlers, after the 603e manual's (section 5.5.2): search the primary PTEG, then the
// secondary, load the TLB with the PTE found, and mark it referenced (and changed, for a store). A PTE
// not found goes on to an endless loop at 0x1f00.
static void handlers(void) {
	// (data) 0x1100: load miss; 0x1200: store miss or C = 0
	for (uint32_t v = 0x1000; v <= 0x1200; v += 0x100) {
		bool const store = v == 0x1200, instr = v == 0x1000;
		uint32_t const set = store ? 0x180 : 0x100;
		PUT(v,
		    MFSPR(2, HASH1), LI(1, 8), MFSPR(0, CTR), MFSPR(3, instr ? ICMP : DCMP), ADDI(2, 2, -8),
		    /* +0x14 */ MTSPR(CTR, 1),
		    /* +0x18 */ LWZU(1, 8, 2), CMPW(0, 1, 3), BC(0, 2, -8) | 0 /* bdnzf eq */, BC(4, 2, 0x2c),   // bne second
		    LWZ(1, 4, 2), MTSPR(CTR, 0), MFSPR(0, instr ? IMISS : DMISS), MFSPR(3, SRR1), MTCRF(0x80, 3),
		    ORI(1, 1, set), MTSPR(RPA, 1), STW(1, 4, 2), instr ? TLBLI(0) : TLBLD(0), RFI,
		    /* +0x50: second */ ANDI_(1, 3, 0x40), BC(4, 2, 0x1f00) | 2 /* bne 0x1f00 */, MFSPR(2, HASH2),
		    ORI(3, 3, 0x40), LI(1, 8), ADDI(2, 2, -8), B(0x14 - 0x68));
	}
	wr32(0x1f00, SELF);
}

static uint32_t pteg(uint32_t hash) {
	return HTAB | (hash & 0x3ff) << 6;   // HTABMASK 0: a 64 KB table
}

static void tlb(void) {
	start("DTLB miss", PPC_MSR_DR | PPC_MSR_ME);
	handlers();
	cpu.sdr1 = HTAB;
	cpu.sr[3] = 0x20000123;   // Kp, VSID 0x123
	// EA 0x30005000 onto PA 0x00500000, read-write: its PTE in the primary PTEG's third slot
	uint32_t const hash = 0x123 ^ 0x5, pte = pteg(hash) + 16;
	wr32(pte, 0x80000000 | 0x123 << 7);
	wr32(pte + 4, 0x00500002);
	wr32(0x500010, 0x13572468);
	cpu.gpr[0] = 0x11, cpu.gpr[1] = 0x22, cpu.gpr[2] = 0x33, cpu.gpr[3] = 0x30000000;
	cpu.cr = 0xa0000000;
	PUT(CODE, LWZ(6, 0x5010, 3), STW(6, 0x5020, 3), LWZ(7, 0x5020, 3), SELF);
	run(1000);
	CHECK("pc", cpu.pc, CODE + 12);
	CHECK("r6", cpu.gpr[6], 0x13572468);
	CHECK("r7", cpu.gpr[7], 0x13572468);
	CHECK("stored", rd32(0x500020), 0x13572468);
	CHECK("r0", cpu.gpr[0], 0x11);
	CHECK("r1", cpu.gpr[1], 0x22);
	CHECK("r2", cpu.gpr[2], 0x33);
	CHECK("r3", cpu.gpr[3], 0x30000000);
	CHECK("cr", cpu.cr, 0xa0000000);
	// rfi copies SRR1's bit 0 to the MSR's, a reserved bit the PEM has kept: in a TLB-miss handler's
	// SRR1, CR0's LT (set here)
	CHECK("msr", cpu.msr, 0x80000000 | PPC_MSR_DR | PPC_MSR_ME);
	CHECK("PTE's R and C", rd32(pte + 4), 0x00500182);
	CHECK("hash1", cpu.hash1, pteg(hash));
	CHECK("hash2", cpu.hash2, pteg(~hash & 0x7ffff));
	CHECK("dmiss", cpu.dmiss, 0x30005020);   // the store's miss (C = 0), the last
	CHECK("dcmp", cpu.dcmp, 0x80000000 | 0x123 << 7);
	CHECK("dtlb", cpu.dtlb[5][0].rpa, 0x00500082);   // its tlbld: C, no R

	start("DTLB miss to the secondary PTEG", PPC_MSR_DR);
	handlers();
	cpu.sdr1 = HTAB;
	cpu.sr[3] = 0x00000123;
	uint32_t const pte2 = pteg(~(0x123u ^ 0x405) & 0x7ffff) + 56;
	wr32(pte2, 0x80000040 | 0x123 << 7 | 1);   // H, API 1 (EA 0x30405000)
	wr32(pte2 + 4, 0x00700002);
	wr32(0x700008, 0x600d600d);
	PUT(CODE, LIS(3, 0x3040), LWZ(6, 0x5008, 3), SELF);
	run(1000);
	CHECK("r6", cpu.gpr[6], 0x600d600d);
	CHECK("PTE's R", rd32(pte2 + 4), 0x00700102);

	start("DTLB miss, no PTE", PPC_MSR_DR);
	handlers();
	cpu.sdr1 = HTAB;
	cpu.sr[3] = 0x00000123;
	cpu.cr = 0x50000000;
	PUT(CODE, LIS(3, 0x3000), LWZ(6, 0x6000, 3), SELF);
	run(1000);
	CHECK("pc", cpu.pc, 0x1f00);
	CHECK("srr0", cpu.srr0, CODE + 4);
	CHECK("srr1", cpu.srr1, 0x50000000 | PPC_MSR_DR | 0 << 19);   // CR0, KEY (Ks clear), DTLB, way 0, load
	CHECK("msr", cpu.msr, PPC_MSR_TGPR);
	CHECK("dmiss", cpu.dmiss, 0x30006000);

	start("ITLB miss", PPC_MSR_IR | PPC_MSR_DR | PPC_MSR_PR);
	handlers();
	cpu.sdr1 = HTAB;
	cpu.sr[3] = 0x60000123;   // Ks and Kp
	uint32_t const ihash = 0x123 ^ 0x6;
	wr32(pteg(ihash), 0x80000000 | 0x123 << 7);
	wr32(pteg(ihash) + 4, 0x00600002);
	wr32(pteg(0x123 ^ 0x5), 0x80000000 | 0x123 << 7);
	wr32(pteg(0x123 ^ 0x5) + 4, 0x00500001);   // read-only to a key of 1
	PUT(0x600000, LI(8, 77), LIS(3, 0x3000), LWZ(9, 0x5000, 3), STW(9, 0x5000, 3));
	cpu.pc = 0x30006000;
	run(1000);
	CHECK("r8", cpu.gpr[8], 77);
	CHECK("pc", cpu.pc, 0x300);   // the store: a protection DSI
	CHECK("srr0", cpu.srr0, 0x3000600c);
	CHECK("dsisr", cpu.dsisr, 0x0a000000);
	CHECK("dar", cpu.dar, 0x30005000);
	CHECK("imiss", cpu.imiss, 0x30006000);
	CHECK("icmp", cpu.icmp, 0x80000000 | 0x123 << 7);
	CHECK("itlb", cpu.itlb[6][0].rpa, 0x00600002);

	// EA 0x30005000 and 0x30025000 share a set (EA bits 15-19) and an API (bits 4-9): the entry for
	// the first mustn't answer for the second, which differs in bits 10-14
	start("DTLB pages that share a set and an API", PPC_MSR_DR);
	handlers();
	cpu.sdr1 = HTAB;
	cpu.sr[3] = 0x00000123;
	wr32(pteg(0x123 ^ 0x05), 0x80000000 | 0x123 << 7);
	wr32(pteg(0x123 ^ 0x05) + 4, 0x00500002);
	wr32(pteg(0x123 ^ 0x25), 0x80000000 | 0x123 << 7);
	wr32(pteg(0x123 ^ 0x25) + 4, 0x00700002);
	wr32(0x500000, 0x11111111);
	wr32(0x700000, 0x77777777);
	PUT(CODE, LIS(3, 0x3000), LWZ(6, 0x5000, 3), LIS(3, 0x3002), LWZ(7, 0x5000, 3), SELF);
	run(1000);
	CHECK("r6", cpu.gpr[6], 0x11111111);
	CHECK("r7", cpu.gpr[7], 0x77777777);
	CHECK("dmiss", cpu.dmiss, 0x30025000);

	start("mtspr to the time base's read-only number", 0);
	PUT(CODE, LI(3, 0), MTSPR(268, 3), LI(4, 5), SELF);
	run(100);
	CHECK("pc", cpu.pc, CODE + 12);
	CHECK("r4", cpu.gpr[4], 5);

	start("tlbie", PPC_MSR_DR);
	handlers();
	cpu.sdr1 = HTAB;
	cpu.sr[3] = 0x00000123;
	wr32(pte, 0x80000000 | 0x123 << 7);
	wr32(pte + 4, 0x00500182);
	PUT(CODE, LIS(3, 0x3000), LWZ(6, 0x5000, 3), ADDI(4, 3, 0x5000), X(31, 0, 0, 4, 306) /* tlbie */,
	    LWZ(6, 0x5004, 3), SELF);
	run(1000);
	CHECK("dmiss (missed again)", cpu.dmiss, 0x30005004);
}

static void decrementer(void) {
	start("decrementer", PPC_MSR_EE);
	PUT(CODE, LI(3, 10), MTSPR(DEC, 3), SELF);
	run(30);
	CHECK("pc before", cpu.pc, CODE + 8);
	run(30);
	CHECK("pc", cpu.pc, 0x900);
	CHECK("srr0", cpu.srr0, CODE + 8);
	CHECK("srr1", cpu.srr1, PPC_MSR_EE);

	start("decrementer, EE late", 0);
	PUT(CODE, LI(3, 1), MTSPR(DEC, 3), LI(4, 0), ADDI(4, 4, 1), ADDI(4, 4, 1), ADDI(4, 4, 1), ADDI(4, 4, 1),
	    ADDI(4, 4, 1), ADDI(4, 4, 1), ADDI(4, 4, 1), ADDI(4, 4, 1), ADDI(4, 4, 1), ADDI(4, 4, 1), ORI(5, 5, PPC_MSR_EE),
	    MTMSR(5), LI(6, 1), SELF);
	run(100);
	CHECK("pc", cpu.pc, 0x900);
	CHECK("srr0", cpu.srr0, CODE + 0x3c);
	CHECK("r4", cpu.gpr[4], 10);

	start("time base", 0);
	PUT(CODE, NOP, NOP, NOP, NOP, NOP, NOP, NOP, NOP, MFTB(3), SELF);
	run(9);
	CHECK("tb", cpu.gpr[3], 2);   // 8 cycles at 4 a tick (mftb's 100 come after)
	run(200);
	CHECK("tb later", ppc_tb(), cpu.cycles / 4);
}

static void lines(void) {
	start("external interrupt", PPC_MSR_EE | PPC_MSR_ME);
	PUT(CODE, NOP, SELF);
	run(10);
	ppcSetInput(PPC_INT, true);
	run(10);
	CHECK("pc", cpu.pc, 0x500);
	CHECK("srr0", cpu.srr0, CODE + 4);

	start("external interrupt masked", PPC_MSR_ME);
	PUT(CODE, NOP, SELF);
	ppcSetInput(PPC_INT, true);
	run(10);
	CHECK("pc", cpu.pc, CODE + 4);

	start("machine check", PPC_MSR_ME);
	PUT(CODE, NOP, SELF);
	ppcSetInput(PPC_MCP, true);
	run(10);
	CHECK("pc", cpu.pc, 0x200);
	CHECK("srr1", cpu.srr1, 0x00080000 | PPC_MSR_ME);   // MCP (the 603e manual's table 4-4)
	CHECK("msr", cpu.msr, 0);

	start("checkstop", 0);
	PUT(CODE, NOP, SELF);
	ppcSetInput(PPC_MCP, true);
	run(10);
	CHECK("halted", cpu.halted, 1);

	start("soft reset", PPC_MSR_IP | PPC_MSR_ME);
	PUT(CODE, NOP, SELF);
	wr32(0xf00100, SELF);
	ppcSetInput(PPC_SRESET, true);
	run(10);
	CHECK("pc", cpu.pc, 0xfff00100);
	CHECK("msr", cpu.msr, PPC_MSR_IP | PPC_MSR_ME);
}

static void tracing(void) {
	start("single step", PPC_MSR_SE);
	PUT(CODE, LI(3, 1), LI(4, 2));
	run(10);
	CHECK("pc", cpu.pc, 0xd00);
	CHECK("srr0", cpu.srr0, CODE + 4);
	CHECK("r4", cpu.gpr[4], 0);

	start("branch trace", PPC_MSR_BE);
	PUT(CODE, LI(3, 1), B(8), LI(3, 2), LI(4, 2));
	run(10);
	CHECK("pc", cpu.pc, 0xd00);
	CHECK("srr0", cpu.srr0, CODE + 12);
	CHECK("r3", cpu.gpr[3], 1);

	start("instruction breakpoint", 0);
	cpu.iabr = (CODE + 8) | 2;
	PUT(CODE, LI(3, 1), LI(4, 2), LI(5, 3));
	run(10);
	CHECK("pc", cpu.pc, 0x1300);
	CHECK("srr0", cpu.srr0, CODE + 8);
	CHECK("r5", cpu.gpr[5], 0);
}

static void powerSaving(void) {
	start("doze", PPC_MSR_EE);
	cpu.hid0 = 0x00800000;   // DOZE
	PUT(CODE, LI(3, 100), MTSPR(DEC, 3), LIS(4, PPC_MSR_POW >> 16), ORI(4, 4, PPC_MSR_EE), MTMSR(4), LI(5, 1));
	run(400);
	CHECK("pc dozing", cpu.pc, CODE + 20);   // the decrementer underflows at cycle 1 + 101 * 4
	run(100);
	CHECK("pc", cpu.pc, 0x900);
	CHECK("srr0", cpu.srr0, CODE + 20);
	CHECK("msr", cpu.msr, 0);
	CHECK("r5", cpu.gpr[5], 0);
}

int main(void) {
	resetState();
	systemCall();
	program();
	alignment();
	bats();
	tlb();
	decrementer();
	lines();
	tracing();
	powerSaving();
	if (failures) {
		printf("%d failed\n", failures);
		return 1;
	}
	printf("ppc tests passed\n");
	return 0;
}
