/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "../jit-internal.h"
#include "../../../../arqulators/emit/a64/emit.h"
#include "../../../../arqulators/emit/codemem.h"
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The AArch64 backend, the x86-64 one's instruction for instruction (laid out as arqGBA's). Register
// use in generated code:
//   x19  the PowerPC's state (struct PPC)        x21  the recompiler's (struct Jit)
//   w20  cycles counted from the run's end (jit->runEnd): negative while instructions may start
//   x22  the RAM                                  x23  the ROM, less its bus address
//   w24  an update form's address across its access
//   x0-x7, x16, x17  scratch; memory routines take the effective address in w1 and a store's value in
//   x2, and return a load's in x0
//   w8-w15, w25-w28  the guest registers, CR and XER that a block has read or written lately, as arqGBA's
//   (holdGpr); each write goes to the state too, so an exit has nothing to write back
//   d8-d23  the guest floating-point registers a block has read or written lately, the same way (holdFp);
//   d0-d7  scratch
// (Not yet as arqGBA's: tiny routines.)

#define OFF(field) ((uint32_t) offsetof(struct PPC, field))
#define JOFF(field) ((uint32_t) offsetof(struct Jit, field))
#define GPR(n) (OFF(gpr) + 4 * (uint32_t) (n))
#define FPR(n) (OFF(fpr) + 8 * (uint32_t) (n))

enum {
	R_CPU = 19,
	R_CYC = 20,
	R_JIT = 21,
	R_RAM = 22,
	R_ROM = 23,
	R_UPD = 24,
	LR = 30,
};

static void flushCode(void* start, void* end) {
	codeMemFlush((char*) start, (char*) end);
}

void backendPatchJump(uint8_t* site, const void* target) {
	codeMemWrite();
	patchBranch(site, target);
	codeMemRun();
	flushCode(site, site + 4);
}

enum { HELD = 12, HELD_FP = 16, FRAME = 160 };
static const uint8_t heldRegs[HELD] = {25, 26, 27, 28, 8, 9, 10, 11, 12, 13, 14, 15};

// The floating-point instructions only this backend has: each on the 64-bit registers.
enum {
	F_MOV = 0x1E604000, F_NEG = 0x1E614000, F_ABS = 0x1E60C000,
	F_LDR = 0xFD400000, F_STR = 0xFD000000, F_LDP = 0x6D400000, F_STP = 0x6D000000,
	F_MADD = 0x1F400000,   // d = n * m + a
	F_NMSUB = 0x1F608000,  // d = n * m - a
};

static void fp1(struct Emitter* e, uint32_t op, int rd, int rn) {
	emit32(e, op | (uint32_t) rn << 5 | (uint32_t) rd);
}

static void fpMadd(struct Emitter* e, uint32_t op, int rd, int rn, int rm, int ra) {
	emit32(e, op | (uint32_t) rm << 16 | (uint32_t) ra << 10 | (uint32_t) rn << 5 | (uint32_t) rd);
}

// One at offset, on 8 bytes, from a base; and a pair from the stack
static void fpAt(struct Emitter* e, uint32_t op, int rt, int base, uint32_t offset) {
	emit32(e, op | field(offset / 8, 12) << 10 | (uint32_t) base << 5 | (uint32_t) rt);
}

static void fpPair(struct Emitter* e, uint32_t op, int rt, unsigned offset) {
	emit32(e, op | field(offset / 8, 6) << 15 | (uint32_t) (rt + 1) << 10 | SP << 5 | (uint32_t) rt);
}

static void aUbfxX(struct Emitter* e, int rd, int rn, unsigned lsb, unsigned width) {
	emit32(e, 0xD3400000 | lsb << 16 | (lsb + width - 1) << 10 | (uint32_t) rn << 5 | (uint32_t) rd);
}

// The held registers a call may change, into a frame of FRAME bytes (its first 32 the caller's) and back
static void saveHeld(struct Emitter* e) {
	for (int k = 0; k < 4; ++k) {
		aStp(e, 8 + 2 * k, 9 + 2 * k, 32 + 16 * k);
		fpPair(e, F_STP, 16 + 2 * k, (unsigned) (96 + 16 * k));
	}
}

static void restoreHeld(struct Emitter* e) {
	for (int k = 0; k < 4; ++k) {
		aLdp(e, 8 + 2 * k, 9 + 2 * k, 32 + 16 * k);
		fpPair(e, F_LDP, 16 + 2 * k, (unsigned) (96 + 16 * k));
	}
}

static void callAbs(struct Emitter* e, const void* fn) {
	aMovImm64(e, 16, (uint64_t) (uintptr_t) fn);
	aBlr(e, 16);
}

// A field of a structure at base, whatever its offset; a far one goes through x17.
static void accessField(struct Emitter* e, bool load, int rt, int base, uint32_t offset, int size) {
	if (size == 4 && offset < 16384 && !(offset & 3)) {
		(load ? aLdr : aStr)(e, rt, base, offset);
		return;
	}
	if (size == 8 && offset < 32768 && !(offset & 7)) {
		(load ? aLdrX : aStrX)(e, rt, base, offset);
		return;
	}
	if (size == 2 && offset < 8192 && !(offset & 1)) {
		(load ? aLdrh : aStrh)(e, rt, base, offset);
		return;
	}
	if (size == 1 && offset < 4096) {
		(load ? aLdrb : aStrb)(e, rt, base, offset);
		return;
	}
	aMovImm(e, 17, offset);
	uint32_t const op = load ? (size == 8 ? L_LDRX : size == 4 ? L_LDR : size == 2 ? L_LDRH : L_LDRB)
	                         : (size == 8 ? L_STRX : size == 4 ? L_STR : size == 2 ? L_STRH : L_STRB);
	aLdst(e, op, rt, base, 17, L_UXTW);
}

static void ldCpu(struct Emitter* e, int rt, uint32_t offset, int size) {
	accessField(e, true, rt, R_CPU, offset, size);
}

static void stCpu(struct Emitter* e, int rt, uint32_t offset, int size) {
	accessField(e, false, rt, R_CPU, offset, size);
}

static void ldJit(struct Emitter* e, int rt, uint32_t offset, int size) {
	accessField(e, true, rt, R_JIT, offset, size);
}

static void stJit(struct Emitter* e, int rt, uint32_t offset, int size) {
	accessField(e, false, rt, R_JIT, offset, size);
}

// A constant into a field, through w16.
static void stCpuImm(struct Emitter* e, uint32_t offset, uint32_t value, int size) {
	if (!value) {
		stCpu(e, ZR, offset, size);
		return;
	}
	aMovImm(e, 16, value);
	stCpu(e, 16, offset, size);
}

static void stJitImm(struct Emitter* e, uint32_t offset, uint32_t value) {
	if (!value) {
		stJit(e, ZR, offset, 4);
		return;
	}
	aMovImm(e, 16, value);
	stJit(e, 16, offset, 4);
}

// Flags from rn & value, through tmp where the value has no logical immediate.
static void tstImm(struct Emitter* e, int rn, uint32_t value, int tmp) {
	if (!aLogicImm(e, A_ANDS_IMM, ZR, rn, value)) {
		aMovImm(e, tmp, value);
		aDp(e, A_ANDS, ZR, rn, tmp, S_LSL, 0);
	}
}

// rd = rn op value for AND, ORR and EOR, through tmp where needed.
static void logicImm(struct Emitter* e, uint32_t immOp, uint32_t regOp, int rd, int rn, uint32_t value, int tmp) {
	if (!aLogicImm(e, immOp, rd, rn, value)) {
		aMovImm(e, tmp, value);
		aDp(e, regOp, rd, rn, tmp, S_LSL, 0);
	}
}

static void andImm(struct Emitter* e, int rd, int rn, uint32_t value, int tmp) {
	if (value == ~0u) {
		if (rd != rn) {
			aMov(e, rd, rn);
		}
		return;
	}
	if (!value) {
		aMovImm(e, rd, 0);
		return;
	}
	logicImm(e, A_AND_IMM, A_AND, rd, rn, value, tmp);
}

// Flags from rn - value (a 32-bit compare), through tmp where needed.
static void cmpImm(struct Emitter* e, int rn, uint32_t value, int tmp) {
	if (value < 0x1000) {
		aDpImm(e, A_SUBS_IMM, ZR, rn, value);
	} else if (-value < 0x1000) {
		aDpImm(e, A_ADDS_IMM, ZR, rn, -value);
	} else {
		aMovImm(e, tmp, value);
		aDp(e, A_SUBS, ZR, rn, tmp, S_LSL, 0);
	}
}

// ---- Shared routines

static uint8_t* syncRoutine;
static uint8_t* reloadRoutine;
static uint8_t* crSignedRoutine;
static uint8_t* crUnsignedRoutine;
static uint8_t* fpRoutine;

// The cycle counter into the state's icount and cycles. Clobbers x16 and x17.
static void emitSync(struct Emitter* e) {
	ldJit(e, 16, JOFF(runEnd), 4);
	aDp(e, A_ADD, 16, R_CYC, 16, S_LSL, 0);
	ldJit(e, 17, JOFF(baseIcount), 4);
	aDp(e, A_SUB, 17, 17, 16, S_LSL, 0);
	stCpu(e, 17, OFF(icount), 4);
	aSxtw(e, 16, 16);
	ldJit(e, 17, JOFF(baseCycles), 8);
	aDp(e, A_ADD | W64, 17, 17, 16, S_LSL, 0);
	stCpu(e, 17, OFF(cycles), 8);
	aRet(e);
}

// The cycle counter from the state's icount, after the exact CPU ran. Clobbers x16 and x17.
static void emitReload(struct Emitter* e) {
	ldJit(e, 16, JOFF(baseIcount), 4);
	ldCpu(e, 17, OFF(icount), 4);
	aDp(e, A_SUB, 16, 16, 17, S_LSL, 0);
	ldJit(e, 17, JOFF(runEnd), 4);
	aDp(e, A_SUB, R_CYC, 16, 17, S_LSL, 0);
	aRet(e);
}

// A CR field in w0 from the host's flags after a comparison: LT, GT or EQ, and XER[SO] (ppc.inc's
// ppc_cr0). Clobbers x16 and x17.
static void emitCrField(struct Emitter* e, bool isSigned) {
	aMovImm(e, 16, 2);
	aMovImm(e, 17, 4);
	aCsel(e, 16, 17, 16, isSigned ? C_GT : C_HI);
	aMovImm(e, 17, 8);
	aCsel(e, 16, 17, 16, isSigned ? C_LT : C_LO);
	ldCpu(e, 17, OFF(xer), 4);
	aLsrImm(e, 17, 17, 31);
	aDp(e, A_ORR, 0, 16, 17, S_LSL, 0);
	aRet(e);
}

