/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The ADSP-21062 SHARC (src/cpu/sharc) on its own: small programs, assembled here from the encodings
// MAME's decoder reads (sharcops_table.cpp and sharcops.hxx), loaded as Model 2B loads them (host boot:
// the external port's DMA buffer, 16-bit words packed into 48-bit ones), and what each must leave in
// the registers and RAM. The results were worked out by hand from MAME's sharc.cpp, which the port
// follows, cycle counts included.

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static uint32_t extReads;  // reads of the data space outside the chip

static uint32_t dmRead(uint32_t a) {
	extReads++;
	return 0x5a000000u | (a & 0xffff);
}

static int logs;

#define sharc cpu
#define SHARC_DM_READ(a) dmRead(a)
#define SHARC_DM_WRITE(a, v) ((void) (a), (void) (v))
#define SHARC_LOG(...) (logs++, printf("  log: " __VA_ARGS__))
static struct SHARC cpu;
#include "sharc.inc"

// The encodings.
enum { COND_EQ = 0x00, COND_LT = 0x01, COND_TRUE = 0x1f };
enum { UREG_R0 = 0x00, UREG_I0 = 0x10, UREG_M0 = 0x20 };

static const uint64_t NOP = 0;
static const uint64_t IDLE = (uint64_t) 1 << 39;

// ureg = data
static uint64_t immToUreg(unsigned ureg, uint32_t data) {
	return (uint64_t) 0x0f << 40 | (uint64_t) ureg << 32 | data;
}
// DM(address) = ureg
static uint64_t uregToDm(unsigned ureg, uint32_t address) {
	return (uint64_t) 0x11 << 40 | (uint64_t) ureg << 32 | address;
}
// IF cond compute
static uint64_t compute(unsigned cond, uint32_t c) {
	return (uint64_t) 0x01 << 40 | (uint64_t) cond << 33 | c;
}
// A single-function compute: unit (0 ALU, 1 multiplier, 2 shifter), operation, Rn, Rx, Ry.
static uint32_t cu(unsigned unit, unsigned op, unsigned rn, unsigned rx, unsigned ry) {
	return unit << 20 | op << 12 | rn << 8 | rx << 4 | ry;
}
// IF cond JUMP address (direct, not delayed)
static uint64_t jump(unsigned cond, uint32_t address) {
	return (uint64_t) 0x06 << 40 | (uint64_t) cond << 33 | address;
}
// IF cond CALL address (direct, not delayed)
static uint64_t call(unsigned cond, uint32_t address) {
	return (uint64_t) 0x06 << 40 | (uint64_t) 1 << 39 | (uint64_t) cond << 33 | address;
}
// IF cond RTS
static uint64_t rts(unsigned cond) {
	return (uint64_t) 0x0a << 40 | (uint64_t) cond << 33;
}
// LCNTR = count, DO (pc + offset) UNTIL LCE
static uint64_t doCounter(unsigned count, int offset) {
	return (uint64_t) 0x0c << 40 | (uint64_t) count << 24 | ((uint32_t) offset & 0xffffff);
}
// IF cond DM(Ii, Mm) = ureg (post-modify), with a compute
static uint64_t uregToDmPostmod(unsigned cond, unsigned i, unsigned m, unsigned ureg, uint32_t c) {
	return (uint64_t) 0x5 << 44 | (uint64_t) i << 41 | (uint64_t) m << 38 | (uint64_t) cond << 33 |
			(uint64_t) 1 << 31 | (uint64_t) ureg << 23 | c;
}

static int failures;

static void check(const char* what, uint64_t got, uint64_t want) {
	if (got != want) {
		printf("FAIL %s: got %llx, want %llx\n", what, (unsigned long long) got, (unsigned long long) want);
		failures++;
	}
}

static uint32_t dm(uint32_t a) {
	return sharc_dm_read32(a);
}

// Resets the core for host boot and sends it a program (prog[k] goes to 0x20000 + k) through the
// external port's DMA buffer, three 16-bit words to an instruction, low first, as Model 2B's host does.
static void boot(const uint64_t* prog, unsigned count) {
	sharcPower();
	sharcReset(SHARC_BOOT_HOST);
	unsigned n = 0;
	for (unsigned k = 0; k < count; k++) {
		for (unsigned w = 0; w < 3; w++) {
			sharcExternalDmaWrite(n++, (prog[k] >> (16 * w)) & 0xffff);
		}
	}
	for (unsigned k = 0; k < count; k++) {
		check("program loaded", sharc_pm_read48(0x20000 + k), prog[k]);
	}
}

