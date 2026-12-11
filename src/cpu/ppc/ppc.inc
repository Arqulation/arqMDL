/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The PowerPC 603e, from Motorola's "Programming Environments for 32-Bit Microprocessors" (the PEM) and
// "MPC603e RISC Microprocessor User's Manual" (the 603e manual). Everything the 603e runs: the user
// instruction set (fsqrt and fsqrts, which the 603e lacks, are illegal), the time base and decrementer,
// the 603e's address translation (block address translation, segments, and its two TLBs, which miss
// into software: tlbli and tlbld), its exceptions, the temporary GPRs its TLB-miss handlers use, and
// the doze, nap and sleep modes (which wait for an interrupt). Not here: caches (dcbt, dcbf, icbi and the
// like do nothing; dcbz clears its 32 bytes), little-endian mode beyond the 603e's address munging, the
// direct-store interface (which the 603e lacks), and the checkstop's halt is all a machine check with
// MSR[ME] clear does. Cycles are counted as MAME counts them (its PowerPC front end), so that a trace
// of a game lines up with MAME's.
//
// Before including it, the machine defines:
//   ppc                              its struct PPC (an lvalue)
//   PPC_FETCH(a)                     an instruction word at a physical address (word-aligned)
//   PPC_READ8(a), PPC_READ16(a), PPC_READ32(a), PPC_READ64(a)       its bus, big-endian, at physical
//   PPC_WRITE8(a, v), PPC_WRITE16(a, v), PPC_WRITE32(a, v), PPC_WRITE64(a, v)   addresses aligned to
//                                                                    the size
// and may define:
//   PPC_LOG(...)                     what is worth knowing that a game did (printf's arguments)
//   PPC_HOOK()                       called before each instruction (a trace or a debugger)
//   PPC_UNDEFINED()                  an instruction gave a result the PEM leaves undefined (a division
//                                    by zero): for tools/ppcfuzz.c
// and gets ppcPower, ppcReset, ppcRun and ppcSetInput.
//
// Floating point is done in the host's double precision, which IEEE 754 makes the PowerPC's own on
// x86-64 and AArch64 as long as the compiler doesn't fuse a multiply and an add (-ffp-contract=off). The
// FPSCR's flags come from the host's (fenv.h); what the host decides differently (which NaN an operation
// gives, single precision's fused multiply-adds) is done here by the PEM's rules. fres and frsqrte give
// the correctly rounded result, more exact than the 603e's estimates.

#include "ppc.h"

#include <fenv.h>
#include <math.h>
#include <setjmp.h>
#include <string.h>

#ifndef PPC_LOG
#define PPC_LOG(...) ((void) 0)
#endif
#ifndef PPC_HOOK
#define PPC_HOOK() ((void) 0)
#endif
#ifndef PPC_UNDEFINED
#define PPC_UNDEFINED() ((void) 0)
#endif
#if defined(__GNUC__)
#define PPC_INLINE inline __attribute__((always_inline))
#define PPC_UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
#define PPC_INLINE inline
#define PPC_UNLIKELY(x) (x)
#endif

// An exception raised in the middle of an instruction goes back to ppcRun's loop from here, the
// exception's state already set up.
static jmp_buf ppc_jmp;

// ---- Fields and bits

#define PPC_RD ((ppc.op >> 21) & 31)
#define PPC_RA ((ppc.op >> 16) & 31)
#define PPC_RB ((ppc.op >> 11) & 31)
#define PPC_RC ((ppc.op >> 6) & 31)
#define PPC_SIMM ((uint32_t) (int32_t) (int16_t) ppc.op)
#define PPC_UIMM (ppc.op & 0xffff)
#define PPC_RCBIT (ppc.op & 1)
#define PPC_OEBIT (ppc.op & 0x400)

// rA, or 0 where rA is r0 (an address's base).
#define PPC_RA0 (PPC_RA ? ppc.gpr[PPC_RA] : 0)

static inline uint32_t ppc_rotl(uint32_t v, unsigned n) {
	n &= 31;
	return n ? v << n | v >> (32 - n) : v;
}

// The PEM's MASK(mb, me): bits mb to me (bit 0 the top), wrapping round when mb > me.
static inline uint32_t ppc_mask(unsigned mb, unsigned me) {
	uint32_t const m = (0xffffffffu >> mb) ^ (me == 31 ? 0 : 0xffffffffu >> (me + 1));
	return mb <= me ? m : ~m;
}

static inline uint32_t ppc_bswap32(uint32_t v) {
	return v >> 24 | (v >> 8 & 0xff00) | (v << 8 & 0xff0000) | v << 24;
}

// ---- The condition register

static inline void ppc_setCrField(unsigned n, uint32_t f) {
	unsigned const shift = 28 - 4 * n;
	ppc.cr = (ppc.cr & ~(0xfu << shift)) | f << shift;
	ppc.crInsn = ppc.insn;
}

// CR0 from a result: LT, GT or EQ, and XER[SO].
static inline void ppc_cr0(uint32_t v) {
	uint32_t const f = (int32_t) v < 0 ? 8 : v ? 4 : 2;
	ppc.cr = (ppc.cr & 0x0fffffff) | (f | ppc.xer >> 31) << 28;
	ppc.crInsn = ppc.insn;
}

static inline uint32_t ppc_crBit(unsigned n) {
	return ppc.cr >> (31 - n) & 1;
}

// ---- The machine state register and exceptions

enum {
	PPC_EXC_RESET = 0x100, PPC_EXC_MCHECK = 0x200, PPC_EXC_DSI = 0x300, PPC_EXC_ISI = 0x400,
	PPC_EXC_EXTERNAL = 0x500, PPC_EXC_ALIGN = 0x600, PPC_EXC_PROGRAM = 0x700, PPC_EXC_FPUNAVAIL = 0x800,
	PPC_EXC_DEC = 0x900, PPC_EXC_SC = 0xc00, PPC_EXC_TRACE = 0xd00, PPC_EXC_ITLBMISS = 0x1000,
	PPC_EXC_DTLBMISS_LOAD = 0x1100, PPC_EXC_DTLBMISS_STORE = 0x1200, PPC_EXC_IABR = 0x1300,
	PPC_EXC_SMI = 0x1400,
};

// A program exception's reason, in SRR1.
enum { PPC_PROG_FP = 0x00100000, PPC_PROG_ILLEGAL = 0x00080000, PPC_PROG_PRIV = 0x00040000, PPC_PROG_TRAP = 0x00020000 };

// The MSR's bits that are kept: the 603e's own and the "full function" reserved ones (bits 0 and 5-9),
// which an exception saves in SRR1 with bits 16-31.
#define PPC_MSR_KEPT 0x87c7ff73u
#define PPC_MSR_SAVED 0x87c0ffffu

static void ppc_setMsr(uint32_t v) {
	v &= PPC_MSR_KEPT;
	if ((v ^ ppc.msr) & PPC_MSR_TGPR) {
		for (int i = 0; i < 4; i++) {
			uint32_t const t = ppc.gpr[i];
			ppc.gpr[i] = ppc.tgpr[i];
			ppc.tgpr[i] = t;
		}
	}
	if ((v ^ ppc.msr) & (PPC_MSR_IR | PPC_MSR_PR | PPC_MSR_LE)) {
		ppc.fetchValid = false;
	}
	ppc.msr = v;
}

// Takes an exception: SRR0 and SRR1 as given, the MSR as the 603e manual's table 4-8 sets it, and on to
// its vector.
static void ppc_exception(uint32_t vector, uint32_t srr0, uint32_t srr1) {
	ppc.srr0 = srr0;
	ppc.srr1 = srr1;
	uint32_t msr = ppc.msr & (PPC_MSR_ILE | (vector == PPC_EXC_MCHECK ? 0 : PPC_MSR_ME) | PPC_MSR_IP);
	if (ppc.msr & PPC_MSR_ILE) {
		msr |= PPC_MSR_LE;
	}
	if (vector >= PPC_EXC_ITLBMISS && vector <= PPC_EXC_DTLBMISS_STORE) {
		msr |= PPC_MSR_TGPR;
	}
	ppc_setMsr(msr);
	ppc.pc = ppc.npc = (ppc.msr & PPC_MSR_IP ? 0xfff00000 : 0) | vector;
}