// The board's floating-point operation (its word in w0), the held registers kept.
static void emitFpCall(struct Jit* jit, struct Emitter* e) {
	aPush(e, LR, ZR, FRAME);
	saveHeld(e);
	aMov(e, 1, 0);
	aMovX(e, 0, R_JIT);
	callAbs(e, jitFpExecute);
	(void) jit;
	restoreHeld(e);
	aPop(e, LR, ZR, FRAME);
	aRet(e);
}

static void emitEnter(struct Jit* jit, struct Emitter* e) {
	aPush(e, 19, 20, 160);
	aStp(e, 21, 22, 16);
	aStp(e, 23, 24, 32);
	aStp(e, 25, 26, 48);
	aStp(e, 27, 28, 64);
	aStp(e, 29, LR, 80);
	for (int k = 0; k < 4; ++k) {
		fpPair(e, F_STP, 8 + 2 * k, (unsigned) (96 + 16 * k));
	}
	aMovX(e, R_CPU, 0);
	aMovImm64(e, R_JIT, (uint64_t) (uintptr_t) jit);
	aMovImm64(e, R_RAM, (uint64_t) (uintptr_t) jit->board.ram);
	aMovImm64(e, R_ROM, (uint64_t) (uintptr_t) jit->board.rom - jit->board.romBase);
	aMovX(e, 2, SP);
	stJit(e, 2, JOFF(hostStack), 8);
	ldJit(e, 16, JOFF(runEnd), 4);
	aDp(e, A_SUB, R_CYC, ZR, 16, S_LSL, 0);
	aBr(e, 1);
}

// The way back out: the cycle counter into the state (unless the exact CPU left it), the host's
// registers back, and the reason returned.
static void emitExit(struct Jit* jit, struct Emitter* e) {
	ldJit(e, 2, JOFF(hostStack), 8);
	aMovX(e, SP, 2);
	ldJit(e, 0, JOFF(exitReason), 4);
	cmpImm(e, 0, EXIT_EXACT, 16);
	uint8_t* exact = aBcond(e, C_EQ, NULL);
	aBl(e, syncRoutine);
	patchHere(e, exact);
	ldJit(e, 0, JOFF(exitReason), 4);
	aLdp(e, 21, 22, 16);
	aLdp(e, 23, 24, 32);
	aLdp(e, 25, 26, 48);
	aLdp(e, 27, 28, 64);
	aLdp(e, 29, LR, 80);
	for (int k = 0; k < 4; ++k) {
		fpPair(e, F_LDP, 8 + 2 * k, (unsigned) (96 + 16 * k));
	}
	aPop(e, 19, 20, 160);
	aRet(e);
	(void) jit;
}

static void emitExitExact(struct Jit* jit, struct Emitter* e) {
	stJitImm(e, JOFF(exitReason), EXIT_EXACT);
	aB(e, jit->exitRoutine);
}

// The shared tail of the exit stubs of unlinked branches; x0 holds the link.
static void emitExitLink(struct Jit* jit, struct Emitter* e) {
	aLdr(e, 1, 0, offsetof(struct Link, targetKey));
	stJit(e, 1, JOFF(exitPc), 4);
	stJit(e, 0, JOFF(exitLink), 8);
	stJitImm(e, JOFF(exitReason), EXIT_LINK);
	aB(e, jit->exitRoutine);
}

// Looks up the block for a key in w0 and jumps to it, or leaves for the run loop.
static void emitDispatchKey(struct Jit* jit, struct Emitter* e) {
	aLsrImm(e, 2, 0, 13);
	aDp(e, A_EOR, 2, 2, 0, S_LSL, 0);
	andImm(e, 2, 2, LOOKUP_SIZE - 1, 16);
	ldJit(e, 1, JOFF(lookup), 8);
	aDp(e, A_ADD | W64, 1, 1, 2, S_LSL, 4);
	aLdr(e, 3, 1, 0);
	aDp(e, A_SUBS, ZR, 3, 0, S_LSL, 0);
	uint8_t* miss = aBcond(e, C_NE, NULL);
	aLdrX(e, 3, 1, 8);
	aBr(e, 3);
	patchHere(e, miss);
	jit->lookupMiss = e->p;
	andImm(e, 0, 0, ~3u, 16);
	stJit(e, 0, JOFF(exitPc), 4);
	stJitImm(e, JOFF(exitReason), EXIT_LOOKUP);
	aB(e, jit->exitRoutine);
}

// A load or store of a byte, halfword, word or doubleword at the effective address in w1 (ppc.inc's
// ppc_read32 and the rest; a store's value in x2, a load's returned in x0), as the x86-64 backend's.
//
// The state isn't up to date where it is called: the counts since the block last brought them up, and the
// instruction's address and word, are in the access's record (struct AccessRecord), which only the slow
// paths look for. After every call is a CBNZ of wzr, never taken, whose target is the record.
struct AccessRecord {
	uint32_t pc, op;
	uint32_t cost, insn;  // not yet in the state, before the instruction
	int32_t crBack;       // instructions back from it to the last CR write not yet in the state, or -1
	int32_t leave;        // from the record to the exit for a run that ended in the access; 0: none (lmw, stmw)
};

// The record's part of the state, with its address kept in x3's slot of the slow path's frame. Clobbers
// x3 to x7, x16 and x17.
static void emitRecordIn(struct Emitter* e) {
	aLdr(e, 3, LR, 0);                  // the CBNZ: its imm19, in words, at bits 5 to 23
	emit32(e, 0x93400000 | 5 << 16 | 23 << 10 | 3 << 5 | 3);  // SBFX x3, x3, #5, #19
	aDp(e, A_ADD | W64, 3, LR, 3, S_LSL, 2);
	aStrX(e, 3, SP, 24);
	aLdr(e, 4, 3, offsetof(struct AccessRecord, pc));
	aLdr(e, 5, 3, offsetof(struct AccessRecord, op));
	stCpu(e, 4, OFF(pc), 4);
	stCpu(e, 5, OFF(op), 4);
	aLdr(e, 4, 3, offsetof(struct AccessRecord, cost));
	aDp(e, A_ADD, R_CYC, R_CYC, 4, S_LSL, 0);
	aLdr(e, 4, 3, offsetof(struct AccessRecord, insn));
	ldCpu(e, 5, OFF(insn), 4);
	aDp(e, A_ADD, 5, 5, 4, S_LSL, 0);
	stCpu(e, 5, OFF(insn), 4);
	aLdr(e, 4, 3, offsetof(struct AccessRecord, crBack));
	uint8_t* none = aTbnz(e, 4, 31, NULL);
	aDp(e, A_SUB, 5, 5, 4, S_LSL, 0);
	stCpu(e, 5, OFF(crInsn), 4);
	patchHere(e, none);
}

// ...and out again once the access is made (the block will add it with the rest), but where the run ended
// in the access, for which it leaves. Pops the frame and returns to the block, x0 kept.
static void emitRecordOut(struct Emitter* e) {
	aLdrX(e, 3, SP, 24);
	aLdr(e, 4, 3, offsetof(struct AccessRecord, leave));
	uint8_t* stays = aTbnz(e, R_CYC, 31, NULL);
	uint8_t* multiple = aCbz(e, 4, NULL);
	aAddImmX(e, SP, SP, FRAME);
	aDp(e, A_ADD | W64, 3, 3, 4, S_LSL, 0);
	aBr(e, 3);
	patchHere(e, stays);
	patchHere(e, multiple);
	aLdr(e, 4, 3, offsetof(struct AccessRecord, cost));
	aDp(e, A_SUB, R_CYC, R_CYC, 4, S_LSL, 0);
	aLdr(e, 4, 3, offsetof(struct AccessRecord, insn));
	ldCpu(e, 5, OFF(insn), 4);
	aDp(e, A_SUB, 5, 5, 4, S_LSL, 0);
	stCpu(e, 5, OFF(insn), 4);
	restoreHeld(e);
	aLdrX(e, 1, SP, 8);
	aLdrX(e, 2, SP, 16);
	aLdrX(e, LR, SP, 0);
	aAddImmX(e, SP, SP, FRAME);
	aRet(e);
}