static void testIntegerAlu(void) {
	printf("integer ALU\n");
	uint64_t prog[0x20] = { 0 };
	prog[0x04] = immToUreg(UREG_R0 + 15, 0xdead);  // not run: MAME's pipeline starts past it
	prog[0x05] = immToUreg(UREG_R0 + 0, 5);
	prog[0x06] = immToUreg(UREG_R0 + 1, 7);
	prog[0x07] = compute(COND_TRUE, cu(0, 0x01, 2, 0, 1));  // R2 = R0 + R1
	prog[0x08] = compute(COND_TRUE, cu(0, 0x02, 3, 0, 1));  // R3 = R0 - R1
	prog[0x09] = immToUreg(UREG_R0 + 4, 0x7fffffff);
	prog[0x0a] = compute(COND_TRUE, cu(0, 0x01, 5, 4, 0));  // R5 = R4 + R0 (overflows)
	prog[0x0b] = compute(COND_TRUE, cu(0, 0x02, 6, 1, 1));  // R6 = R1 - R1
	prog[0x0c] = IDLE;
	boot(prog, 0x0d);
	uint32_t const flags = SHARC_AZ | SHARC_AN | SHARC_AV | SHARC_AC;

	sharcRun(3);
	check("R2 = 5 + 7", cpu.r[2], 12);
	check("5 + 7: no flags", cpu.astat & flags, 0);
	sharcRun(1);
	check("R3 = 5 - 7", cpu.r[3], 0xfffffffe);
	check("5 - 7: AN", cpu.astat & flags, SHARC_AN);
	sharcRun(2);
	check("R5 = 0x7fffffff + 5", cpu.r[5], 0x80000004);
	check("overflow: AV AN", cpu.astat & flags, SHARC_AV | SHARC_AN);
	check("overflow: AOS", cpu.stky & SHARC_AOS, SHARC_AOS);
	check("integer: AF clear", cpu.astat & SHARC_AF, 0);
	sharcRun(1);
	check("R6 = 7 - 7", cpu.r[6], 0);
	check("7 - 7: AZ AC", cpu.astat & flags, SHARC_AZ | SHARC_AC);
	sharcRun(1);
	check("idle", cpu.idle, 1);
	check("idle pc", cpu.pc, 0x2000c);
	sharcRun(100);
	check("still idle", cpu.pc, 0x2000c);
	check("icount used up", (uint32_t) cpu.icount, 0);
	check("0x20004 not run", cpu.r[15], 0);
	check("nothing fatal", cpu.fatal, 0);
}