// An exception the instruction being run raises: it has no effect, and the run goes on at the vector.
static void ppc_throw(uint32_t vector, uint32_t srr0, uint32_t srr1) {
	ppc_exception(vector, srr0, srr1);
	longjmp(ppc_jmp, 1);
}

static void ppc_program(uint32_t reason) {
	ppc_throw(PPC_EXC_PROGRAM, ppc.pc, (ppc.msr & PPC_MSR_SAVED) | reason);
}

#define PPC_PRIVILEGED()                                                                                   \
	do {                                                                                                   \
		if (ppc.msr & PPC_MSR_PR) {                                                                        \
			ppc_program(PPC_PROG_PRIV);                                                                    \
		}                                                                                                  \
	} while (0)

static void ppc_illegal(void) {
	PPC_LOG("ppc: illegal instruction %08x at %08x\n", ppc.op, ppc.pc);
	ppc_program(PPC_PROG_ILLEGAL);
}

static void ppc_dsi(uint32_t ea, uint32_t dsisr) {
	ppc.dar = ea;
	ppc.dsisr = dsisr;
	ppc_throw(PPC_EXC_DSI, ppc.pc, ppc.msr & PPC_MSR_SAVED);
}

// The alignment exception: DSISR from the instruction, as the PEM's table 6-11 has it.
static void ppc_alignment(uint32_t ea) {
	uint32_t const op = ppc.op;
	uint32_t d;
	if (op >> 26 == 31) {
		d = (op >> 1 & 3) << 15 | (op >> 6 & 1) << 14 | (op >> 7 & 15) << 10;
	} else {
		d = (op >> 26 & 1) << 14 | (op >> 27 & 15) << 10;
	}
	ppc.dar = ea;
	ppc.dsisr = d | (op >> 21 & 31) << 5 | (op >> 16 & 31);
	ppc_throw(PPC_EXC_ALIGN, ppc.pc, ppc.msr & PPC_MSR_SAVED);
}

// ---- The time base and the decrementer

static inline uint64_t ppc_tb(void) {
	return ppc.tbBase + (ppc.cycles - ppc.tbCycles) / ppc.tbDivider;
}

static void ppc_setTb(uint64_t tb) {
	ppc.tbBase = tb;
	ppc.tbCycles = ppc.cycles;
}

static uint32_t ppc_dec(void) {
	int64_t const d = (int64_t) (ppc.cycles - ppc.decZero);
	int64_t const div = ppc.tbDivider;
	int64_t const ticks = d >= 0 ? d / div : -((-d + div - 1) / div);   // floor(d / div)
	return (uint32_t) (-1 - ticks);
}

static void ppc_setDec(uint32_t v) {
	ppc.decZero = ppc.cycles + ((uint64_t) v + 1) * ppc.tbDivider;
}

// ---- Address translation

enum { PPC_LOAD, PPC_STORE, PPC_IFETCH };

// Set by ppc_translate: whether the address went through a page (a TLB), not a BAT or real addressing.
static bool ppc_viaPage;

static uint32_t ppc_pteg(uint32_t hash) {
	uint32_t const sdr1 = ppc.sdr1;
	return (sdr1 & 0xfe000000) | (((sdr1 >> 16 & 0x1ff) | (hash >> 10 & sdr1 & 0x1ff)) << 16) | (hash & 0x3ff) << 6;
}

// An effective address's physical address, or the exception its access raises.
static uint32_t ppc_translate(uint32_t ea, int kind) {
	ppc_viaPage = false;
	bool const pr = (ppc.msr & PPC_MSR_PR) != 0;
	uint32_t const *bat = kind == PPC_IFETCH ? ppc.ibat : ppc.dbat;
	for (int i = 0; i < 8; i += 2) {
		uint32_t const u = bat[i];
		if (!(u & (pr ? 1 : 2))) {
			continue;
		}
		uint32_t const bl = (u & 0x1ffc) << 15;
		if ((ea ^ u) & 0xfffe0000 & ~bl) {
			continue;
		}
		uint32_t const l = bat[i + 1];
		uint32_t const pp = l & 3;
		if (pp == 0 || (kind == PPC_STORE && (pp & 1))) {
			if (kind == PPC_IFETCH) {
				ppc_throw(PPC_EXC_ISI, ea, (ppc.msr & PPC_MSR_SAVED) | 0x08000000);
			}
			ppc_dsi(ea, 0x08000000 | (kind == PPC_STORE ? 0x02000000 : 0));
		}
		return (l & 0xfffe0000) | (ea & (bl | 0x1ffff));
	}

	uint32_t const sr = ppc.sr[ea >> 28];
	if (sr & 0x80000000) {
		// a direct-store segment, which the 603e doesn't have
		if (kind == PPC_IFETCH) {
			ppc_throw(PPC_EXC_ISI, ea, (ppc.msr & PPC_MSR_SAVED) | 0x10000000);
		}
		ppc_dsi(ea, 0x04000000 | (kind == PPC_STORE ? 0x02000000 : 0));
	}
	if (kind == PPC_IFETCH && (sr & 0x10000000)) {
		ppc_throw(PPC_EXC_ISI, ea, (ppc.msr & PPC_MSR_SAVED) | 0x10000000);   // no-execute
	}
	uint32_t const vsid = sr & 0x00ffffff;
	uint32_t const key = (sr >> (pr ? 29 : 30)) & 1;
	uint32_t const tag = 0x80000000 | vsid << 7 | (ea >> 22 & 0x3f);
	unsigned const set = ea >> 12 & 31;
	struct PPCTlb *const tlb = kind == PPC_IFETCH ? ppc.itlb[set] : ppc.dtlb[set];
	uint8_t *const lru = kind == PPC_IFETCH ? &ppc.itlbLru[set] : &ppc.dtlbLru[set];
	unsigned way;
	uint32_t const page = ea >> 17 & 31;
	if (tlb[0].tag == tag && tlb[0].page == page) {
		way = 0;
	} else if (tlb[1].tag == tag && tlb[1].page == page) {
		way = 1;
	} else {
		way = *lru;
		goto miss;
	}
	{
		uint32_t const rpa = tlb[way].rpa;
		uint32_t const pp = rpa & 3;
		if (key ? pp == 0 || (kind == PPC_STORE && pp != 2) : kind == PPC_STORE && pp == 3) {
			if (kind == PPC_IFETCH) {
				ppc_throw(PPC_EXC_ISI, ea, (ppc.msr & PPC_MSR_SAVED) | 0x08000000);
			}
			ppc_dsi(ea, 0x08000000 | (kind == PPC_STORE ? 0x02000000 : 0));
		}
		if (kind == PPC_STORE && !(rpa & 0x80)) {
			goto miss;   // the page's C bit needs setting: the 603e takes a DTLB miss on store for it
		}
		*lru = way ^ 1;
		ppc_viaPage = true;
		return (rpa & 0xfffff000) | (ea & 0xfff);
	}

miss: {
	uint32_t const hash = (vsid & 0x7ffff) ^ (ea >> 12 & 0xffff);
	ppc.hash1 = ppc_pteg(hash);
	ppc.hash2 = ppc_pteg(~hash & 0x7ffff);
	uint32_t vector;
	if (kind == PPC_IFETCH) {
		ppc.imiss = ea;
		ppc.icmp = tag;
		vector = PPC_EXC_ITLBMISS;
	} else {
		ppc.dmiss = ea;
		ppc.dcmp = tag;
		vector = kind == PPC_STORE ? PPC_EXC_DTLBMISS_STORE : PPC_EXC_DTLBMISS_LOAD;
	}
	uint32_t const srr1 = (ppc.cr & 0xf0000000) | (ppc.msr & 0x07c0ffff) | key << 19 |
	                      (kind == PPC_IFETCH) << 18 | way << 17 | (kind == PPC_STORE) << 16;
	ppc_throw(vector, ppc.pc, srr1);
}
	return 0;
}