static uint8_t* emitMemRoutine(struct Jit* jit, struct Emitter* e, int kind) {
	uint8_t* start = e->p;
	bool const store = kind >= MEM_STORE32;
	int const size = accessSize(kind);
	ldCpu(e, 0, OFF(msr), 4);
	tstImm(e, 0, PPC_MSR_DR | PPC_MSR_LE, 16);
	uint8_t* xlate = aBcond(e, C_NE, NULL);
	aMov(e, 0, 1);
	uint8_t* havePa = e->p;
	uint8_t* misaligned = NULL;
	if (size > 1) {
		tstImm(e, 1, (uint32_t) size - 1, 16);
		misaligned = aBcond(e, C_NE, NULL);
	}
	cmpImm(e, 0, jit->board.ramSize, 16);
	uint8_t* notRam = aBcond(e, C_HS, NULL);
	uint8_t* codeHere = NULL;
	if (store) {
		// a word compiled code was made from (its code map's; a doubleword's two)
		ldJit(e, 4, JOFF(codeMap), 8);
		aLsrImm(e, 3, 0, 2);
		aLdst(e, kind == MEM_STORE64 ? L_LDRH : L_LDRB, 3, 4, 3, L_UXTW);
		codeHere = aCbnz(e, 3, NULL);
	}
	switch (kind) {
	case MEM_LOAD32: aLdst(e, L_LDR, 0, R_RAM, 0, L_UXTW); aRev(e, 0, 0); break;
	case MEM_LOAD16: aLdst(e, L_LDRH, 0, R_RAM, 0, L_UXTW); aRev16(e, 0, 0); break;
	case MEM_LOADS16: aLdst(e, L_LDRH, 0, R_RAM, 0, L_UXTW); aRev16(e, 0, 0); aSxth(e, 0, 0); break;
	case MEM_LOAD8: aLdst(e, L_LDRB, 0, R_RAM, 0, L_UXTW); break;
	case MEM_LOAD64: aLdst(e, L_LDRX, 0, R_RAM, 0, L_UXTW); aRevX(e, 0, 0); break;
	case MEM_STORE32: aRev(e, 3, 2); aLdst(e, L_STR, 3, R_RAM, 0, L_UXTW); break;
	case MEM_STORE16: aRev16(e, 3, 2); aLdst(e, L_STRH, 3, R_RAM, 0, L_UXTW); break;
	case MEM_STORE64: aRevX(e, 3, 2); aLdst(e, L_STRX, 3, R_RAM, 0, L_UXTW); break;
	default: aLdst(e, L_STRB, 2, R_RAM, 0, L_UXTW); break;
	}
	aRet(e);
	uint8_t* notRom = NULL;
	if (!store) {
		patchHere(e, notRam);
		cmpImm(e, 0, jit->board.romBase, 16);
		notRom = aBcond(e, C_LO, NULL);
		switch (kind) {
		case MEM_LOAD32: aLdst(e, L_LDR, 0, R_ROM, 0, L_UXTW); aRev(e, 0, 0); break;
		case MEM_LOAD16: aLdst(e, L_LDRH, 0, R_ROM, 0, L_UXTW); aRev16(e, 0, 0); break;
		case MEM_LOADS16: aLdst(e, L_LDRH, 0, R_ROM, 0, L_UXTW); aRev16(e, 0, 0); aSxth(e, 0, 0); break;
		case MEM_LOAD64: aLdst(e, L_LDRX, 0, R_ROM, 0, L_UXTW); aRevX(e, 0, 0); break;
		default: aLdst(e, L_LDRB, 0, R_ROM, 0, L_UXTW); break;
		}
		aRet(e);
	}
	// Translated: little-endian mode goes to the exact CPU; otherwise the kept translation of the
	// address's 128 KB, tagged with MSR[PR].
	patchHere(e, xlate);
	uint8_t* le = aTbnz(e, 0, 0, NULL);
	aLsrImm(e, 3, 0, 13);
	andImm(e, 3, 3, 2, 16);
	logicImm(e, A_ORR_IMM, A_ORR, 3, 3, 1, 16);
	andImm(e, 4, 1, 0xfffe0000, 16);
	aDp(e, A_ORR, 4, 4, 3, S_LSL, 0);
	aUbfx(e, 5, 1, 17, 6);
	uint32_t const table = store ? JOFF(storeXlate) : JOFF(loadXlate);
	aDp(e, A_ADD | W64, 6, R_JIT, 5, S_LSL, 3);
	accessField(e, true, 7, 6, table, 4);
	aDp(e, A_SUBS, ZR, 7, 4, S_LSL, 0);
	uint8_t* noBat = aBcond(e, C_NE, NULL);
	accessField(e, true, 7, 6, table + 4, 4);
	aDp(e, A_ADD, 0, 1, 7, S_LSL, 0);
	aB(e, havePa);
	// Or the kept TLB translation of its 4 KB page, the TLB's order of use set as a hit sets it.
	patchHere(e, noBat);
	uint32_t const tlbTable = store ? JOFF(storeTlb) : JOFF(loadTlb);
	andImm(e, 4, 1, 0xfffff000, 16);
	aDp(e, A_ORR, 4, 4, 3, S_LSL, 0);
	aUbfx(e, 5, 1, 12, 6);
	aDp(e, A_ADD | W64, 6, R_JIT, 5, S_LSL, 4);
	accessField(e, true, 7, 6, tlbTable, 4);
	aDp(e, A_SUBS, ZR, 7, 4, S_LSL, 0);
	uint8_t* noXlate = aBcond(e, C_NE, NULL);
	accessField(e, true, 4, 6, tlbTable + 8, 4);
	accessField(e, true, 5, 6, tlbTable + 12, 4);
	aLdst(e, L_STRB, 5, R_CPU, 4, L_UXTW);
	accessField(e, true, 7, 6, tlbTable + 4, 4);
	aDp(e, A_ADD, 0, 1, 7, S_LSL, 0);
	aB(e, havePa);
	// A device (the physical address in w0, neither RAM nor, for a load, ROM): the counts into the
	// state, and the board's bus (jitDeviceAccess), the translation already made.
	patchHere(e, notRom ? notRom : notRam);
	aPush(e, LR, 1, FRAME);
	aStp(e, 2, ZR, 16);
	saveHeld(e);
	emitRecordIn(e);
	aBl(e, syncRoutine);
	aMovX(e, 3, 2);
	aMovX(e, 2, 0);
	aMovImm(e, 1, (uint32_t) kind);
	aMovX(e, 0, R_JIT);
	callAbs(e, jitDeviceAccess);
	aBl(e, reloadRoutine);
	emitRecordOut(e);
	// The slow path: the counts into the state, and the exact CPU's access.
	patchHere(e, le);
	patchHere(e, noXlate);
	if (misaligned) {
		patchHere(e, misaligned);
	}
	if (codeHere) {
		patchHere(e, codeHere);
	}
	aPush(e, LR, 1, FRAME);
	aStp(e, 2, ZR, 16);
	saveHeld(e);
	emitRecordIn(e);
	aBl(e, syncRoutine);
	aLdrX(e, 3, SP, 16);
	aLdrX(e, 2, SP, 8);
	aMovImm(e, 1, (uint32_t) kind);
	aMovX(e, 0, R_JIT);
	callAbs(e, jitSlowAccess);
	ldJit(e, 3, JOFF(accessFault), 1);
	uint8_t* ok = aCbz(e, 3, NULL);
	aB(e, jit->exitExactRoutine);
	patchHere(e, ok);
	aBl(e, reloadRoutine);
	emitRecordOut(e);
	return start;
}

bool backendInit(struct Jit* jit) {
	struct Emitter em = { jit->code, jit->code, jit->codeEnd };
	struct Emitter* e = &em;
	// Each routine named in a perf map (ARQMDL_PPC_JIT_PERFMAP) as it is made.
	uint8_t* named = e->p;
	codeMemWrite();
#define NAMED(name) (jitNameCode(named, e->p, name), named = e->p)
	syncRoutine = e->p;
	emitSync(e);
	NAMED("ppc_jit_sync");
	reloadRoutine = e->p;
	emitReload(e);
	NAMED("ppc_jit_reload");
	crSignedRoutine = e->p;
	emitCrField(e, true);
	crUnsignedRoutine = e->p;
	emitCrField(e, false);
	NAMED("ppc_jit_cr");
	fpRoutine = e->p;
	emitFpCall(jit, e);
	NAMED("ppc_jit_fp");
	jit->enter = (int (*)(struct PPC*, void*)) (void*) e->p;
	emitEnter(jit, e);
	NAMED("ppc_jit_enter");
	jit->exitRoutine = e->p;
	emitExit(jit, e);
	NAMED("ppc_jit_exit");
	jit->exitExactRoutine = e->p;
	emitExitExact(jit, e);
	NAMED("ppc_jit_exit_exact");
	jit->exitLinkRoutine = e->p;
	emitExitLink(jit, e);
	NAMED("ppc_jit_exit_link");
	jit->dispatchKey = e->p;
	emitDispatchKey(jit, e);
	NAMED("ppc_jit_dispatch");
	static const char* const memNames[MEM_KINDS] = {  // (enum MemKind's order)
		"ppc_jit_load32", "ppc_jit_load16", "ppc_jit_load8", "ppc_jit_loads16", "ppc_jit_load64",
		"ppc_jit_store32", "ppc_jit_store16", "ppc_jit_store8", "ppc_jit_store64",
	};
	for (int kind = 0; kind < MEM_KINDS; ++kind) {
		jit->memRoutines[kind] = emitMemRoutine(jit, e, kind);
		NAMED(memNames[kind]);
	}
#undef NAMED
	codeMemRun();
	if (e->p > e->end) {
		return false;
	}
	flushCode(jit->code, e->p);
	jit->codeNext = e->p;
	return true;
}

void backendReset(struct Jit* jit) {
	(void) jit;
}

// ---- Blocks

enum { MAX_STUBS = 5 * MAX_BLOCK_INSTS + 4 };

// An exit taken from inside the block's code, emitted after it: its state at that point.
struct Stub {
	uint8_t* site;
	uint32_t pc;
	uint32_t opcode;
	int cost;
	int insn;
	int crBack;  // instructions back from insn to the last CR write not yet in the state, or -1
	bool after;  // after the instruction (op set): an exit after an access; else a check before pc
	bool step;   // (before pc) the exact CPU runs the instruction alone, then compiled code goes on
	bool idle;   // (at the block's start) an idle loop's head, for the run loop to look at
	bool access; // an access's (after): its record goes before it, and only the slow path comes here
	struct AccessRecord record;
};

// What a floating-point instruction leaves for after the block: a result out of its usual range (a zero is
// as good, the rest the exact CPU's), an instruction for the exact CPU, or an lfs's NaN or infinity.
struct Cold {
	uint8_t* range;  // the branch where the value in x(zero) is no normal number (NULL: none)
	uint8_t* good;   // where it goes on if that is a zero
	uint8_t* slow;   // the branch to the exact CPU's (NULL: none)
	uint8_t* back;   // where it goes on after that
	uint32_t opcode;
	int zero;
	int reg;         // the host register for the result
	uint32_t from;   // where in the state it is
	bool load;       // an lfs's instead: slow, back and reg
};

struct Ctx {
	struct Jit* jit;
	struct Emitter e;
	struct Block* block;
	const struct Inst* insts;
	int count;
	int pendCost;
	int pendInsn;
	int idx;
	int crIdx;
	bool crDirty;
	struct Stub stubs[MAX_STUBS];
	int stubCount;
	// The calls of lmw and stmw after their first, whose record is the first's stub's
	struct { uint8_t* site; int stub; } also[31 * MAX_BLOCK_INSTS];
	int alsoCount;
	struct Cold cold[MAX_BLOCK_INSTS];
	int coldCount;
	// The guest register each of heldRegs holds (-1: none), and when it was last wanted
	int8_t held[HELD];
	uint32_t wanted[HELD];
	uint32_t wants;
	// The same for the floating-point ones
	int8_t heldFp[HELD_FP];
	uint32_t wantedFp[HELD_FP];
	// What the block has made sure of so far: MSR[FP] set; FE0 and FE1 clear with it; and no bit of
	// the FPSCR's that keeps the fast arithmetic, or frsp, from being used
	bool fpOn, fpQuiet, fastArith, fastFrsp;
	bool fpSlow;  // one of those bits was set as the block was compiled: each operation is the exact CPU's
	bool fetchMoved;  // something in the block may have changed the page the exact CPU's fetch keeps
};

