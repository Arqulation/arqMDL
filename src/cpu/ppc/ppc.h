/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef ARQ_MDL_PPC_H
#define ARQ_MDL_PPC_H

#include <stdbool.h>
#include <stdint.h>

// The PowerPC 603e (and the 603r, which runs the same programs): Model 3's main processor. Written from
// Motorola's manuals, "PowerPC Microprocessor Family: The Programming Environments for 32-Bit
// Microprocessors" (MPCFPE32B, rev. 2) and the "MPC603e RISC Microprocessor User's Manual" (rev. 3);
// MAME has no interpreter for it to port. Its state is this struct; its instructions are in ppc.inc,
// which the machine includes after defining its bus (ppc.inc lists the macros).

// The machine state register's bits.
enum {
	PPC_MSR_POW = 0x00040000, PPC_MSR_TGPR = 0x00020000, PPC_MSR_ILE = 0x00010000,
	PPC_MSR_EE = 0x8000, PPC_MSR_PR = 0x4000, PPC_MSR_FP = 0x2000, PPC_MSR_ME = 0x1000,
	PPC_MSR_FE0 = 0x0800, PPC_MSR_SE = 0x0400, PPC_MSR_BE = 0x0200, PPC_MSR_FE1 = 0x0100,
	PPC_MSR_IP = 0x0040, PPC_MSR_IR = 0x0020, PPC_MSR_DR = 0x0010, PPC_MSR_RI = 0x0002, PPC_MSR_LE = 0x0001,
};

// XER's bits (its byte count is the low seven).
enum { PPC_XER_SO = 0x80000000, PPC_XER_OV = 0x40000000, PPC_XER_CA = 0x20000000 };

// The input lines: INT (an external interrupt), SMI (a system management interrupt), MCP (a machine
// check) and SRESET (a soft reset), each held while the machine asserts it.
enum { PPC_INT, PPC_SMI, PPC_MCP, PPC_SRESET, PPC_LINES };

// The processor versions the machine can give it (its PVR).
enum { PPC_PVR_603E = 0x00060103, PPC_PVR_603R = 0x00071202 };

// One TLB entry: the 603e keeps two (instruction and data), each 32 sets of two ways, loaded by its
// TLB-miss handlers in software (tlbli, tlbld).
struct PPCTlb {
	uint32_t tag;   // valid (0x80000000), the VSID (bits 1-24) and the API (bits 26-31), as ICMP and DCMP
	uint32_t rpa;   // the RPA register's format: RPN, R, C, WIMG, PP
	uint32_t page;  // EA bits 10-14: with the API and the set, the whole page index, which the entry
	                // must match too or pages 128 KB apart in one segment alias
};

struct PPC {
	uint32_t gpr[32];
	// GPR0-3's other bank: while MSR[TGPR] is set (in a TLB-miss handler) gpr[0..3] hold the temporary
	// registers and tgpr the normal ones; otherwise the other way about.
	uint32_t tgpr[4];
	uint64_t fpr[32];   // as their bits, double precision
	uint32_t cr, xer, lr, ctr, msr, fpscr;
	// pc is the instruction being run (or next to run, between instructions); npc the one after it. op is
	// the instruction being run.
	uint32_t pc, npc, op;
	// How many instructions have run, and the last one that wrote the CR: a branch or a CR instruction
	// right after one that wrote the CR isn't folded (it costs a cycle; otherwise none), as MAME counts.
	uint32_t insn, crInsn;
	uint32_t srr0, srr1, sprg[4], dsisr, dar, sdr1, ear, pvr, hid0, hid1, iabr;
	uint32_t ibat[8], dbat[8];   // upper, lower; upper, lower; ...
	uint32_t sr[16];
	uint32_t dmiss, dcmp, hash1, hash2, imiss, icmp, rpa;
	struct PPCTlb itlb[32][2], dtlb[32][2];
	uint8_t itlbLru[32], dtlbLru[32];   // the way each set replaces next
	// lwarx's reservation (its address, granule-aligned) while one is held.
	uint32_t reserveAddr;
	bool reserved;
	// The time base and the decrementer count once every tbDivider processor cycles (four bus cycles).
	// cycles counts the processor's cycles since power-on; the time base was tbBase at tbCycles, and the
	// decrementer reaches its next underflow (from 0 to 0xffffffff) at decZero.
	uint64_t cycles, tbBase, tbCycles, decZero;
	uint32_t tbDivider;
	bool decPending;   // a decrementer exception waits for MSR[EE]
	// The input lines held (1 << PPC_INT and so on); a machine check and a soft reset are taken on the
	// line's rising edge, and wait in edges until they are.
	uint32_t lines, edges;
	// The instruction fetch's translation of its current page (pages of 4 KB), while fetchValid.
	uint32_t fetchPageEa, fetchPagePa;
	bool fetchValid;
	bool halted;      // stopped: a checkstop (a machine check with MSR[ME] clear)
	int32_t icount;   // cycles left to run
};

#endif