// tlbli and tlbld: the entry for EA into the way SRR1 gives, from ICMP or DCMP and RPA.
static void ppc_tlbLoad(struct PPCTlb (*tlb)[2], uint8_t *lru, uint32_t ea, uint32_t cmp) {
	unsigned const set = ea >> 12 & 31;
	unsigned const way = ppc.srr1 >> 17 & 1;
	tlb[set][way].tag = (cmp & 0xffffff80) | (ea >> 22 & 0x3f);
	tlb[set][way].page = ea >> 17 & 31;
	tlb[set][way].rpa = ppc.rpa & ~0x100u;   // no R bit in the TLB
	lru[set] = (uint8_t) (way ^ 1);
	ppc.fetchValid = false;
}

// ---- Data accesses

static PPC_INLINE uint32_t ppc_dataPa(uint32_t ea, int kind) {
	if (!(ppc.msr & PPC_MSR_DR)) {
		ppc_viaPage = false;
		return ea;
	}
	return ppc_translate(ea, kind);
}

// A little-endian access's address, munged as the 603e munges it (the PEM's section 3.1.4).
static PPC_INLINE uint32_t ppc_munge(uint32_t ea, unsigned size) {
	if (PPC_UNLIKELY(ppc.msr & PPC_MSR_LE)) {
		if (ea & (size - 1)) {
			ppc_alignment(ea);
		}
		return size < 8 ? ea ^ (8 - size) : ea;
	}
	return ea;
}

// An access that isn't aligned to its size, a byte at a time: the 603e splits it, unless it crosses
// from one page to another under page translation (the 603e manual's section 4.5.6.1).
static uint32_t ppc_readSplit(uint32_t ea, unsigned size) {
	uint32_t const pa = ppc_dataPa(ea, PPC_LOAD);
	uint32_t pa2 = pa;
	bool const crosses = (ea & 0xfff) + size > 0x1000;
	if (crosses) {
		if (ppc_viaPage) {
			ppc_alignment(ea);
		}
		pa2 = ppc_dataPa((ea + size - 1) & ~0xfffu, PPC_LOAD);
		if (ppc_viaPage) {
			ppc_alignment(ea);
		}
	}
	uint32_t v = 0;
	for (unsigned i = 0; i < size; i++) {
		uint32_t const e = ea + i;
		uint32_t const a = crosses && ((e ^ ea) & ~0xfffu) ? pa2 + (e & 0xfff) : pa + i;
		v = v << 8 | PPC_READ8(a);
	}
	return v;
}

static void ppc_writeSplit(uint32_t ea, unsigned size, uint32_t v) {
	uint32_t const pa = ppc_dataPa(ea, PPC_STORE);
	uint32_t pa2 = pa;
	bool const crosses = (ea & 0xfff) + size > 0x1000;
	if (crosses) {
		if (ppc_viaPage) {
			ppc_alignment(ea);
		}
		pa2 = ppc_dataPa((ea + size - 1) & ~0xfffu, PPC_STORE);
		if (ppc_viaPage) {
			ppc_alignment(ea);
		}
	}
	for (unsigned i = 0; i < size; i++) {
		uint32_t const e = ea + i;
		uint32_t const a = crosses && ((e ^ ea) & ~0xfffu) ? pa2 + (e & 0xfff) : pa + i;
		PPC_WRITE8(a, (uint8_t) (v >> (8 * (size - 1 - i))));
	}
}

static PPC_INLINE uint32_t ppc_read8(uint32_t ea) {
	return PPC_READ8(ppc_dataPa(ppc_munge(ea, 1), PPC_LOAD));
}

static PPC_INLINE uint32_t ppc_read16(uint32_t ea) {
	ea = ppc_munge(ea, 2);
	if (PPC_UNLIKELY(ea & 1)) {
		return ppc_readSplit(ea, 2);
	}
	return PPC_READ16(ppc_dataPa(ea, PPC_LOAD));
}

static PPC_INLINE uint32_t ppc_read32(uint32_t ea) {
	ea = ppc_munge(ea, 4);
	if (PPC_UNLIKELY(ea & 3)) {
		return ppc_readSplit(ea, 4);
	}
	return PPC_READ32(ppc_dataPa(ea, PPC_LOAD));
}

static PPC_INLINE void ppc_write8(uint32_t ea, uint32_t v) {
	PPC_WRITE8(ppc_dataPa(ppc_munge(ea, 1), PPC_STORE), (uint8_t) v);
}

static PPC_INLINE void ppc_write16(uint32_t ea, uint32_t v) {
	ea = ppc_munge(ea, 2);
	if (PPC_UNLIKELY(ea & 1)) {
		ppc_writeSplit(ea, 2, v);
		return;
	}
	PPC_WRITE16(ppc_dataPa(ea, PPC_STORE), (uint16_t) v);
}

static PPC_INLINE void ppc_write32(uint32_t ea, uint32_t v) {
	ea = ppc_munge(ea, 4);
	if (PPC_UNLIKELY(ea & 3)) {
		ppc_writeSplit(ea, 4, v);
		return;
	}
	PPC_WRITE32(ppc_dataPa(ea, PPC_STORE), v);
}

// Floating point's loads and stores: a word-aligned address, or an alignment exception.
static uint64_t ppc_read64(uint32_t ea) {
	if (ea & 3) {
		ppc_alignment(ea);
	}
	ea = ppc_munge(ea, 8);
	if (ea & 4) {
		uint64_t const hi = ppc_read32(ea);
		return hi << 32 | ppc_read32(ea + 4);
	}
	return PPC_READ64(ppc_dataPa(ea, PPC_LOAD));
}

static void ppc_write64(uint32_t ea, uint64_t v) {
	if (ea & 3) {
		ppc_alignment(ea);
	}
	ea = ppc_munge(ea, 8);
	if (ea & 4) {
		// both words' translations first, so that a fault leaves memory as it was
		ppc_dataPa(ea, PPC_STORE);
		ppc_dataPa(ea + 4, PPC_STORE);
		ppc_write32(ea, (uint32_t) (v >> 32));
		ppc_write32(ea + 4, (uint32_t) v);
		return;
	}
	PPC_WRITE64(ppc_dataPa(ea, PPC_STORE), v);
}

// ---- Instruction fetch

static PPC_INLINE uint32_t ppc_fetch(uint32_t pc) {
	if (PPC_UNLIKELY(!ppc.fetchValid || (pc & ~0xfffu) != ppc.fetchPageEa)) {
		ppc.fetchPageEa = pc & ~0xfffu;
		// (translating pc itself, which an ISI or ITLB miss gives as SRR0 and IMISS)
		ppc.fetchPagePa = ppc.msr & PPC_MSR_IR ? ppc_translate(pc, PPC_IFETCH) & ~0xfffu : ppc.fetchPageEa;
		ppc.fetchValid = true;
	}
	uint32_t a = ppc.fetchPagePa | (pc & 0xfff);
	if (PPC_UNLIKELY(ppc.msr & PPC_MSR_LE)) {
		a ^= 4;
	}
	return PPC_FETCH(a);
}

#include "ppcfpu.inc"

// ---- Special-purpose registers