static void emitCrInsn(struct Emitter* e, int back) {
	ldCpu(e, 0, OFF(insn), 4);
	if (back) {
		aDpImm(e, A_SUB_IMM, 0, 0, (unsigned) back);
	}
	stCpu(e, 0, OFF(crInsn), 4);
}

// w16 = the state's insn + n, stored back.
static void addInsn(struct Emitter* e, int n) {
	ldCpu(e, 16, OFF(insn), 4);
	aDpImm(e, A_ADD_IMM, 16, 16, (unsigned) n);
	stCpu(e, 16, OFF(insn), 4);
}

static void addCycles(struct Emitter* e, int n) {
	aDpImm(e, A_ADD_IMM, R_CYC, R_CYC, (unsigned) n);
}

// Brings the state's counts up to date to the instruction about to start.
static void syncState(struct Ctx* c) {
	struct Emitter* e = &c->e;
	if (c->pendCost) {
		addCycles(e, c->pendCost);
	}
	if (c->pendInsn) {
		addInsn(e, c->pendInsn);
	}
	if (c->crDirty) {
		emitCrInsn(e, c->idx - c->crIdx);
		c->crDirty = false;
	}
	c->pendCost = 0;
	c->pendInsn = 0;
}

static void addStub(struct Ctx* c, uint8_t* site, uint32_t pc, bool after, uint32_t opcode) {
	struct Stub* s = &c->stubs[c->stubCount++];
	s->site = site;
	s->pc = pc;
	s->after = after;
	s->opcode = opcode;
	s->cost = c->pendCost;
	s->insn = c->pendInsn;
	s->crBack = c->crDirty ? c->idx - c->crIdx : -1;
	s->step = false;
	s->idle = false;
	s->access = false;
}

// A call of a memory routine, for the instruction about to start, without the state brought up to date.
// Its stub is where a run that ends in the access leaves, the instruction's own cost done.
static void callMem(struct Ctx* c, const struct Inst* in, int kind, int cost) {
	struct Emitter* e = &c->e;
	aBl(e, c->jit->memRoutines[kind]);
	struct AccessRecord const record = {in->address, in->opcode, (uint32_t) c->pendCost, (uint32_t) c->pendInsn,
		c->crDirty ? c->idx - c->crIdx : -1, cost >= 0};
	addStub(c, aCbnz(e, ZR, NULL), in->address + 4, true, in->opcode);
	struct Stub* const s = &c->stubs[c->stubCount - 1];
	s->access = true;
	s->record = record;
	s->cost = cost > 0 ? cost : 0;
	s->insn = 1;
	s->crBack = -1;
}

// An exit before the instruction when the condition holds, after which the exact CPU runs it and
// compiled code goes on.
static void stepIf(struct Ctx* c, int cond, const struct Inst* in) {
	addStub(c, aBcond(&c->e, cond, NULL), in->address, false, 0);
	c->stubs[c->stubCount - 1].step = true;
}

static int costTo(const struct Ctx* c, int s, int t) {
	int sum = 0;
	for (int i = s; i < t; ++i) {
		const struct Inst* in = &c->insts[i];
		sum += in->fold ? 1 : in->cost;
	}
	return sum;
}

// The check at the start of the block and after an instruction the exact CPU ran: every instruction
// up to the next the exact CPU runs (or the block's last) must start before the run's end.
static void emitCheck(struct Ctx* c, int from) {
	struct Emitter* e = &c->e;
	int to = from;
	while (to < c->count - 1 && c->insts[to].kind != I_EXECUTE) {
		++to;
	}
	int const s = costTo(c, from, to);
	int reg = R_CYC;
	if (s) {
		aDpImm(e, A_ADD_IMM, 0, R_CYC, (unsigned) s);
		reg = 0;
	}
	uint8_t* site = aTbz(e, reg, 31, NULL);
	addStub(c, site, c->insts[from].address, false, 0);
}

static int foldCost(struct Ctx* c, int i) {
	const struct Inst* in = &c->insts[i];
	if (in->kind == I_BC && in->selfTarget) {
		return 1;
	}
	if (i > 0 && c->insts[i - 1].kind != I_EXECUTE) {
		return c->insts[i - 1].crWrite ? 1 : 0;
	}
	struct Emitter* e = &c->e;
	ldCpu(e, 0, OFF(insn), 4);
	aDpImm(e, A_SUB_IMM, 0, 0, 1);
	ldCpu(e, 1, OFF(crInsn), 4);
	aDp(e, A_SUBS, ZR, 0, 1, S_LSL, 0);
	aCset(e, 1, C_EQ);
	aDp(e, A_ADD, R_CYC, R_CYC, 1, S_LSL, 0);
	return -1;
}

static void done(struct Ctx* c, int i, int cost) {
	if (cost > 0) {
		c->pendCost += cost;
	}
	++c->pendInsn;
	if (c->insts[i].crWrite) {
		c->crDirty = true;
		c->crIdx = c->idx;
	}
	++c->idx;
}

// CR and XER are held the same way, as if registers 32 and 33.
enum { HELD_CR = 32, HELD_XER = 33 };

static void dropOne(struct Ctx* c, int n) {
	for (int k = 0; k < HELD; ++k) {
		if (c->held[k] == n) {
			c->held[k] = -1;
		}
	}
}

static void dropHeld(struct Ctx* c) {
	memset(c->held, -1, sizeof(c->held));
	memset(c->heldFp, -1, sizeof(c->heldFp));
	c->fpOn = c->fpQuiet = c->fastArith = c->fastFrsp = false;
}

// holdGpr, gpr and dropOne for the floating-point registers.
static int heldFpAt(const struct Ctx* c, int n) {
	for (int k = 0; k < HELD_FP; ++k) {
		if (c->heldFp[k] == n) {
			return k;
		}
	}
	return -1;
}

static int holdFp(struct Ctx* c, int n) {
	int k = heldFpAt(c, n);
	if (k < 0) {
		k = 0;
		for (int i = 0; i < HELD_FP; ++i) {
			if (c->heldFp[i] < 0) {
				k = i;
				break;
			}
			if (c->wantedFp[i] < c->wantedFp[k]) {
				k = i;
			}
		}
		c->heldFp[k] = (int8_t) n;
	}
	c->wantedFp[k] = ++c->wants;
	return 8 + k;
}

static int fpr(struct Ctx* c, int n) {
	bool const there = heldFpAt(c, n) >= 0;
	int const reg = holdFp(c, n);
	if (!there) {
		fpAt(&c->e, F_LDR, reg, R_CPU, FPR(n));
	}
	return reg;
}

static void toFpr(struct Ctx* c, int n, int reg) {
	fpAt(&c->e, F_STR, reg, R_CPU, FPR(n));
}

static void dropFp(struct Ctx* c, int n) {
	int const k = heldFpAt(c, n);
	if (k >= 0) {
		c->heldFp[k] = -1;
	}
}

static int heldAt(const struct Ctx* c, int n) {
	for (int k = 0; k < HELD; ++k) {
		if (c->held[k] == n) {
			return k;
		}
	}
	return -1;
}

// The host register for guest register n, for the block to write (toGpr after it): n's own, or the one
// longest unwanted. The last ones asked for are never taken, so an instruction's are all its own.
static int holdGpr(struct Ctx* c, int n) {
	int k = heldAt(c, n);
	if (k < 0) {
		k = 0;
		for (int i = 0; i < HELD; ++i) {
			if (c->held[i] < 0) {
				k = i;
				break;
			}
			if (c->wanted[i] < c->wanted[k]) {
				k = i;
			}
		}
		c->held[k] = (int8_t) n;
	}
	c->wanted[k] = ++c->wants;
	return heldRegs[k];
}

// The host register that holds guest register n's value.
static int gpr(struct Ctx* c, int n) {
	bool const there = heldAt(c, n) >= 0;
	int const reg = holdGpr(c, n);
	if (!there) {
		if (n < 32) {
			aLdr(&c->e, reg, R_CPU, GPR(n));
		} else {
			ldCpu(&c->e, reg, n == HELD_CR ? OFF(cr) : OFF(xer), 4);
		}
	}
	return reg;
}

// What the block computed in guest register n's host register, into the state.
static void toGpr(struct Ctx* c, int n, int reg) {
	aStr(&c->e, reg, R_CPU, GPR(n));
}

static void toCr(struct Ctx* c, int reg) {
	stCpu(&c->e, reg, OFF(cr), 4);
}

static void toXer(struct Ctx* c, int reg) {
	stCpu(&c->e, reg, OFF(xer), 4);
}

static void loadGpr(struct Ctx* c, int reg, int n) {
	aMov(&c->e, reg, gpr(c, n));
}

static void storeGpr(struct Ctx* c, int n, int reg) {
	aStr(&c->e, reg, R_CPU, GPR(n));
	aMov(&c->e, holdGpr(c, n), reg);
}

// XER[CA] from the host's carry flag (C set: carry), or its complement.
static void setCa(struct Ctx* c, int cond) {
	struct Emitter* e = &c->e;
	aCset(e, 1, cond);
	int const xer = gpr(c, HELD_XER);
	aBfi(e, xer, 1, 29, 1);
	toXer(c, xer);
}

// The host's carry flag from XER[CA].
static void caToCarry(struct Ctx* c) {
	struct Emitter* e = &c->e;
	aUbfx(e, 1, gpr(c, HELD_XER), 29, 1);
	aDpImm(e, A_SUBS_IMM, ZR, 1, 1);   // C = (CA >= 1)
}

// A field of CR from the host's flags, after a comparison
static void setCrField(struct Ctx* c, int field, bool isSigned) {
	struct Emitter* e = &c->e;
	aBl(e, isSigned ? crSignedRoutine : crUnsignedRoutine);
	int const cr = gpr(c, HELD_CR);
	aBfi(e, cr, 0, (unsigned) (28 - 4 * field), 4);
	toCr(c, cr);
}