static void testFloat(void) {
	printf("floating point\n");
	uint64_t prog[0x20] = { 0 };
	unsigned k = 5;
	prog[k++] = immToUreg(UREG_R0 + 0, 0x3fc00000);         // 1.5
	prog[k++] = immToUreg(UREG_R0 + 1, 0x40200000);         // 2.5
	prog[k++] = compute(COND_TRUE, cu(0, 0x81, 2, 0, 1));   // F2 = F0 + F1
	prog[k++] = compute(COND_TRUE, cu(1, 0x30, 3, 0, 1));   // F3 = F0 * F1
	prog[k++] = compute(COND_TRUE, cu(0, 0xc9, 4, 3, 0));   // R4 = FIX F3
	prog[k++] = immToUreg(UREG_R0 + 5, 0xc0200000);         // -2.5
	prog[k++] = compute(COND_TRUE, cu(0, 0xc9, 6, 5, 0));   // R6 = FIX F5 (to nearest even)
	prog[k++] = immToUreg(UREG_R0 + 7, 0xfffffffd);         // -3
	prog[k++] = compute(COND_TRUE, cu(0, 0xca, 8, 7, 0));   // F8 = FLOAT R7
	prog[k++] = immToUreg(UREG_R0 + 9, 0x7f800000);         // +inf
	prog[k++] = immToUreg(UREG_R0 + 10, 0xff800000);        // -inf
	prog[k++] = compute(COND_TRUE, cu(0, 0x81, 11, 9, 10)); // F11 = F9 + F10: NaN
	unsigned const nanAt = k;
	prog[k++] = immToUreg(UREG_R0 + 12, 0x4f000000);        // 2^31
	prog[k++] = compute(COND_TRUE, cu(0, 0xc9, 13, 12, 0)); // R13 = FIX F12: out of range
	prog[k++] = IDLE;
	boot(prog, k);

	sharcRun(3);
	check("F2 = 1.5 + 2.5", cpu.r[2], 0x40800000);
	check("fadd: AF", cpu.astat & SHARC_AF, SHARC_AF);
	sharcRun(1);
	check("F3 = 1.5 * 2.5", cpu.r[3], 0x40700000);
	sharcRun(1);
	check("FIX 3.75", cpu.r[4], 4);
	sharcRun(2);
	check("FIX -2.5", cpu.r[6], 0xfffffffe);
	sharcRun(2);
	check("FLOAT -3", cpu.r[8], 0xc0400000);
	check("FLOAT -3: AN", cpu.astat & (SHARC_AN | SHARC_AZ), SHARC_AN);
	sharcRun((int) nanAt - 14);
	check("inf + -inf", cpu.r[11], 0xffffffff);
	check("inf + -inf: AI", cpu.astat & SHARC_AI, SHARC_AI);
	check("inf + -inf: AIS", cpu.stky & SHARC_AIS, SHARC_AIS);
	sharcRun(2);
	check("FIX 2^31", cpu.r[13], 0x80000000);
	check("FIX 2^31: AN", cpu.astat & (SHARC_AN | SHARC_AZ | SHARC_AI), SHARC_AN);
	sharcRun(1);
	check("idle", cpu.idle, 1);
	check("nothing fatal", cpu.fatal, 0);
}

static void testFlow(void) {
	printf("loop, call, jumps, DAG\n");
	uint64_t prog[0x40] = { 0 };
	prog[0x05] = immToUreg(UREG_R0 + 0, 0);
	prog[0x06] = immToUreg(UREG_R0 + 1, 1);
	prog[0x07] = immToUreg(UREG_I0, 0x20100);
	prog[0x08] = immToUreg(UREG_M0, 2);
	prog[0x09] = doCounter(5, 3);                                           // LCNTR = 5, DO 0x2000c UNTIL LCE
	prog[0x0a] = compute(COND_TRUE, cu(0, 0x01, 0, 0, 1));                  //   R0 = R0 + R1
	prog[0x0b] = uregToDmPostmod(COND_TRUE, 0, 0, UREG_R0 + 0, 0);          //   DM(I0, M0) = R0
	prog[0x0c] = NOP;                                                       //   (the loop's end)
	prog[0x0d] = call(COND_TRUE, 0x20020);
	prog[0x0e] = immToUreg(UREG_R0 + 3, 0x111);
	prog[0x0f] = compute(COND_TRUE, cu(0, 0x02, 4, 0, 1));                  // R4 = R0 - R1 (4)
	prog[0x10] = jump(COND_EQ, 0x20030);                                    // not taken
	prog[0x11] = immToUreg(UREG_R0 + 6, 0x222);
	prog[0x12] = compute(COND_TRUE, cu(0, 0x02, 4, 1, 1));                  // R4 = R1 - R1 (0)
	prog[0x13] = jump(COND_EQ, 0x20030);                                    // taken
	prog[0x14] = immToUreg(UREG_R0 + 7, 0x333);                             // skipped
	prog[0x15] = IDLE;
	prog[0x20] = immToUreg(UREG_R0 + 2, 0x99);                              // the subroutine
	prog[0x21] = rts(COND_TRUE);
	prog[0x30] = immToUreg(UREG_R0 + 8, 0x444);
	prog[0x31] = IDLE;
	boot(prog, 0x32);

		sharcRun(5);
	check("in the loop", cpu.lstkp, 1);
	check("loop counter", cpu.curlcntr, 5);
	check("loop end", cpu.laddr.addr, 0x2000c);
	check("loop type", cpu.laddr.loop_type, 3);
	sharcRun(15);
	check("loop done", cpu.lstkp, 0);
	check("R0 after 5 turns", cpu.r[0], 5);
	for (uint32_t i = 0; i < 5; i++) {
		check("DM written", dm(0x20100 + 2 * i), i + 1);
		check("DM between", dm(0x20101 + 2 * i), 0);
	}
	check("I0 post-modified", cpu.dag1.i[0], 0x2010a);
	sharcRun(1);
	check("called", cpu.pc, 0x20020);
	check("return address", cpu.pcstk, 0x2000e);
	check("PC stack", cpu.pcstkp, 1);
	sharcRun(2);
	check("R2 in the subroutine", cpu.r[2], 0x99);
	check("PC stack empty", cpu.pcstkp, 0);
	check("PC stack empty: PCEM", cpu.stky & SHARC_PCEM, SHARC_PCEM);
	sharcRun(6);
	check("R3 after the return", cpu.r[3], 0x111);
	check("R6 after the jump not taken", cpu.r[6], 0x222);
	check("jumped", cpu.pc, 0x20030);
	sharcRun(2);
	check("R7 skipped", cpu.r[7], 0);
	check("R8 at the jump's target", cpu.r[8], 0x444);
	check("idle", cpu.idle, 1);
	check("idle pc", cpu.pc, 0x20031);
	check("nothing fatal", cpu.fatal, 0);
}