static uint32_t ppc_mfspr(unsigned spr) {
	if ((spr & 0x10) && (ppc.msr & PPC_MSR_PR)) {
		ppc_program(PPC_PROG_PRIV);
	}
	switch (spr) {
	case 1: return ppc.xer;
	case 8: return ppc.lr;
	case 9: return ppc.ctr;
	case 18: return ppc.dsisr;
	case 19: return ppc.dar;
	case 22: return ppc_dec();
	case 25: return ppc.sdr1;
	case 26: return ppc.srr0;
	case 27: return ppc.srr1;
	case 272: case 273: case 274: case 275: return ppc.sprg[spr - 272];
	case 282: return ppc.ear;
	case 287: return ppc.pvr;
	case 528: case 529: case 530: case 531: case 532: case 533: case 534: case 535: return ppc.ibat[spr - 528];
	case 536: case 537: case 538: case 539: case 540: case 541: case 542: case 543: return ppc.dbat[spr - 536];
	case 976: return ppc.dmiss;
	case 977: return ppc.dcmp;
	case 978: return ppc.hash1;
	case 979: return ppc.hash2;
	case 980: return ppc.imiss;
	case 981: return ppc.icmp;
	case 982: return ppc.rpa;
	case 1008: return ppc.hid0;
	case 1009: return ppc.hid1;
	case 1010: return ppc.iabr;
	}
	PPC_LOG("ppc: mfspr %u at %08x\n", spr, ppc.pc);
	ppc_illegal();
	return 0;
}

static void ppc_mtspr(unsigned spr, uint32_t v) {
	if ((spr & 0x10) && (ppc.msr & PPC_MSR_PR)) {
		ppc_program(PPC_PROG_PRIV);
	}
	switch (spr) {
	case 1: ppc.xer = v & 0xe000007f; return;
	case 8: ppc.lr = v; return;
	case 9: ppc.ctr = v; return;
	case 18: ppc.dsisr = v; return;
	case 19: ppc.dar = v; return;
	case 22: ppc_setDec(v); return;
	case 25: ppc.sdr1 = v; return;
	case 26: ppc.srr0 = v; return;
	case 27: ppc.srr1 = v; return;
	case 272: case 273: case 274: case 275: ppc.sprg[spr - 272] = v; return;
	case 282: ppc.ear = v; return;
	case 284: ppc_setTb((ppc_tb() & 0xffffffff00000000u) | v); return;
	case 285: ppc_setTb((ppc_tb() & 0xffffffffu) | (uint64_t) v << 32); return;
	case 528: case 529: case 530: case 531: case 532: case 533: case 534: case 535:
		ppc.ibat[spr - 528] = v;
		ppc.fetchValid = false;
		return;
	case 536: case 537: case 538: case 539: case 540: case 541: case 542: case 543: ppc.dbat[spr - 536] = v; return;
	case 976: ppc.dmiss = v; return;
	case 977: ppc.dcmp = v; return;
	case 980: ppc.imiss = v; return;
	case 981: ppc.icmp = v; return;
	case 982: ppc.rpa = v; return;
	case 1008: ppc.hid0 = v; return;
	case 1010: ppc.iabr = v; return;
	case 978: case 979: case 1009: return;   // read-only: HASH1, HASH2, HID1
	case 268: case 269: return;   // the time base's read-only numbers (mftb's): Step 2's BIOS writes TBL
	                              // through 268, so the 603e can't trap on it (docs/OPEN-QUESTIONS.md)
	}
	PPC_LOG("ppc: mtspr %u, %08x at %08x\n", spr, v, ppc.pc);
	ppc_illegal();
}

// ---- Integer arithmetic

// rD = a + b + c, with XER[CA] if setCa, XER[OV] and [SO] if OE, CR0 if Rc.
static PPC_INLINE void ppc_addx(uint32_t a, uint32_t b, uint32_t c, bool setCa) {
	uint64_t const s = (uint64_t) a + b + c;
	uint32_t const r = (uint32_t) s;
	if (setCa) {
		ppc.xer = (ppc.xer & ~PPC_XER_CA) | (uint32_t) (s >> 32) << 29;
	}
	if (PPC_OEBIT) {
		if (~(a ^ b) & (a ^ r) & 0x80000000) {
			ppc.xer |= PPC_XER_SO | PPC_XER_OV;
		} else {
			ppc.xer &= ~PPC_XER_OV;
		}
	}
	ppc.gpr[PPC_RD] = r;
	if (PPC_RCBIT) {
		ppc_cr0(r);
	}
}

static PPC_INLINE void ppc_resultOv(uint32_t r, bool ov) {
	if (PPC_OEBIT) {
		if (ov) {
			ppc.xer |= PPC_XER_SO | PPC_XER_OV;
		} else {
			ppc.xer &= ~PPC_XER_OV;
		}
	}
	ppc.gpr[PPC_RD] = r;
	if (PPC_RCBIT) {
		ppc_cr0(r);
	}
}

// rA from a logical instruction (rS in the rD field), CR0 if Rc.
static PPC_INLINE void ppc_logical(uint32_t r) {
	ppc.gpr[PPC_RA] = r;
	if (PPC_RCBIT) {
		ppc_cr0(r);
	}
}

static PPC_INLINE uint32_t ppc_cmpField(bool lt, bool gt) {
	return (lt ? 8u : gt ? 4u : 2u) | ppc.xer >> 31;
}

static void ppc_trap(unsigned to, uint32_t a, uint32_t b) {
	if (((to & 16) && (int32_t) a < (int32_t) b) || ((to & 8) && (int32_t) a > (int32_t) b) || ((to & 4) && a == b) ||
	    ((to & 2) && a < b) || ((to & 1) && a > b)) {
		ppc_program(PPC_PROG_TRAP);
	}
}

// ---- Branches

// Whether a conditional branch's BO and BI take it, decrementing CTR where BO says.
static PPC_INLINE bool ppc_branchTaken(unsigned bo, unsigned bi) {
	if (!(bo & 4)) {
		ppc.ctr--;
	}
	bool const ctrOk = (bo & 4) || ((ppc.ctr != 0) ^ ((bo >> 1) & 1));
	bool const condOk = (bo & 16) || ppc_crBit(bi) == ((bo >> 3) & 1);
	return ctrOk && condOk;
}

// A branch or CR instruction folded (no cycle), unless the instruction before it wrote the CR.
static PPC_INLINE int ppc_foldCycles(void) {
	return ppc.crInsn == ppc.insn - 1 ? 1 : 0;
}

// ---- Loads and stores of several registers

static void ppc_lswx(uint32_t ea, unsigned n, unsigned rd) {
	unsigned r = rd;
	while (n) {
		uint32_t v = 0;
		for (unsigned i = 0; i < 4; i++) {
			v <<= 8;
			if (n) {
				v |= ppc_read8(ea++);
				n--;
			}
		}
		ppc.gpr[r] = v;
		r = (r + 1) & 31;
	}
}

static void ppc_stswx(uint32_t ea, unsigned n, unsigned rs) {
	unsigned r = rs;
	while (n) {
		uint32_t const v = ppc.gpr[r];
		for (unsigned i = 0; i < 4 && n; i++, n--) {
			ppc_write8(ea++, v >> (24 - 8 * i));
		}
		r = (r + 1) & 31;
	}
}

// ---- Opcode 31