static void emitAlu(struct Ctx* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	int dst = in->rd;
	int out = 0;  // the register with the result: w0, or already the destination's own
	switch (in->op) {
	case ALU_ADDI:
	case ALU_ADDIS:
		if (in->ra) {
			int const a = gpr(c, in->ra);
			out = holdGpr(c, dst);
			aAddImm(e, out, a, (int32_t) in->imm, 16);
		} else {
			out = holdGpr(c, dst);
			aMovImm(e, out, in->imm);
		}
		break;
	case ALU_ORI: case ALU_ORIS:
		dst = in->ra;
		{
			int const a = gpr(c, in->rd);
			out = holdGpr(c, dst);
			if (in->imm) {
				logicImm(e, A_ORR_IMM, A_ORR, out, a, in->imm, 16);
			} else {
				aMov(e, out, a);
			}
		}
		break;
	case ALU_XORI: case ALU_XORIS:
		dst = in->ra;
		{
			int const a = gpr(c, in->rd);
			out = holdGpr(c, dst);
			if (in->imm) {
				logicImm(e, A_EOR_IMM, A_EOR, out, a, in->imm, 16);
			} else {
				aMov(e, out, a);
			}
		}
		break;
	case ALU_ANDI: case ALU_ANDIS:
		dst = in->ra;
		{
			int const a = gpr(c, in->rd);
			out = holdGpr(c, dst);
			andImm(e, out, a, in->imm, 16);
		}
		break;
	case ALU_MULLI:
		loadGpr(c, 0, in->ra);
		aMovImm(e, 1, in->imm);
		aMadd(e, 0, 0, 1, ZR);
		break;
	case ALU_SUBFIC:
		aMovImm(e, 0, in->imm);
		loadGpr(c, 1, in->ra);
		aDp(e, A_SUBS, 0, 0, 1, S_LSL, 0);
		setCa(c, C_HS);
		break;
	case ALU_ADDIC:
		loadGpr(c, 0, in->ra);
		aMovImm(e, 1, in->imm);
		aDp(e, A_ADDS, 0, 0, 1, S_LSL, 0);
		setCa(c, C_HS);
		break;
	case ALU_ADD:
		{
			int const a = gpr(c, in->ra), b = gpr(c, in->rb);
			out = holdGpr(c, dst);
			aDp(e, A_ADD, out, a, b, S_LSL, 0);
		}
		break;
	case ALU_SUBF:
		{
			int const a = gpr(c, in->rb), b = gpr(c, in->ra);
			out = holdGpr(c, dst);
			aDp(e, A_SUB, out, a, b, S_LSL, 0);
		}
		break;
	case ALU_NEG:
		loadGpr(c, 0, in->ra);
		aDp(e, A_SUB, 0, ZR, 0, S_LSL, 0);
		break;
	case ALU_ADDC:
		loadGpr(c, 0, in->ra);
		loadGpr(c, 1, in->rb);
		aDp(e, A_ADDS, 0, 0, 1, S_LSL, 0);
		setCa(c, C_HS);
		break;
	case ALU_SUBFC:
		loadGpr(c, 0, in->rb);
		loadGpr(c, 1, in->ra);
		aDp(e, A_SUBS, 0, 0, 1, S_LSL, 0);
		setCa(c, C_HS);
		break;
	case ALU_ADDE:
	case ALU_ADDZE:
	case ALU_ADDME:
	case ALU_SUBFE:
	case ALU_SUBFZE:
	case ALU_SUBFME: {
		bool const sub = in->op == ALU_SUBFE || in->op == ALU_SUBFZE || in->op == ALU_SUBFME;
		caToCarry(c);
		loadGpr(c, 0, in->ra);
		if (sub) {
			aMvn(e, 0, 0);
		}
		if (in->op == ALU_ADDE || in->op == ALU_SUBFE) {
			loadGpr(c, 1, in->rb);
		} else {
			aMovImm(e, 1, in->op == ALU_ADDME || in->op == ALU_SUBFME ? 0xffffffffu : 0);
		}
		aDp(e, A_ADCS, 0, 0, 1, S_LSL, 0);
		setCa(c, C_HS);
		break;
	}
	case ALU_MULLW:
		{
			int const a = gpr(c, in->ra), b = gpr(c, in->rb);
			out = holdGpr(c, dst);
			aMadd(e, out, a, b, ZR);
		}
		break;
	case ALU_MULHW:
	case ALU_MULHWU:
		loadGpr(c, 0, in->ra);
		loadGpr(c, 1, in->rb);
		if (in->op == ALU_MULHW) {
			aSmull(e, 0, 0, 1);
		} else {
			aUmull(e, 0, 0, 1);
		}
		aLsrImmX(e, 0, 0, 32);
		break;
	case ALU_AND: case ALU_ANDC: case ALU_OR: case ALU_ORC: case ALU_XOR: case ALU_NOR: case ALU_NAND: case ALU_EQV: {
		dst = in->ra;
		int const a = gpr(c, in->rd), b = gpr(c, in->rb);
		out = holdGpr(c, dst);
		if (in->op == ALU_OR && a == b) {
			aMov(e, out, a);  // mr
			break;
		}
		uint32_t op;
		switch (in->op) {
		case ALU_AND: case ALU_NAND: op = A_AND; break;
		case ALU_ANDC: op = A_BIC; break;
		case ALU_ORC: op = A_ORN; break;
		case ALU_XOR: op = A_EOR; break;
		case ALU_EQV: op = A_EOR; break;
		default: op = A_ORR; break;
		}
		aDp(e, op, out, a, b, S_LSL, 0);
		if (in->op == ALU_NOR || in->op == ALU_NAND || in->op == ALU_EQV) {
			aMvn(e, out, out);
		}
		break;
	}
	case ALU_SLW:
	case ALU_SRW:
		loadGpr(c, 0, in->rd);
		loadGpr(c, 1, in->rb);
		aDp(e, in->op == ALU_SLW ? A_LSLV : A_LSRV, 2, 0, 1, S_LSL, 0);
		// (the host takes the amount's low 5 bits; 32 to 63 give 0)
		tstImm(e, 1, 0x20, 16);
		aCsel(e, 0, ZR, 2, C_NE);
		dst = in->ra;
		break;
	case ALU_SRAWI: {
		unsigned const n = in->rb;
		loadGpr(c, 1, in->rd);
		if (n) {
			aAsrImm(e, 0, 1, n);
			// CA: negative, and a 1 shifted out
			tstImm(e, 1, (1u << n) - 1, 16);
			aLsrImm(e, 2, 1, 31);
			aCsel(e, 2, 2, ZR, C_NE);
		} else {
			aMov(e, 0, 1);
			aMovImm(e, 2, 0);
		}
		int const xer = gpr(c, HELD_XER);
		aBfi(e, xer, 2, 29, 1);
		toXer(c, xer);
		dst = in->ra;
		break;
	}
	case ALU_CNTLZW:
		dst = in->ra;
		{
			int const a = gpr(c, in->rd);
			out = holdGpr(c, dst);
			aClz(e, out, a);
		}
		break;
	case ALU_EXTSB:
		dst = in->ra;
		{
			int const a = gpr(c, in->rd);
			out = holdGpr(c, dst);
			aSxtb(e, out, a);
		}
		break;
	case ALU_EXTSH:
		dst = in->ra;
		{
			int const a = gpr(c, in->rd);
			out = holdGpr(c, dst);
			aSxth(e, out, a);
		}
		break;
	case ALU_RLWINM: {
		dst = in->ra;
		int const a = gpr(c, in->rd);
		out = holdGpr(c, dst);
		unsigned const n = in->rb;
		if (!n) {
			andImm(e, out, a, in->mask, 16);
		} else if (in->mask == 0xffffffffu << n) {
			aLslImm(e, out, a, n);
		} else if (in->mask == 0xffffffffu >> (32 - n)) {
			aLsrImm(e, out, a, 32 - n);
		} else if (!(in->mask & (in->mask + 1)) && in->mask <= 0xffffffffu >> (32 - n)) {
			// a field taken down to bit 0
			aUbfx(e, out, a, 32 - n, (unsigned) __builtin_popcount(in->mask));
		} else {
			aRorImm(e, out, a, 32 - n);
			andImm(e, out, out, in->mask, 16);
		}
		break;
	}
	case ALU_RLWNM:
	case ALU_RLWIMI:
		loadGpr(c, 0, in->rd);
		if (in->op == ALU_RLWNM) {
			// rotate left by n = rotate right by (32 - n) & 31
			loadGpr(c, 1, in->rb);
			aDp(e, A_SUB, 1, ZR, 1, S_LSL, 0);
			aDp(e, A_RORV, 0, 0, 1, S_LSL, 0);
		} else if (in->rb) {
			aRorImm(e, 0, 0, 32 - in->rb);
		}
		andImm(e, 0, 0, in->mask, 16);
		if (in->op == ALU_RLWIMI) {
			loadGpr(c, 2, in->ra);
			andImm(e, 2, 2, ~in->mask, 16);
			aDp(e, A_ORR, 0, 0, 2, S_LSL, 0);
		}
		dst = in->ra;
		break;
	}
	if (out) {
		toGpr(c, dst, out);
	} else {
		storeGpr(c, dst, 0);
	}
	if (in->rc) {
		aDpImm(e, A_SUBS_IMM, ZR, out, 0);
		setCrField(c, 0, true);
	}
}

static void emitCmp(struct Ctx* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	int const a = gpr(c, in->ra);
	if (in->immCmp) {
		cmpImm(e, a, in->imm, 16);
	} else {
		aDp(e, A_SUBS, ZR, a, gpr(c, in->rb), S_LSL, 0);
	}
	setCrField(c, in->crf, in->signedCmp);
}

static void emitCr(struct Ctx* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	if (!in->op) {
		// mcrf
		int const from = 28 - 4 * (in->ra >> 2), to = 28 - 4 * (in->rd >> 2);
		int const cr = gpr(c, HELD_CR);
		aUbfx(e, 1, cr, (unsigned) from, 4);
		aBfi(e, cr, 1, (unsigned) to, 4);
		toCr(c, cr);
		return;
	}
	int const cr = gpr(c, HELD_CR);
	aUbfx(e, 0, cr, 31 - in->ra, 1);
	aUbfx(e, 1, cr, 31 - in->rb, 1);
	switch (in->op) {
	case 1: aDp(e, A_ORR, 0, 0, 1, S_LSL, 0); logicImm(e, A_EOR_IMM, A_EOR, 0, 0, 1, 16); break;   // crnor
	case 4: aDp(e, A_BIC, 0, 0, 1, S_LSL, 0); break;                                              // crandc
	case 6: aDp(e, A_EOR, 0, 0, 1, S_LSL, 0); break;                                              // crxor
	case 7: aDp(e, A_AND, 0, 0, 1, S_LSL, 0); logicImm(e, A_EOR_IMM, A_EOR, 0, 0, 1, 16); break;   // crnand
	case 8: aDp(e, A_AND, 0, 0, 1, S_LSL, 0); break;                                              // crand
	case 9: aDp(e, A_EOR, 0, 0, 1, S_LSL, 0); logicImm(e, A_EOR_IMM, A_EOR, 0, 0, 1, 16); break;   // creqv
	case 13: logicImm(e, A_EOR_IMM, A_EOR, 1, 1, 1, 16); aDp(e, A_ORR, 0, 0, 1, S_LSL, 0); break;  // crorc
	default: aDp(e, A_ORR, 0, 0, 1, S_LSL, 0); break;                                             // cror
	}
	aBfi(e, cr, 0, 31 - in->rd, 1);
	toCr(c, cr);
}