static void testDma(void) {
	printf("DMA 7 started by the core\n");
	uint64_t prog[0x20] = { 0 };
	unsigned k = 5;
	prog[k++] = immToUreg(UREG_R0, 0x20200);
	prog[k++] = uregToDm(UREG_R0, 0x48);    // II7
	prog[k++] = immToUreg(UREG_R0, 1);
	prog[k++] = uregToDm(UREG_R0, 0x49);    // IM7
	prog[k++] = uregToDm(UREG_R0, 0x4e);    // EM7
	prog[k++] = immToUreg(UREG_R0, 4);
	prog[k++] = uregToDm(UREG_R0, 0x4a);    // C7
	prog[k++] = uregToDm(UREG_R0, 0x4f);    // EC7
	prog[k++] = immToUreg(UREG_R0, 0x400000);
	prog[k++] = uregToDm(UREG_R0, 0x4d);    // EI7
	prog[k++] = immToUreg(UREG_R0, 1);
	prog[k++] = uregToDm(UREG_R0, 0x1d);    // DMAC7: DEN, from external, no packing
	unsigned const written = k - 5;
	boot(prog, k);  // (NOPs after)

	// MAME's timer fires 30 cycles after the writing instruction started: after the 29 that follow it.
	sharcRun((int) written);
	check("control", cpu.dma[7].control, 1);
	check("timer armed", (uint32_t) cpu.iop_delay_cycles, 29);
	sharcRun(28);
	check("not started after 28", cpu.dma_status, 0);
	sharcRun(1);
	check("started after 29", cpu.dma_status, 0x80);
	check("IOP DMA status", sharcIopRead(0x37), 0x80);
	check("nothing moved yet", dm(0x20200), 0);
	check("no external reads yet", extReads, 0);
	sharcRun(1);
	check("first word", dm(0x20200), 0x5a000000);
	check("second word not yet", dm(0x20201), 0);
	check("still running", cpu.dma_status, 0x80);
	sharcRun(3);
	check("last word", dm(0x20203), 0x5a000003);
	check("no fifth word", dm(0x20204), 0);
	check("done", cpu.dma_status, 0);
	check("DMA 7 interrupt latched", cpu.irptl & (1u << 17), 1u << 17);
	check("masked: not pending", (uint32_t) cpu.irq_pending, 0);
	check("external reads", extReads, 4);
	check("nothing fatal", cpu.fatal, 0);

	// The host's IOP writes are 16 bits at a time (SYSCON's HPM after reset), low half first.
	sharcExternalIopWrite(0x48, 0x5678);
	check("half written", cpu.dma[7].int_index, 0x20200);
	sharcExternalIopWrite(0x48, 0x1234);
	check("host IOP write", cpu.dma[7].int_index, 0x12345678);
}

int main(void) {
	printf("struct SHARC: %zu bytes\n", sizeof(struct SHARC));
	testIntegerAlu();
	testFloat();
	testFlow();
	testDma();
	if (logs) {
		printf("%d log lines\n", logs);
	}
	if (failures) {
		printf("%d FAILED\n", failures);
		return 1;
	}
	printf("all passed\n");
	return 0;
}