// Returns the instruction's cycles.
static PPC_INLINE int ppc_op31(void) {
	uint32_t const op = ppc.op;
	unsigned const rd = PPC_RD, ra = PPC_RA, rb = PPC_RB;
	uint32_t const a = ppc.gpr[ra], b = ppc.gpr[rb], s = ppc.gpr[rd];
	switch (op >> 1 & 0x3ff) {
	// XO-form arithmetic, with OE clear and set
	case 8: case 520: ppc_addx(~a, b, 1, true); return 1;                                       // subfc
	case 10: case 522: ppc_addx(a, b, 0, true); return 1;                                       // addc
	case 40: case 552: ppc_addx(~a, b, 1, false); return 1;                                     // subf
	case 104: case 616: ppc_addx(~a, 0, 1, false); return 1;                                    // neg
	case 136: case 648: ppc_addx(~a, b, ppc.xer >> 29 & 1, true); return 1;                     // subfe
	case 138: case 650: ppc_addx(a, b, ppc.xer >> 29 & 1, true); return 1;                      // adde
	case 200: case 712: ppc_addx(~a, 0, ppc.xer >> 29 & 1, true); return 1;                     // subfze
	case 202: case 714: ppc_addx(a, 0, ppc.xer >> 29 & 1, true); return 1;                      // addze
	case 232: case 744: ppc_addx(~a, 0xffffffff, ppc.xer >> 29 & 1, true); return 1;            // subfme
	case 234: case 746: ppc_addx(a, 0xffffffff, ppc.xer >> 29 & 1, true); return 1;             // addme
	case 266: case 778: ppc_addx(a, b, 0, false); return 1;                                     // add
	case 11: case 523:                                                                          // mulhwu
		ppc_resultOv((uint32_t) (((uint64_t) a * b) >> 32), false);
		return 2;
	case 75: case 587:                                                                          // mulhw
		ppc_resultOv((uint32_t) ((uint64_t) ((int64_t) (int32_t) a * (int32_t) b) >> 32), false);
		return 2;
	case 235: case 747: {                                                                       // mullw
		int64_t const p = (int64_t) (int32_t) a * (int32_t) b;
		ppc_resultOv((uint32_t) p, p != (int32_t) p);
		return 2;
	}
	case 459: case 971:                                                                         // divwu
		// a quotient the PEM leaves undefined (by zero): 0
		if (!b) {
			PPC_UNDEFINED();
		}
		ppc_resultOv(b ? a / b : 0, b == 0);
		return 37;
	case 491: case 1003: {                                                                      // divw
		// undefined (by zero, or 0x80000000 by -1): -1 for a negative dividend, otherwise 0
		bool const bad = b == 0 || (a == 0x80000000 && b == 0xffffffff);
		if (bad) {
			PPC_UNDEFINED();
		}
		ppc_resultOv(bad ? ((int32_t) a < 0 ? 0xffffffff : 0) : (uint32_t) ((int32_t) a / (int32_t) b), bad);
		return 37;
	}

	case 0:                                                                                     // cmp
		ppc_setCrField(rd >> 2, ppc_cmpField((int32_t) a < (int32_t) b, (int32_t) a > (int32_t) b));
		return 1;
	case 32:                                                                                    // cmpl
		ppc_setCrField(rd >> 2, ppc_cmpField(a < b, a > b));
		return 1;
	case 4: ppc_trap(rd, a, b); return 2;                                                       // tw

	case 24: ppc_logical(b & 0x20 ? 0 : s << (b & 31)); return 1;                                // slw
	case 536: ppc_logical(b & 0x20 ? 0 : s >> (b & 31)); return 1;                               // srw
	case 792: {                                                                                 // sraw
		unsigned const n = b & 0x3f;
		uint32_t r;
		bool ca;
		if (n & 0x20) {
			r = (uint32_t) ((int32_t) s >> 31);
			ca = (int32_t) s < 0;
		} else {
			r = (uint32_t) ((int32_t) s >> n);
			ca = (int32_t) s < 0 && n && (s & ((1u << n) - 1));
		}
		ppc.xer = (ppc.xer & ~PPC_XER_CA) | (ca ? PPC_XER_CA : 0);
		ppc_logical(r);
		return 1;
	}
	case 824: {                                                                                 // srawi
		unsigned const n = rb;
		bool const ca = (int32_t) s < 0 && n && (s & ((1u << n) - 1));
		ppc.xer = (ppc.xer & ~PPC_XER_CA) | (ca ? PPC_XER_CA : 0);
		ppc_logical((uint32_t) ((int32_t) s >> n));
		return 1;
	}
	case 26: ppc_logical(s ? (uint32_t) __builtin_clz(s) : 32); return 1;                     // cntlzw
	case 28: ppc_logical(s & b); return 1;                                                      // and
	case 60: ppc_logical(s & ~b); return 1;                                                     // andc
	case 124: ppc_logical(~(s | b)); return 1;                                                  // nor
	case 284: ppc_logical(~(s ^ b)); return 1;                                                  // eqv
	case 316: ppc_logical(s ^ b); return 1;                                                     // xor
	case 412: ppc_logical(s | ~b); return 1;                                                    // orc
	case 444: ppc_logical(s | b); return 1;                                                     // or
	case 476: ppc_logical(~(s & b)); return 1;                                                  // nand
	case 922: ppc_logical((uint32_t) (int32_t) (int16_t) s); return 1;                          // extsh
	case 954: ppc_logical((uint32_t) (int32_t) (int8_t) s); return 1;                           // extsb

	// loads and stores, indexed
	case 23: ppc.gpr[rd] = ppc_read32(PPC_RA0 + b); return 1;                                    // lwzx
	case 55: { uint32_t const ea = a + b; ppc.gpr[rd] = ppc_read32(ea); ppc.gpr[ra] = ea; return 1; }   // lwzux
	case 87: ppc.gpr[rd] = ppc_read8(PPC_RA0 + b); return 1;                                     // lbzx
	case 119: { uint32_t const ea = a + b; ppc.gpr[rd] = ppc_read8(ea); ppc.gpr[ra] = ea; return 1; }   // lbzux
	case 279: ppc.gpr[rd] = ppc_read16(PPC_RA0 + b); return 1;                                   // lhzx
	case 311: { uint32_t const ea = a + b; ppc.gpr[rd] = ppc_read16(ea); ppc.gpr[ra] = ea; return 1; }  // lhzux
	case 343: ppc.gpr[rd] = (uint32_t) (int32_t) (int16_t) ppc_read16(PPC_RA0 + b); return 1;    // lhax
	case 375: {                                                                                 // lhaux
		uint32_t const ea = a + b;
		ppc.gpr[rd] = (uint32_t) (int32_t) (int16_t) ppc_read16(ea);
		ppc.gpr[ra] = ea;
		return 1;
	}
	case 151: ppc_write32(PPC_RA0 + b, s); return 1;                                             // stwx
	case 183: { uint32_t const ea = a + b; ppc_write32(ea, s); ppc.gpr[ra] = ea; return 1; }     // stwux
	case 215: ppc_write8(PPC_RA0 + b, s); return 1;                                              // stbx
	case 247: { uint32_t const ea = a + b; ppc_write8(ea, s); ppc.gpr[ra] = ea; return 1; }      // stbux
	case 407: ppc_write16(PPC_RA0 + b, s); return 1;                                             // sthx
	case 439: { uint32_t const ea = a + b; ppc_write16(ea, s); ppc.gpr[ra] = ea; return 1; }     // sthux
	case 534: ppc.gpr[rd] = ppc_bswap32(ppc_read32(PPC_RA0 + b)); return 1;                      // lwbrx
	case 790: {                                                                                 // lhbrx
		uint32_t const v = ppc_read16(PPC_RA0 + b);
		ppc.gpr[rd] = (v >> 8 | v << 8) & 0xffff;
		return 1;
	}
	case 662: ppc_write32(PPC_RA0 + b, ppc_bswap32(s)); return 1;                                // stwbrx
	case 918: ppc_write16(PPC_RA0 + b, (s >> 8 & 0xff) | (s & 0xff) << 8); return 1;             // sthbrx
	case 20: {                                                                                  // lwarx
		uint32_t const ea = PPC_RA0 + b;
		if (ea & 3) {
			ppc_alignment(ea);
		}
		ppc.gpr[rd] = ppc_read32(ea);
		ppc.reserved = true;
		ppc.reserveAddr = ea & ~31u;
		return 1;
	}
	case 150: {                                                                                 // stwcx.
		uint32_t const ea = PPC_RA0 + b;
		if (ea & 3) {
			ppc_alignment(ea);
		}
		bool const ok = ppc.reserved;
		if (ok) {
			ppc_write32(ea, s);
		}
		ppc.reserved = false;
		ppc_setCrField(0, (ok ? 2u : 0u) | ppc.xer >> 31);
		return 1;
	}
	case 310: case 438: {                                                                       // eciwx, ecowx
		uint32_t const ea = PPC_RA0 + b;
		if (!(ppc.ear & 0x80000000)) {
			ppc_dsi(ea, 0x00100000 | ((op >> 1 & 0x3ff) == 438 ? 0x02000000 : 0));
		}
		if (ea & 3) {
			ppc_alignment(ea);
		}
		if ((op >> 1 & 0x3ff) == 310) {
			ppc.gpr[rd] = ppc_read32(ea);
		} else {
			ppc_write32(ea, s);
		}
		return 1;
	}
	case 533: {                                                                                 // lswx
		unsigned const n = ppc.xer & 0x7f;
		if (ppc.msr & PPC_MSR_LE) {
			ppc_alignment(PPC_RA0 + b);
		}
		ppc_lswx(PPC_RA0 + b, n, rd);
		return n ? (int) (n + 3) / 4 : 1;
	}
	case 597: {                                                                                 // lswi
		unsigned const n = rb ? rb : 32;
		if (ppc.msr & PPC_MSR_LE) {
			ppc_alignment(PPC_RA0);
		}
		ppc_lswx(PPC_RA0, n, rd);
		return (int) (n + 3) / 4;
	}
	case 661: {                                                                                 // stswx
		unsigned const n = ppc.xer & 0x7f;
		if (ppc.msr & PPC_MSR_LE) {
			ppc_alignment(PPC_RA0 + b);
		}
		ppc_stswx(PPC_RA0 + b, n, rd);
		return n ? (int) (n + 3) / 4 : 1;
	}
	case 725: {                                                                                 // stswi
		unsigned const n = rb ? rb : 32;
		if (ppc.msr & PPC_MSR_LE) {
			ppc_alignment(PPC_RA0);
		}
		ppc_stswx(PPC_RA0, n, rd);
		return (int) (n + 3) / 4;
	}

	// floating point's indexed loads and stores
	case 535: case 567: case 599: case 631: case 663: case 695: case 727: case 759: case 983:
		ppc_fpLoadStoreX();
		return 1;

	// the cache: nothing to do, but dcbz clears its block
	case 54: case 86: case 246: case 278: case 982: return 1;                                    // dcbst, dcbf, dcbtst, dcbt, icbi
	case 470: PPC_PRIVILEGED(); return 1;                                                        // dcbi
	case 1014: {                                                                                // dcbz
		uint32_t const ea = (PPC_RA0 + b) & ~31u;
		uint32_t const pa = ppc_dataPa(ea, PPC_STORE);
		for (unsigned i = 0; i < 32; i += 8) {
			PPC_WRITE64(pa + i, 0);
		}
		return 1;
	}
	case 598: case 854: return 1;                                                                // sync, eieio

	// the condition register, XER and the MSR
	case 19: ppc.gpr[rd] = ppc.cr; return 1;                                                     // mfcr
	case 144: {                                                                                 // mtcrf
		unsigned const crm = op >> 12 & 0xff;
		uint32_t m = 0;
		for (int i = 0; i < 8; i++) {
			if (crm & (0x80 >> i)) {
				m |= 0xf0000000u >> (4 * i);
			}
		}
		ppc.cr = (ppc.cr & ~m) | (s & m);
		ppc.crInsn = ppc.insn;
		return 1;
	}
	case 512:                                                                                   // mcrxr
		ppc_setCrField(rd >> 2, ppc.xer >> 28);
		ppc.xer &= 0x0fffffff;
		return 1;
	case 83: PPC_PRIVILEGED(); ppc.gpr[rd] = ppc.msr; return 1;                                  // mfmsr
	case 146: PPC_PRIVILEGED(); ppc_setMsr(s); return 1;                                         // mtmsr
	case 339:                                                                                   // mfspr
		ppc.gpr[rd] = ppc_mfspr(ra | rb << 5);
		return (ra | rb << 5) == 22 ? 100 : 1;
	case 467: ppc_mtspr(ra | rb << 5, s); return 1;                                              // mtspr
	case 371: {                                                                                 // mftb
		unsigned const tbr = ra | rb << 5;
		if (tbr == 268) {
			ppc.gpr[rd] = (uint32_t) ppc_tb();
		} else if (tbr == 269) {
			ppc.gpr[rd] = (uint32_t) (ppc_tb() >> 32);
		} else {
			ppc_illegal();
		}
		return 100;
	}

	// segment registers and TLBs
	case 595: PPC_PRIVILEGED(); ppc.gpr[rd] = ppc.sr[ra & 15]; return 1;                         // mfsr
	case 659: PPC_PRIVILEGED(); ppc.gpr[rd] = ppc.sr[b >> 28]; return 1;                         // mfsrin
	case 210: PPC_PRIVILEGED(); ppc.sr[ra & 15] = s; ppc.fetchValid = false; return 1;           // mtsr
	case 242: PPC_PRIVILEGED(); ppc.sr[b >> 28] = s; ppc.fetchValid = false; return 1;           // mtsrin
	case 306: {                                                                                 // tlbie
		PPC_PRIVILEGED();
		unsigned const set = b >> 12 & 31;
		ppc.itlb[set][0].tag = ppc.itlb[set][1].tag = 0;
		ppc.dtlb[set][0].tag = ppc.dtlb[set][1].tag = 0;
		ppc.fetchValid = false;
		return 1;
	}
	case 566: PPC_PRIVILEGED(); return 1;                                                        // tlbsync
	case 978: PPC_PRIVILEGED(); ppc_tlbLoad(ppc.dtlb, ppc.dtlbLru, b, ppc.dcmp); return 1;       // tlbld
	case 1010: PPC_PRIVILEGED(); ppc_tlbLoad(ppc.itlb, ppc.itlbLru, b, ppc.icmp); return 1;      // tlbli
	}
	ppc_illegal();
	return 1;
}