static void emitSpr(struct Ctx* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	switch (in->op) {
	case SPR_MFLR: ldCpu(e, 0, OFF(lr), 4); storeGpr(c, in->rd, 0); break;
	case SPR_MFCTR: ldCpu(e, 0, OFF(ctr), 4); storeGpr(c, in->rd, 0); break;
	case SPR_MFXER: loadGpr(c, 0, HELD_XER); storeGpr(c, in->rd, 0); break;
	case SPR_MFCR: loadGpr(c, 0, HELD_CR); storeGpr(c, in->rd, 0); break;
	case SPR_MTLR: loadGpr(c, 0, in->rd); stCpu(e, 0, OFF(lr), 4); break;
	case SPR_MTCTR: loadGpr(c, 0, in->rd); stCpu(e, 0, OFF(ctr), 4); break;
	case SPR_MTXER:
		loadGpr(c, 0, in->rd);
		andImm(e, 0, 0, 0xe000007f, 16);
		stCpu(e, 0, OFF(xer), 4);
		dropOne(c, HELD_XER);
		break;
	case SPR_MTCRF:
		loadGpr(c, 0, in->rd);
		andImm(e, 0, 0, in->crm, 16);
		ldCpu(e, 1, OFF(cr), 4);
		andImm(e, 1, 1, ~in->crm, 16);
		aDp(e, A_ORR, 1, 1, 0, S_LSL, 0);
		stCpu(e, 1, OFF(cr), 4);
		dropOne(c, HELD_CR);
		break;
	default:
		// The privileged ones: the exact CPU's where MSR[PR] is set (it takes the exception).
		ldCpu(e, 0, OFF(msr), 4);
		tstImm(e, 0, PPC_MSR_PR, 16);
		stepIf(c, C_NE, in);
		if (in->op == SPR_MFMSR) {
			storeGpr(c, in->rd, 0);
		} else if (in->op == SPR_MFSPR) {
			ldCpu(e, 0, (uint32_t) sprOffset(in->imm), 4);
			storeGpr(c, in->rd, 0);
		} else {
			loadGpr(c, 0, in->rd);
			stCpu(e, 0, (uint32_t) sprOffset(in->imm), 4);
		}
		break;
	}
}

// mftb and mfspr of DEC (I_TIME): ppc.inc's ppc_tb and ppc_dec at this instruction's cycle, which
// comes before the decrementer's next underflow (decZero - cycles > 0).
static void emitTime(struct Ctx* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	if (in->op == 2) {
		ldCpu(e, 0, OFF(msr), 4);
		tstImm(e, 0, PPC_MSR_PR, 16);
		stepIf(c, C_NE, in);
	}
	ldJit(e, 0, JOFF(runEnd), 4);
	aDp(e, A_ADD, 0, R_CYC, 0, S_LSL, 0);
	if (c->pendCost) {
		aMovImm(e, 1, (uint32_t) c->pendCost);
		aDp(e, A_ADD, 0, 0, 1, S_LSL, 0);
	}
	ldJit(e, 1, JOFF(baseCycles), 8);
	aDp(e, A_ADD | W64, 0, 1, 0, S_LSL, 0);
	ldCpu(e, 2, OFF(tbDivider), 4);
	if (in->op == 2) {
		// ceil((decZero - cycles) / divider) - 1
		ldCpu(e, 1, OFF(decZero), 8);
		aDp(e, A_SUB | W64, 0, 1, 0, S_LSL, 0);
		aDp(e, A_ADD | W64, 0, 0, 2, S_LSL, 0);
		aDpImm(e, A_SUB_IMM | W64, 0, 0, 1);
		emit32(e, 0x9AC00800 | (2u << 16) | (0u << 5) | 0u);   // udiv x0, x0, x2
		aDpImm(e, A_SUB_IMM, 0, 0, 1);
	} else {
		ldCpu(e, 1, OFF(tbCycles), 8);
		aDp(e, A_SUB | W64, 0, 0, 1, S_LSL, 0);
		emit32(e, 0x9AC00800 | (2u << 16) | (0u << 5) | 0u);   // udiv x0, x0, x2
		ldCpu(e, 1, OFF(tbBase), 8);
		aDp(e, A_ADD | W64, 0, 0, 1, S_LSL, 0);
		if (in->op == 1) {
			aLsrImmX(e, 0, 0, 32);
		}
	}
	storeGpr(c, in->rd, 0);
}

// tw and twi: the exact CPU's where the trap's condition holds (TO's bits: less, greater, equal, less
// and greater unsigned), else nothing.
static void emitTrap(struct Ctx* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	unsigned const to = in->rd;
	if (!to) {
		return;
	}
	static const int conds[5] = { C_LT, C_GT, C_EQ, C_LO, C_HI };
	loadGpr(c, 0, in->ra);
	if (in->opcode >> 26 == 3) {
		aMovImm(e, 1, in->imm);
	} else {
		loadGpr(c, 1, in->rb);
	}
	aMovImm(e, 2, 1);
	aDp(e, A_SUBS, ZR, 0, 1, S_LSL, 0);
	aMovImm(e, 3, 0);
	for (int k = 0; k < 5; ++k) {
		if (to & (16 >> k)) {
			aCsel(e, 3, 2, 3, conds[k]);
		}
	}
	cmpImm(e, 3, 0, 16);
	stepIf(c, C_NE, in);
}

static int memKind(const struct Inst* in) {
	if (in->load) {
		return in->size == 4 ? MEM_LOAD32 : in->size == 1 ? MEM_LOAD8 : in->signExtend ? MEM_LOADS16 : MEM_LOAD16;
	}
	return in->size == 4 ? MEM_STORE32 : in->size == 2 ? MEM_STORE16 : MEM_STORE8;
}

// The effective address into w1: rA (or 0 where it is r0, but for the update forms) plus d or rB.
static void emitEa(struct Ctx* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	if (in->ra || in->update) {
		int const a = gpr(c, in->ra);
		if (in->indexed) {
			aDp(e, A_ADD, 1, a, gpr(c, in->rb), S_LSL, 0);
		} else if (in->imm) {
			aAddImm(e, 1, a, (int32_t) in->imm, 16);
		} else {
			aMov(e, 1, a);
		}
	} else if (in->indexed) {
		loadGpr(c, 1, in->rb);
	} else {
		aMovImm(e, 1, in->imm);
	}
}

// lmw and stmw: the address in w24 across the accesses, each a word's through the memory routines
// (one that takes an exception leaves for the exact CPU, the registers before it done, as the exact
// CPU leaves them).
static void emitMulti(struct Ctx* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	syncState(c);
	emitEa(c, in);
	tstImm(e, 1, 3, 16);
	stepIf(c, C_NE, in);
	ldCpu(e, 0, OFF(msr), 4);
	tstImm(e, 0, PPC_MSR_LE, 16);
	stepIf(c, C_NE, in);
	aMov(e, R_UPD, 1);
	int const kind = in->load ? MEM_LOAD32 : MEM_STORE32;
	int const record = c->stubCount;
	for (int r = in->rd; r < 32; ++r) {
		if (r > in->rd) {
			aDpImm(e, A_ADD_IMM, 1, R_UPD, (unsigned) (4 * (r - in->rd)));
		}
		int const k = heldAt(c, r);
		if (!in->load) {
			if (k >= 0) {
				aMov(e, 2, heldRegs[k]);
			} else {
				aLdr(e, 2, R_CPU, GPR(r));
			}
		}
		if (r == in->rd) {
			callMem(c, in, kind, -1);
		} else {
			aBl(e, c->jit->memRoutines[kind]);
			c->also[c->alsoCount].site = aCbnz(e, ZR, NULL);
			c->also[c->alsoCount++].stub = record;
		}
		if (in->load) {
			aStr(e, 0, R_CPU, GPR(r));
			if (k >= 0) {
				c->held[k] = -1;
			}
		}
	}
}

static void emitMem(struct Ctx* c, const struct Inst* in, int cost) {
	struct Emitter* e = &c->e;
	emitEa(c, in);
	if (in->update) {
		aMov(e, R_UPD, 1);
	}
	if (!in->load) {
		loadGpr(c, 2, in->rd);
		if (in->reverse) {
			if (in->size == 2) {
				aRev16(e, 2, 2);
				aUxth(e, 2, 2);
			} else {
				aRev(e, 2, 2);
			}
		}
	}
	callMem(c, in, memKind(in), cost);
	if (in->load) {
		if (in->reverse) {
			if (in->size == 2) {
				aRev16(e, 0, 0);
				aUxth(e, 0, 0);
			} else {
				aRev(e, 0, 0);
			}
		}
		storeGpr(c, in->rd, 0);
	}
	if (in->update) {
		storeGpr(c, in->ra, R_UPD);
	}
}

// MSR[FP] made sure of, once in a block: only an instruction the exact CPU runs can change it.
static void needFp(struct Ctx* c, const struct Inst* in) {
	if (!c->fpOn) {
		ldCpu(&c->e, 0, OFF(msr), 4);
		tstImm(&c->e, 0, PPC_MSR_FP, 16);
		stepIf(c, C_EQ, in);
		c->fpOn = true;
	}
}

// Floating-point loads and stores (ppcfpu.inc's ppc_fpLoadStoreEa), with the exact CPU running the
// cases this leaves out: MSR[FP] clear, a misaligned address (or a double's not on 8 bytes), and
// stfs of a value that would denormalize.
static void emitFMem(struct Ctx* c, const struct Inst* in, int cost) {
	struct Emitter* e = &c->e;
	needFp(c, in);
	emitEa(c, in);
	tstImm(e, 1, in->size == 8 ? 7 : 3, 16);
	stepIf(c, C_NE, in);
	if (!in->load) {
		aFmovXD(e, 2, fpr(c, in->rd));
		if (in->single) {
			// stfs: exponents above 896, and zeros, convert by taking bits; the rest denormalize.
			aUbfxX(e, 0, 2, 52, 11);
			cmpImm(e, 0, 896, 16);
			uint8_t* normal = aBcond(e, C_HI, NULL);
			aLslImmX(e, 0, 2, 1);
			addStub(c, aCbnzX(e, 0, NULL), in->address, false, 0);
			c->stubs[c->stubCount - 1].step = true;
			patchHere(e, normal);
			aLsrImmX(e, 0, 2, 62);
			aUbfxX(e, 2, 2, 29, 30);
			aBfi(e, 2, 0, 30, 2);
		}
	}
	if (in->update) {
		aMov(e, R_UPD, 1);
	}
	int const kind = in->load ? (in->size == 8 ? MEM_LOAD64 : MEM_LOAD32) : (in->size == 8 ? MEM_STORE64 : MEM_STORE32);
	callMem(c, in, kind, cost);
	if (in->load) {
		int const reg = holdFp(c, in->rd);
		if (in->single) {
			// lfs: as the host converts, but for a NaN or infinity (emitCold)
			aUbfx(e, 2, 0, 23, 8);
			cmpImm(e, 2, 0xff, 16);
			struct Cold* const cold = &c->cold[c->coldCount++];
			*cold = (struct Cold) { .slow = aBcond(e, C_EQ, NULL), .reg = reg, .load = true };
			aFmovSW(e, reg, 0);
			aFcvtDS(e, reg, reg);
			cold->back = e->p;
		} else {
			aFmovDX(e, reg, 0);
		}
		toFpr(c, in->rd, reg);
	}
	if (in->update) {
		storeGpr(c, in->ra, R_UPD);
	}
}

// fmr, fneg, fabs, fnabs.
static void emitFMove(struct Ctx* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	needFp(c, in);
	int const from = fpr(c, in->rb), to = holdFp(c, in->rd);
	fp1(e, in->op == FMOVE_FMR ? F_MOV : in->op == FMOVE_FNEG ? F_NEG : F_ABS, to, from);
	if (in->op == FMOVE_FNABS) {
		fp1(e, F_NEG, to, to);
	}
	toFpr(c, in->rd, to);
}

// Floating-point arithmetic (I_FARITH): the exact CPU's operation, called where MSR[FP] is set and FE0
// and FE1 are clear; else the exact CPU runs the instruction (the x86-64 backend's emitFArith).
//
// With the board's fast floating point (PpcBoard's fpFast), the arithmetic and frsp are compiled with
// the host's: ppcfpu.inc's ppc_fpFastArith and frsp's fast case, to the bit, where their rules hold (else
// the call): to nearest with no exception enabled, finite operands (and a divisor not zero), and a normal
// or zero result. An infinite or NaN operand shows in the result, but for a divisor's. FPRF is left to be
// worked out from the result when it is wanted (struct Jit's fprfOf).
static void emitFArithFast(struct Ctx* c, const struct Inst* in, int kind, bool single) {
	struct Emitter* e = &c->e;
	uint32_t const op = in->opcode;
	int const d = (int) (op >> 21 & 31), ra = (int) (op >> 16 & 31), rb = (int) (op >> 11 & 31), rc = (int) (op >> 6 & 31);
	bool* const sure = kind == FAST_FP_FRSP ? &c->fastFrsp : &c->fastArith;
	if (!*sure) {
		ldCpu(e, 0, OFF(fpscr), 4);
		tstImm(e, 0, kind == FAST_FP_FRSP ? FPSCR_FAST_FRSP : FPSCR_FAST_ARITH, 16);
		stepIf(c, C_NE, in);
		*sure = true;
		c->fastFrsp = true;  // (its bits are among the others')
	}
	struct Cold* const cold = &c->cold[c->coldCount++];
	*cold = (struct Cold) { .opcode = op, .from = FPR(d) };
	int to;
	if (kind == FAST_FP_FRSP) {
		// a zero, or a value well inside single precision's normal range (exponents 904 to 1148, a little
		// inside ppcfpu.inc's)
		int const b = fpr(c, rb);
		to = holdFp(c, d);
		aFmovXD(e, 5, b);
		aUbfxX(e, 4, 5, 52, 11);
		aDpImm(e, A_SUB_IMM, 4, 4, 904);
		cmpImm(e, 4, 1148 - 904, 16);
		cold->range = aBcond(e, C_HI, NULL);
		cold->good = e->p;
		aFcvtSD(e, 0, b);
		aFcvtDS(e, to, 0);
	} else {
		int const a = fpr(c, ra);
		int const b = kind != FAST_FP_MUL ? fpr(c, rb) : 0;
		int const m = kind == FAST_FP_MUL || kind >= FAST_FP_MADD ? fpr(c, rc) : 0;
		to = holdFp(c, d);
		if (kind == FAST_FP_DIV) {
			// (a divisor that is zero, denormal, infinite or a NaN)
			aFmovXD(e, 4, b);
			aUbfxX(e, 4, 4, 52, 11);
			aDpImm(e, A_SUB_IMM, 4, 4, 1);
			cmpImm(e, 4, 2045, 16);
			cold->slow = aBcond(e, C_HI, NULL);
		}
		switch (kind) {
		case FAST_FP_ADD: aFpD(e, A_FADD_D, to, a, b); break;
		case FAST_FP_SUB: aFpD(e, A_FSUB_D, to, a, b); break;
		case FAST_FP_MUL: aFpD(e, A_FMUL_D, to, a, m); break;
		case FAST_FP_DIV: aFpD(e, A_FDIV_D, to, a, b); break;
		case FAST_FP_MADD: case FAST_FP_NMADD: fpMadd(e, F_MADD, to, a, m, b); break;
		default: fpMadd(e, F_NMSUB, to, a, m, b); break;
		}
		if (single) {
			aFcvtSD(e, to, to);
			aFcvtDS(e, to, to);
		}
		// a zero, or a normal result (exponents 1 to 2046; 897 to 1150 single precision's)
		unsigned const lo = single ? 897 : 1, hi = single ? 1150 : 2046;
		aFmovXD(e, 5, to);
		aUbfxX(e, 4, 5, 52, 11);
		aDpImm(e, A_SUB_IMM, 4, 4, lo);
		cmpImm(e, 4, hi - lo, 16);
		cold->range = aBcond(e, C_HI, NULL);
		cold->good = e->p;
		if (kind == FAST_FP_NMADD || kind == FAST_FP_NMSUB) {
			fp1(e, F_NEG, to, to);
		}
	}
	toFpr(c, d, to);
	fpAt(e, F_STR, to, R_JIT, JOFF(fprfOf));
	cold->zero = 5;
	cold->reg = to;
	cold->back = e->p;
}

static void emitFArith(struct Ctx* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	if (!c->fpQuiet) {
		ldCpu(e, 0, OFF(msr), 4);
		logicImm(e, A_EOR_IMM, A_EOR, 0, 0, PPC_MSR_FP, 16);
		tstImm(e, 0, PPC_MSR_FP | PPC_MSR_FE0 | PPC_MSR_FE1, 16);
		stepIf(c, C_NE, in);
		c->fpOn = c->fpQuiet = true;
	}
	bool single;
	int const kind = jitFastFpKind(in->opcode, &single);
	bool const record = in->opcode & 1;
	if (kind != FAST_FP_NONE && !record && !c->fpSlow && c->jit->board.fpFast && *c->jit->board.fpFast) {
		emitFArithFast(c, in, kind, single);
		return;
	}
	aMovImm(e, 0, in->opcode);
	aBl(e, fpRoutine);
	dropFp(c, (int) (in->opcode >> 21 & 31));
	if (kind == FAST_FP_NONE || record) {
		dropOne(c, HELD_CR);  // (a comparison, or a record form)
		c->fastArith = c->fastFrsp = false;  // (or the FPSCR written)
	}
}

static void emitCold(struct Ctx* c) {
	struct Emitter* e = &c->e;
	for (int i = 0; i < c->coldCount; ++i) {
		const struct Cold* const k = &c->cold[i];
		if (k->load) {
			// an lfs's NaN or infinity by taking bits (not quieted)
			patchHere(e, k->slow);
			andImm(e, 2, 0, 0x80000000, 16);
			aLslImmX(e, 2, 2, 32);
			andImm(e, 0, 0, 0x7fffff, 16);
			aLslImmX(e, 0, 0, 29);
			aDp(e, A_ORR | W64, 0, 0, 2, S_LSL, 0);
			aMovImm64(e, 2, UINT64_C(0x7ff0000000000000));
			aDp(e, A_ORR | W64, 0, 0, 2, S_LSL, 0);
			aFmovDX(e, k->reg, 0);
			aB(e, k->back);
			continue;
		}
		patchHere(e, k->range);
		aLslImmX(e, 6, k->zero, 1);
		uint8_t* const nonzero = aCbnzX(e, 6, NULL);
		aB(e, k->good);
		patchHere(e, nonzero);
		if (k->slow) {
			patchHere(e, k->slow);
		}
		// (its operands are in the state still, and its result's register is its own)
		aMovImm(e, 0, k->opcode);
		aBl(e, fpRoutine);
		fpAt(e, F_LDR, k->reg, R_CPU, k->from);
		aB(e, k->back);
	}
}

// A direct branch out of the block: linked once its target is compiled.
static void emitLinkJump(struct Ctx* c, uint32_t target) {
	struct Block* block = c->block;
	struct Link* link = &block->out[block->outCount++];
	link->near = !c->fetchMoved && !((target ^ block->pc) & ~0xfffu);
	link->site = aB(&c->e, NULL);
	link->targetKey = target;
	link->from = block;
}

// What a branch's BO and BI test (ppc.inc's ppc_branchTaken): jumps to the returned sites when the
// branch isn't taken.
static void emitBranchTest(struct Ctx* c, const struct Inst* in, bool decrement, uint8_t** notTaken, int* n) {
	struct Emitter* e = &c->e;
	if (decrement && !(in->bo & 4)) {
		ldCpu(e, 0, OFF(ctr), 4);
		aDpImm(e, A_SUBS_IMM, 0, 0, 1);
		stCpu(e, 0, OFF(ctr), 4);
		notTaken[(*n)++] = (in->bo & 2) ? aCbnz(e, 0, NULL) : aCbz(e, 0, NULL);
	}
	if (!(in->bo & 16)) {
		int const k = heldAt(c, HELD_CR), cr = k < 0 ? 0 : heldRegs[k];
		if (k < 0) {
			ldCpu(e, 0, OFF(cr), 4);
		}
		notTaken[(*n)++] = (in->bo & 8) ? aTbz(e, cr, 31 - in->bi, NULL) : aTbnz(e, cr, 31 - in->bi, NULL);
	}
}