// ---- Opcode 19

static PPC_INLINE int ppc_op19(void) {
	uint32_t const op = ppc.op;
	unsigned const bd = PPC_RD, ba = PPC_RA, bb = PPC_RB;
	unsigned bit;
	switch (op >> 1 & 0x3ff) {
	case 0: {                                                                                   // mcrf
		int const c = ppc_foldCycles();
		ppc_setCrField(bd >> 2, ppc.cr >> (28 - 4 * (ba >> 2)) & 15);
		return c;
	}
	case 16: {                                                                                  // bclr
		uint32_t const target = ppc.lr & ~3u;
		if (op & 1) {
			ppc.lr = ppc.pc + 4;
		}
		if (ppc_branchTaken(bd, ba)) {
			ppc.npc = target;
		}
		return 1;
	}
	case 528: {                                                                                 // bcctr
		if (op & 1) {
			ppc.lr = ppc.pc + 4;
		}
		if (ppc_branchTaken(bd | 4, ba)) {
			ppc.npc = ppc.ctr & ~3u;
		}
		return 1;
	}
	case 33: bit = !(ppc_crBit(ba) | ppc_crBit(bb)); break;                                     // crnor
	case 129: bit = ppc_crBit(ba) & !ppc_crBit(bb); break;                                      // crandc
	case 193: bit = ppc_crBit(ba) ^ ppc_crBit(bb); break;                                       // crxor
	case 225: bit = !(ppc_crBit(ba) & ppc_crBit(bb)); break;                                    // crnand
	case 257: bit = ppc_crBit(ba) & ppc_crBit(bb); break;                                       // crand
	case 289: bit = !(ppc_crBit(ba) ^ ppc_crBit(bb)); break;                                    // creqv
	case 417: bit = ppc_crBit(ba) | !ppc_crBit(bb); break;                                      // crorc
	case 449: bit = ppc_crBit(ba) | ppc_crBit(bb); break;                                       // cror
	case 50:                                                                                    // rfi
		PPC_PRIVILEGED();
		ppc_setMsr(ppc.srr1 & PPC_MSR_SAVED);
		ppc.npc = ppc.srr0 & ~3u;
		ppc.fetchValid = false;
		return 3;
	case 150: ppc.fetchValid = false; return 1;                                                 // isync
	default: ppc_illegal(); return 1;
	}
	int const c = ppc_foldCycles();
	ppc.cr = (ppc.cr & ~(0x80000000u >> bd)) | bit << (31 - bd);
	ppc.crInsn = ppc.insn;
	return c;
}