static void emitBlockEnd(struct Ctx* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	syncState(c);
	uint32_t const next = in->address + 4;
	uint8_t* notTaken[2];
	int n = 0;
	switch (in->kind) {
	case I_B:
		if (in->link) {
			stCpuImm(e, OFF(lr), next, 4);
		}
		emitLinkJump(c, in->target);
		return;
	case I_BC:
		if (in->link) {
			stCpuImm(e, OFF(lr), next, 4);
		}
		emitBranchTest(c, in, true, notTaken, &n);
		emitLinkJump(c, in->target);
		for (int i = 0; i < n; ++i) {
			patchHere(e, notTaken[i]);
		}
		emitLinkJump(c, next);
		return;
	case I_BCLR:
	case I_BCCTR:
		ldCpu(e, 3, in->kind == I_BCLR ? OFF(lr) : OFF(ctr), 4);
		andImm(e, 3, 3, ~3u, 16);
		if (in->link) {
			stCpuImm(e, OFF(lr), next, 4);
		}
		emitBranchTest(c, in, in->kind == I_BCLR, notTaken, &n);
		{
			uint32_t const mode = c->block->key & 3;
			if (mode) {
				logicImm(e, A_ORR_IMM, A_ORR, 0, 3, mode, 16);
			} else {
				aMov(e, 0, 3);
			}
		}
		aB(e, c->jit->dispatchKey);
		for (int i = 0; i < n; ++i) {
			patchHere(e, notTaken[i]);
		}
		emitLinkJump(c, next);
		return;
	case I_ISYNC:
		stCpu(e, ZR, OFF(fetchValid), 1);
		c->fetchMoved = true;
		emitLinkJump(c, next);
		return;
	default:
		emitLinkJump(c, next);
		return;
	}
}

static void emitExecute(struct Ctx* c, int i) {
	struct Emitter* e = &c->e;
	const struct Inst* in = &c->insts[i];
	syncState(c);
	stCpuImm(e, OFF(pc), in->address, 4);
	aBl(e, syncRoutine);
	aMovX(e, 0, R_JIT);
	aMovImm(e, 1, in->opcode);
	callAbs(e, jitHelperExecute);
	uint8_t* goOn = aCbz(e, 0, NULL);
	aB(e, c->jit->exitExactRoutine);
	patchHere(e, goOn);
	aBl(e, reloadRoutine);
	dropHeld(c);
	c->fetchMoved = true;
	// The exact CPU brought the counts up to date.
	c->idx = 0;
	c->crDirty = false;
	if (i + 1 < c->count) {
		emitCheck(c, i + 1);
	}
}

bool backendCompile(struct Jit* jit, struct Block* block, struct Inst* insts, int count) {
	struct Ctx* c = calloc(1, sizeof(*c));
	if (!c) {
		return false;
	}
	c->jit = jit;
	c->e = (struct Emitter) { jit->codeNext, jit->codeNext, jit->codeEnd };
	c->block = block;
	c->insts = insts;
	c->count = count;
	c->fpSlow = jit->cpu->fpscr & FPSCR_FAST_ARITH;
	dropHeld(c);
	block->out = calloc(2, sizeof(*block->out));
	struct Emitter* e = &c->e;
	block->entry = e->p;
	if (block->idleHead) {
		// An idle loop's head (jitIsIdleHead): once a run has begun since the run loop last looked at
		// one, it leaves for the run loop to look again.
		ldJit(e, 0, JOFF(events), 4);
		ldJit(e, 1, JOFF(idleHeadEvents), 4);
		aDp(e, A_SUBS, ZR, 0, 1, S_LSL, 0);
		addStub(c, aBcond(e, C_NE, NULL), block->pc, false, 0);
		c->stubs[c->stubCount - 1].idle = true;
	}
	emitCheck(c, 0);
	// The page the exact CPU's fetch keeps changes only after the checks: a run that ends at them hasn't
	// fetched from it. A branch from the same page, whose block has seen to it, comes in at the block's end
	// (entryNear), for a check of its own and past this.
	if (block->tlb) {
		// Where the exact CPU's fetch hasn't this page, it translates it, through the TLB
		// (jitFetchPage); the block runs where that gives the page it was made from.
		ldCpu(e, 0, OFF(fetchValid), 1);
		uint8_t* none = aCbz(e, 0, NULL);
		ldCpu(e, 0, OFF(fetchPageEa), 4);
		cmpImm(e, 0, block->pc & ~0xfffu, 16);
		uint8_t* same = aBcond(e, C_EQ, NULL);
		patchHere(e, none);
		aMovX(e, 0, R_JIT);
		aMovImm(e, 1, block->pc);
		callAbs(e, jitFetchPage);
		addStub(c, aCbnz(e, 0, NULL), insts[0].address, false, 0);
		c->stubs[c->stubCount - 1].step = true;
		patchHere(e, same);
		ldCpu(e, 0, OFF(fetchPagePa), 4);
		cmpImm(e, 0, block->pa & ~0xfffu, 16);
		stepIf(c, C_NE, &insts[0]);
	} else {
		// As the exact CPU's fetch would have translated it (with nothing kept)
		stCpuImm(e, OFF(fetchPageEa), block->pc & ~0xfffu, 4);
		stCpuImm(e, OFF(fetchPagePa), block->pa & ~0xfffu, 4);
		stCpuImm(e, OFF(fetchValid), 1, 1);
	}
	uint8_t* const body = e->p;
	if (jit->board.trace) {
		aMovX(e, 0, R_JIT);
		callAbs(e, jitSettleFprf);
		aMovImm(e, 0, block->pc);
		callAbs(e, jit->board.trace);
	} else {
		// A countdown loop makes the times round it surely has room for at once (jitCountdown).
		int const form = jitCountdownForm(insts, count, block->pc);
		if (form >= 0) {
			aBl(e, syncRoutine);
			aMovX(e, 0, R_JIT);
			aMovImm(e, 1, (uint32_t) form);
			callAbs(e, jitCountdown);
			aBl(e, reloadRoutine);
		}
	}
	bool ended = false;
	for (int i = 0; i < count; ++i) {
		const struct Inst* in = &insts[i];
		int cost = in->fold ? foldCost(c, i) : in->cost;
		switch (in->kind) {
		case I_ALU:
			emitAlu(c, in);
			break;
		case I_CMP:
			emitCmp(c, in);
			break;
		case I_CR:
			emitCr(c, in);
			break;
		case I_SPR:
			emitSpr(c, in);
			break;
		case I_NOP:
			break;
		case I_FMOVE:
			emitFMove(c, in);
			break;
		case I_FARITH:
			emitFArith(c, in);
			break;
		case I_TRAP:
			emitTrap(c, in);
			break;
		case I_TIME:
			emitTime(c, in);
			break;
		case I_FMEM:
		case I_MEM:
		case I_MULTI:
			if (in->kind == I_FMEM) {
				emitFMem(c, in, cost);
			} else if (in->kind == I_MULTI) {
				emitMulti(c, in);
			} else {
				emitMem(c, in, cost);
			}
			done(c, i, cost);
			// An interrupt the access raised, or code it wrote over, ends the run here: the slow path leaves
			// for it itself, but for lmw and stmw, which make every access first.
			if (in->kind == I_MULTI) {
				addStub(c, aTbz(e, R_CYC, 31, NULL), in->address + 4, true, in->opcode);
			}
			continue;
		case I_EXECUTE:
			emitExecute(c, i);
			if (instEndsBlock(in)) {
				emitLinkJump(c, in->address + 4);
				ended = true;
			}
			continue;
		default:
			done(c, i, cost);
			emitBlockEnd(c, in);
			ended = true;
			continue;
		}
		done(c, i, cost);
	}
	if (!ended) {
		const struct Inst* last = &insts[count - 1];
		syncState(c);
		emitLinkJump(c, last->address + 4);
	}
	if (!block->idleHead) {
		c->pendCost = c->pendInsn = 0;
		c->crDirty = false;
		block->entryNear = e->p;
		emitCheck(c, 0);
		aB(e, body);
	}
	emitCold(c);
	// The exits from inside the block.
	for (int s = 0; s < c->stubCount; ++s) {
		struct Stub* st = &c->stubs[s];
		if (st->access) {
			// (its record, then its exit)
			patchHere(e, st->site);
			for (int k = 0; k < c->alsoCount; ++k) {
				if (c->also[k].stub == s) {
					patchHere(e, c->also[k].site);
				}
			}
			st->record.leave = st->record.leave ? (int32_t) sizeof(st->record) : 0;
			uint32_t words[sizeof(st->record) / 4];
			memcpy(words, &st->record, sizeof(words));
			for (unsigned k = 0; k < sizeof(words) / 4; ++k) {
				emit32(e, words[k]);
			}
			if (!st->record.leave) {
				continue;
			}
		} else {
			patchHere(e, st->site);
		}
		if (st->cost) {
			addCycles(e, st->cost);
		}
		if (st->insn) {
			addInsn(e, st->insn);
		}
		if (st->crBack >= 0) {
			emitCrInsn(e, st->crBack);
		}
		if (st->after) {
			stCpuImm(e, OFF(op), st->opcode, 4);
		}
		aMovImm(e, 16, st->pc);
		stJit(e, 16, JOFF(exitPc), 4);
		stJitImm(e, JOFF(exitReason), st->idle ? EXIT_IDLE : st->step ? EXIT_STEP : EXIT_CHECK);
		aB(e, jit->exitRoutine);
	}
	// The stubs of the links, which leave to have them linked.
	for (int l = 0; l < block->outCount; ++l) {
		struct Link* link = &block->out[l];
		link->stub = e->p;
		patchHere(e, link->site);
		aMovImm64(e, 0, (uint64_t) (uintptr_t) link);
		aB(e, jit->exitLinkRoutine);
	}
	bool const fits = e->p <= e->end;
	if (fits) {
		flushCode(block->entry, e->p);
		jitNameBlock(block, e->p);
		jit->codeNext = e->p;
	}
	free(c);
	return fits;
}