// ---- One instruction

// Runs ppc.op, at ppc.pc; returns its cycles.
static PPC_INLINE int ppc_execute(void) {
	uint32_t const op = ppc.op;
	unsigned const rd = PPC_RD, ra = PPC_RA;
	switch (op >> 26) {
	case 3: ppc_trap(rd, ppc.gpr[ra], PPC_SIMM); return 2;                                       // twi
	case 7: {                                                                                   // mulli
		ppc.gpr[rd] = (uint32_t) ((int32_t) ppc.gpr[ra] * (int32_t) PPC_SIMM);
		return 2;
	}
	case 8: {                                                                                   // subfic
		uint64_t const s = (uint64_t) ~ppc.gpr[ra] + PPC_SIMM + 1;
		ppc.gpr[rd] = (uint32_t) s;
		ppc.xer = (ppc.xer & ~PPC_XER_CA) | (uint32_t) (s >> 32) << 29;
		return 1;
	}
	case 10:                                                                                    // cmpli
		ppc_setCrField(rd >> 2, ppc_cmpField(ppc.gpr[ra] < PPC_UIMM, ppc.gpr[ra] > PPC_UIMM));
		return 1;
	case 11:                                                                                    // cmpi
		ppc_setCrField(rd >> 2, ppc_cmpField((int32_t) ppc.gpr[ra] < (int32_t) PPC_SIMM, (int32_t) ppc.gpr[ra] > (int32_t) PPC_SIMM));
		return 1;
	case 12: case 13: {                                                                         // addic, addic.
		uint64_t const s = (uint64_t) ppc.gpr[ra] + PPC_SIMM;
		uint32_t const r = (uint32_t) s;
		ppc.gpr[rd] = r;
		ppc.xer = (ppc.xer & ~PPC_XER_CA) | (uint32_t) (s >> 32) << 29;
		if (op >> 26 == 13) {
			ppc_cr0(r);
		}
		return 1;
	}
	case 14: ppc.gpr[rd] = PPC_RA0 + PPC_SIMM; return 1;                                         // addi
	case 15: ppc.gpr[rd] = PPC_RA0 + (op << 16); return 1;                                       // addis
	case 16: {                                                                                  // bc
		unsigned const bo = rd;
		int c = (bo & 16) ? 1 : ppc_foldCycles();
		uint32_t const target = (uint32_t) (int32_t) (int16_t) (op & 0xfffc) + (op & 2 ? 0 : ppc.pc);
		if (op & 1) {
			ppc.lr = ppc.pc + 4;
		}
		if (ppc_branchTaken(bo, ra)) {
			ppc.npc = target;
		}
		if (target == ppc.pc && c == 0) {
			c = 1;
		}
		return c;
	}
	case 17:                                                                                    // sc
		if (!(op & 2)) {
			ppc_illegal();
		}
		ppc_throw(PPC_EXC_SC, ppc.pc + 4, ppc.msr & PPC_MSR_SAVED);
		return 3;
	case 18: {                                                                                  // b
		uint32_t const li = (uint32_t) ((int32_t) (op << 6) >> 6) & ~3u;
		uint32_t const target = li + (op & 2 ? 0 : ppc.pc);
		if (op & 1) {
			ppc.lr = ppc.pc + 4;
		}
		ppc.npc = target;
		return target == ppc.pc ? 1 : 0;
	}
	case 19: return ppc_op19();
	case 20: {                                                                                  // rlwimi
		uint32_t const m = ppc_mask(PPC_RC, op >> 1 & 31);
		ppc_logical((ppc_rotl(ppc.gpr[rd], PPC_RB) & m) | (ppc.gpr[ra] & ~m));
		return 1;
	}
	case 21: ppc_logical(ppc_rotl(ppc.gpr[rd], PPC_RB) & ppc_mask(PPC_RC, op >> 1 & 31)); return 1;   // rlwinm
	case 23:                                                                                    // rlwnm
		ppc_logical(ppc_rotl(ppc.gpr[rd], ppc.gpr[PPC_RB]) & ppc_mask(PPC_RC, op >> 1 & 31));
		return 1;
	case 24: ppc.gpr[ra] = ppc.gpr[rd] | PPC_UIMM; return 1;                                     // ori
	case 25: ppc.gpr[ra] = ppc.gpr[rd] | PPC_UIMM << 16; return 1;                               // oris
	case 26: ppc.gpr[ra] = ppc.gpr[rd] ^ PPC_UIMM; return 1;                                     // xori
	case 27: ppc.gpr[ra] = ppc.gpr[rd] ^ PPC_UIMM << 16; return 1;                               // xoris
	case 28: ppc_cr0(ppc.gpr[ra] = ppc.gpr[rd] & PPC_UIMM); return 1;                             // andi.
	case 29: ppc_cr0(ppc.gpr[ra] = ppc.gpr[rd] & PPC_UIMM << 16); return 1;                       // andis.
	case 31: return ppc_op31();
	case 32: ppc.gpr[rd] = ppc_read32(PPC_RA0 + PPC_SIMM); return 1;                             // lwz
	case 33: { uint32_t const ea = ppc.gpr[ra] + PPC_SIMM; ppc.gpr[rd] = ppc_read32(ea); ppc.gpr[ra] = ea; return 1; }  // lwzu
	case 34: ppc.gpr[rd] = ppc_read8(PPC_RA0 + PPC_SIMM); return 1;                              // lbz
	case 35: { uint32_t const ea = ppc.gpr[ra] + PPC_SIMM; ppc.gpr[rd] = ppc_read8(ea); ppc.gpr[ra] = ea; return 1; }   // lbzu
	case 36: ppc_write32(PPC_RA0 + PPC_SIMM, ppc.gpr[rd]); return 1;                             // stw
	case 37: { uint32_t const ea = ppc.gpr[ra] + PPC_SIMM; ppc_write32(ea, ppc.gpr[rd]); ppc.gpr[ra] = ea; return 1; }  // stwu
	case 38: ppc_write8(PPC_RA0 + PPC_SIMM, ppc.gpr[rd]); return 1;                              // stb
	case 39: { uint32_t const ea = ppc.gpr[ra] + PPC_SIMM; ppc_write8(ea, ppc.gpr[rd]); ppc.gpr[ra] = ea; return 1; }   // stbu
	case 40: ppc.gpr[rd] = ppc_read16(PPC_RA0 + PPC_SIMM); return 1;                             // lhz
	case 41: { uint32_t const ea = ppc.gpr[ra] + PPC_SIMM; ppc.gpr[rd] = ppc_read16(ea); ppc.gpr[ra] = ea; return 1; }  // lhzu
	case 42: ppc.gpr[rd] = (uint32_t) (int32_t) (int16_t) ppc_read16(PPC_RA0 + PPC_SIMM); return 1;   // lha
	case 43: {                                                                                  // lhau
		uint32_t const ea = ppc.gpr[ra] + PPC_SIMM;
		ppc.gpr[rd] = (uint32_t) (int32_t) (int16_t) ppc_read16(ea);
		ppc.gpr[ra] = ea;
		return 1;
	}
	case 44: ppc_write16(PPC_RA0 + PPC_SIMM, ppc.gpr[rd]); return 1;                             // sth
	case 45: { uint32_t const ea = ppc.gpr[ra] + PPC_SIMM; ppc_write16(ea, ppc.gpr[rd]); ppc.gpr[ra] = ea; return 1; }  // sthu
	case 46: {                                                                                  // lmw
		uint32_t ea = PPC_RA0 + PPC_SIMM;
		if ((ea & 3) || (ppc.msr & PPC_MSR_LE)) {
			ppc_alignment(ea);
		}
		for (unsigned r = rd; r < 32; r++, ea += 4) {
			ppc.gpr[r] = ppc_read32(ea);
		}
		return 32 - (int) rd;
	}
	case 47: {                                                                                  // stmw
		uint32_t ea = PPC_RA0 + PPC_SIMM;
		if ((ea & 3) || (ppc.msr & PPC_MSR_LE)) {
			ppc_alignment(ea);
		}
		for (unsigned r = rd; r < 32; r++, ea += 4) {
			ppc_write32(ea, ppc.gpr[r]);
		}
		return 32 - (int) rd;
	}
	case 48: case 49: case 50: case 51: case 52: case 53: case 54: case 55:
		ppc_fpLoadStore();
		return 1;
	case 59: return ppc_fpOp59();
	case 63: return ppc_fpOp63();
	}
	ppc_illegal();
	return 1;
}

// ---- Running

// The asynchronous exceptions waiting, in the 603e manual's order (table 4-3); whether one was taken.
static bool ppc_async(void) {
	if (ppc.edges & (1u << PPC_MCP)) {
		ppc.edges &= ~(1u << PPC_MCP);
		if (!(ppc.msr & PPC_MSR_ME)) {
			PPC_LOG("ppc: checkstop at %08x\n", ppc.pc);
			ppc.halted = true;
			return true;
		}
		ppc_exception(PPC_EXC_MCHECK, ppc.pc, (ppc.msr & PPC_MSR_SAVED) | 0x00080000);   // MCP: table 4-4
		return true;
	}
	if (ppc.edges & (1u << PPC_SRESET)) {
		ppc.edges &= ~(1u << PPC_SRESET);
		ppc_exception(PPC_EXC_RESET, ppc.pc, ppc.msr & PPC_MSR_SAVED);
		return true;
	}
	if (!(ppc.msr & PPC_MSR_EE)) {
		return false;
	}
	if (ppc.lines & (1u << PPC_SMI)) {
		ppc_exception(PPC_EXC_SMI, ppc.pc, ppc.msr & PPC_MSR_SAVED);
		return true;
	}
	if (ppc.lines & (1u << PPC_INT)) {
		ppc_exception(PPC_EXC_EXTERNAL, ppc.pc, ppc.msr & PPC_MSR_SAVED);
		return true;
	}
	if (ppc.decPending) {
		ppc.decPending = false;
		ppc_exception(PPC_EXC_DEC, ppc.pc, ppc.msr & PPC_MSR_SAVED);
		return true;
	}
	return false;
}

// One instruction, as the run loop runs it (an exception it raises comes back through ppc_jmp).
static PPC_INLINE void ppcStep(void) {
	if (PPC_UNLIKELY(ppc.cycles >= ppc.decZero)) {
		ppc.decPending = true;
		ppc.decZero += (uint64_t) ppc.tbDivider << 32;
	}
	if (PPC_UNLIKELY(ppc.edges | ((ppc.lines | ppc.decPending) && (ppc.msr & PPC_MSR_EE)))) {
		if (ppc_async()) {
			ppc.cycles++;
			ppc.icount--;
			return;
		}
	}
	if (PPC_UNLIKELY((ppc.msr & PPC_MSR_POW) && (ppc.hid0 & 0x00e00000))) {
		// doze, nap or sleep: nothing runs until an interrupt, or the decrementer's next underflow
		int64_t idle = ppc.icount;
		if ((int64_t) (ppc.decZero - ppc.cycles) < idle) {
			idle = (int64_t) (ppc.decZero - ppc.cycles);
		}
		if (idle < 1) {
			idle = 1;
		}
		ppc.cycles += (uint64_t) idle;
		ppc.icount -= (int32_t) idle;
		return;
	}
	PPC_HOOK();
	ppc.npc = ppc.pc + 4;
	ppc.op = ppc_fetch(ppc.pc);
	if (PPC_UNLIKELY((ppc.iabr & 2) && ((ppc.pc ^ ppc.iabr) & ~3u) == 0)) {
		ppc_throw(PPC_EXC_IABR, ppc.pc, ppc.msr & PPC_MSR_SAVED);
	}
	int const c = ppc_execute();
	ppc.insn++;
	ppc.cycles += (uint64_t) c;
	ppc.icount -= c;
	ppc.pc = ppc.npc;
	if (PPC_UNLIKELY(ppc.msr & (PPC_MSR_SE | PPC_MSR_BE))) {
		unsigned const primary = ppc.op >> 26;
		bool const branch = primary == 16 || primary == 18 ||
		                    (primary == 19 && ((ppc.op >> 1 & 0x3ff) == 16 || (ppc.op >> 1 & 0x3ff) == 528));
		if ((ppc.msr & PPC_MSR_SE) || branch) {
			ppc_exception(PPC_EXC_TRACE, ppc.pc, ppc.msr & PPC_MSR_SAVED);
		}
	}
}

// Runs for the cycles given (and the ones left over from the last run); returns what's left over (0
// or less: the last instruction's cycles past the end).
static int32_t ppcRun(int32_t cycles) {
	ppc.icount += cycles;
	if (ppc.halted) {
		ppc.cycles += (uint64_t) (ppc.icount > 0 ? ppc.icount : 0);
		ppc.icount = ppc.icount > 0 ? 0 : ppc.icount;
		return ppc.icount;
	}
	if (setjmp(ppc_jmp)) {
		// an exception was taken in an instruction: it costs a cycle
		ppc.insn++;
		ppc.cycles++;
		ppc.icount--;
	}
	while (ppc.icount > 0 && !ppc.halted) {
		ppcStep();
	}
	return ppc.icount;
}

static void ppcSetInput(int line, bool state) {
	uint32_t const bit = 1u << line;
	if (state && !(ppc.lines & bit) && (line == PPC_MCP || line == PPC_SRESET)) {
		ppc.edges |= bit;
	}
	ppc.lines = state ? ppc.lines | bit : ppc.lines & ~bit;
}

// A hard reset: the 603e manual's table 4-9, and on to the reset vector (0xfff00100). tbDivider and pvr
// are the machine's, kept.
static void ppcReset(void) {
	uint32_t const pvr = ppc.pvr, div = ppc.tbDivider;
	uint64_t const cycles = ppc.cycles;
	memset(&ppc, 0, sizeof(ppc));
	ppc.pvr = pvr;
	ppc.tbDivider = div ? div : 4;
	ppc.cycles = cycles;
	ppc.tbCycles = cycles;
	ppc.msr = PPC_MSR_IP;
	ppc_setDec(0xffffffff);
	ppc.pc = ppc.npc = 0xfff00100;
}

// Power on: the processor version and how many of its cycles the time base counts once in (four bus
// cycles: 4 for a 603e at the bus's clock, 6 at 1.5 times it, 10 at 2.5 times).
static void ppcPower(uint32_t pvr, uint32_t tbDivider) {
	memset(&ppc, 0, sizeof(ppc));
	ppc.pvr = pvr;
	ppc.tbDivider = tbDivider;
	ppcReset();
}
