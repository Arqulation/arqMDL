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

// The AArch64 backend, laid out as arqGBA's. Register use in generated code:
//   x19  the i960's state (struct I960)        x21  the recompiler's (struct Jit)
//   w20  cycles counted from the run's end: -icount, less jit->nextEvent (0 unless compiled code was
//        made to leave)
//   w22-w27  guest g0-g5        w28 w29 w9  guest r3-r5
//   w0-w8, w16, w17  scratch; memory routines take the address in w0 and a store value in w1, return a
//   load in w0, and keep every guest register
// The condition code stays in AC, in the state.

#define OFF(field) ((uint32_t) offsetof(struct I960, field))
#define JOFF(field) ((uint32_t) offsetof(struct Jit, field))
#define REG(n) (OFF(r) + 4 * (n))

enum {
	R_CPU = 19,
	R_CYC = 20,
	R_JIT = 21,
	LR = 30,
};

static const int8_t hostReg[32] = {
	-1, -1, -1, 28, 29, 9, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
	22, 23, 24, 25, 26, 27, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
};

// Tells the host about code that was written or changed; otherwise it may run what was there before.
static void flushCode(void* start, void* end) {
	codeMemFlush((char*) start, (char*) end);
}

// Points the branch at site somewhere else. This is how blocks are linked and unlinked.
void backendPatchJump(uint8_t* site, const void* target) {
	codeMemWrite();
	patchBranch(site, target);
	codeMemRun();
	flushCode(site, site + 4);
}

// Calls a C function anywhere in the address space.
static void callAbs(struct Emitter* e, const void* fn) {
	aMovImm64(e, 16, (uint64_t) (uintptr_t) fn);
	aBlr(e, 16);
}

// CBZ on an x register.
static uint8_t* aCbzX(struct Emitter* e, int rt, const void* target) {
	uint8_t* site = emitSite(e, 0xB4000000 | rt);
	if (target && site + 4 <= e->end) {
		patchBranch(site, target);
	}
	return site;
}

// Loads or stores a field of a structure at base, whatever its offset; a far one goes through w17.
static void accessField(struct Emitter* e, bool load, int rt, int base, uint32_t offset, int size) {
	if (offset < 4096u * (uint32_t) size && !(offset & (uint32_t) (size - 1))) {
		switch (size) {
		case 8:
			load ? aLdrX(e, rt, base, offset) : aStrX(e, rt, base, offset);
			return;
		case 4:
			load ? aLdr(e, rt, base, offset) : aStr(e, rt, base, offset);
			return;
		case 2:
			load ? aLdrh(e, rt, base, offset) : aStrh(e, rt, base, offset);
			return;
		default:
			load ? aLdrb(e, rt, base, offset) : aStrb(e, rt, base, offset);
			return;
		}
	}
	aMovImm(e, 17, offset);
	uint32_t const op = load ? (size == 8 ? L_LDRX : size == 4 ? L_LDR : size == 2 ? L_LDRH : L_LDRB)
	                         : (size == 8 ? L_STRX : size == 4 ? L_STR : size == 2 ? L_STRH : L_STRB);
	aLdst(e, op, rt, base, 17, L_UXTW);
}

static void loadJit(struct Emitter* e, int rt, uint32_t offset, int size) {
	accessField(e, true, rt, R_JIT, offset, size);
}

static void storeJit(struct Emitter* e, int rt, uint32_t offset, int size) {
	accessField(e, false, rt, R_JIT, offset, size);
}

// Stores a constant to a field of struct Jit, using w16.
static void storeJitImm(struct Emitter* e, uint32_t offset, uint32_t value) {
	if (!value) {
		storeJit(e, ZR, offset, 4);
		return;
	}
	aMovImm(e, 16, value);
	storeJit(e, 16, offset, 4);
}

// x = the address of a field of struct Jit.
static void jitField(struct Emitter* e, int x, uint32_t offset) {
	aAddImmX(e, x, R_JIT, offset);
}

// w = the CPU's icount, from w20; uses w16.
static void storeCount(struct Emitter* e) {
	loadJit(e, 16, JOFF(nextEvent), 4);
	aDp(e, A_ADD, 16, R_CYC, 16, S_LSL, 0);
	aDp(e, A_SUB, 16, ZR, 16, S_LSL, 0);
	aStr(e, 16, R_CPU, OFF(icount));
}

// w20 from the CPU's icount; uses w16.
static void loadCount(struct Emitter* e) {
	aLdr(e, R_CYC, R_CPU, OFF(icount));
	loadJit(e, 16, JOFF(nextEvent), 4);
	aDp(e, A_SUB, R_CYC, ZR, R_CYC, S_LSL, 0);
	aDp(e, A_SUB, R_CYC, R_CYC, 16, S_LSL, 0);
}

// Shared routines.

// Preserves x0-x8.
static void emitSpill(struct Emitter* e) {
	aStpW(e, 22, 23, R_CPU, REG(16));
	aStpW(e, 24, 25, R_CPU, REG(18));
	aStpW(e, 26, 27, R_CPU, REG(20));
	aStpW(e, 28, 29, R_CPU, REG(3));
	aStr(e, 9, R_CPU, REG(5));
	storeCount(e);
	aRet(e);
}

// Preserves x0-x8.
static void emitReload(struct Emitter* e) {
	aLdpW(e, 22, 23, R_CPU, REG(16));
	aLdpW(e, 24, 25, R_CPU, REG(18));
	aLdpW(e, 26, 27, R_CPU, REG(20));
	aLdpW(e, 28, 29, R_CPU, REG(3));
	aLdr(e, 9, R_CPU, REG(5));
	loadCount(e);
	aRet(e);
}

// The routine C calls to run compiled code: saves the host's registers, loads the guest's, and jumps to
// the given block.
static void emitEnter(struct Jit* jit, struct Emitter* e) {
	aPush(e, 19, 20, 96);
	aStp(e, 21, 22, 16);
	aStp(e, 23, 24, 32);
	aStp(e, 25, 26, 48);
	aStp(e, 27, 28, 64);
	aStp(e, 29, LR, 80);
	aMovX(e, R_CPU, 0);
	aMovImm64(e, R_JIT, (uint64_t) (uintptr_t) jit);
	aMovX(e, 2, SP);
	storeJit(e, 2, JOFF(hostStack), 8);
	aMovX(e, 0, 1);
	aBl(e, jit->reloadRoutine);
	aBr(e, 0);
}

// The way back out: stores the guest registers, restores the host's, and returns the reason.
static void emitExit(struct Jit* jit, struct Emitter* e) {
	loadJit(e, 2, JOFF(hostStack), 8);
	aMovX(e, SP, 2);
	aBl(e, jit->spillRoutine);
	loadJit(e, 0, JOFF(exitReason), 4);
	aLdp(e, 21, 22, 16);
	aLdp(e, 23, 24, 32);
	aLdp(e, 25, 26, 48);
	aLdp(e, 27, 28, 64);
	aLdp(e, 29, LR, 80);
	aPop(e, 19, 20, 96);
	aRet(e);
}

// The shared tail of the exit stubs of unlinked branches; x0 holds the link.
static void emitExitLink(struct Jit* jit, struct Emitter* e) {
	aLdr(e, 1, 0, offsetof(struct Link, targetKey));
	storeJit(e, 1, JOFF(exitPc), 4);
	storeJit(e, 0, JOFF(exitLink), 8);
	storeJitImm(e, JOFF(exitReason), EXIT_LINK);
	aB(e, jit->exitRoutine);
}

// Looks up the block for a key in w0 and jumps to it, or leaves for the run loop.
static void emitDispatchKey(struct Jit* jit, struct Emitter* e) {
	aLsrImm(e, 2, 0, 13);
	aDp(e, A_EOR, 2, 2, 0, S_LSL, 0);
	aAndBits(e, 2, 2, 0, LOOKUP_BITS);
	loadJit(e, 1, JOFF(lookup), 8);
	aDp(e, A_ADD | W64, 1, 1, 2, S_LSL, 4);
	aLdr(e, 3, 1, 0);
	aDp(e, A_SUBS, ZR, 3, 0, S_LSL, 0);
	uint8_t* miss = aBcond(e, C_NE, NULL);
	aLdrX(e, 3, 1, 8);
	aBr(e, 3);
	patchHere(e, miss);
	jit->lookupMiss = e->p;
	storeJit(e, 0, JOFF(exitPc), 4);
	storeJitImm(e, JOFF(exitReason), EXIT_LOOKUP);
	aB(e, jit->exitRoutine);
}

// Leaves with the state as it is (EXIT_EXACT): after a stall, or after the exact CPU went somewhere
// compiled code doesn't follow.
static void emitExitExact(struct Jit* jit, struct Emitter* e) {
	storeJitImm(e, JOFF(exitReason), EXIT_EXACT);
	aB(e, jit->exitRoutine);
}

// Memory access routines: memory straight through the board's page tables, everything else through the
// exact CPU's accesses (jitSlowAccess).

// Goes through the board's bus; w0 = address, w1 = a value to store. After a stall the instruction
// leaves its destination as it was, and compiled code leaves for the run loop.
static void emitSlowPath(struct Jit* jit, struct Emitter* e, int kind) {
	// The return address identifies the guest instruction, should the access stall.
	storeJit(e, LR, JOFF(siteReturn), 8);
	storeCount(e);
	aPush(e, 9, LR, 16);
	aMov(e, 3, 1);
	aMov(e, 2, 0);
	aMovImm(e, 1, (uint32_t) kind);
	aMovX(e, 0, R_JIT);
	callAbs(e, jitSlowAccess);
	aPop(e, 9, LR, 16);
	loadCount(e);
	aLdrb(e, 16, R_CPU, OFF(stalled));
	uint8_t* stalled = aCbnz(e, 16, NULL);
	aRet(e);
	patchHere(e, stalled);
	emitExitExact(jit, e);
}

// Loads data into w0 from [x3 + w2].
static void emitLoadData(struct Emitter* e, int kind) {
	switch (kind) {
	case MEM_LOAD32:
		aLdst(e, L_LDR, 0, 3, 2, L_UXTW);
		break;
	case MEM_LOAD16:
		aLdst(e, L_LDRH, 0, 3, 2, L_UXTW);
		break;
	case MEM_LOADS16:
		aLdst(e, L_LDRSH, 0, 3, 2, L_UXTW);
		break;
	case MEM_LOADS8:
		aLdst(e, L_LDRSB, 0, 3, 2, L_UXTW);
		break;
	default:
		aLdst(e, L_LDRB, 0, 3, 2, L_UXTW);
		break;
	}
}

// A load or store of a byte, halfword or word. Memory the board maps is read and written straight, at an
// address aligned to the size (the exact CPU splits others into bytes); a store to a word compiled code
// depends on goes through the board, which tells the recompiler.
static uint8_t* emitMemRoutine(struct Jit* jit, struct Emitter* e, int kind) {
	uint8_t* start = e->p;
	bool store = kind >= MEM_STORE32;
	int size = accessSize(kind);
	uint8_t* toSlow[4];
	int slowCount = 0;
	uint8_t* toCode = NULL;
	uint8_t* plain = NULL;
	aLsrImm(e, 2, 0, BOARD_PAGE_SHIFT);
	if (store) {
		// A page with compiled code: the word's code map says whether this store lands on it.
		jitField(e, 3, JOFF(codePages));
		aLdst(e, L_LDRB, 3, 3, 2, L_UXTW);
		toCode = aCbnz(e, 3, NULL);
		plain = e->p;
	}
	jitField(e, 3, store ? JOFF(writePage) : JOFF(readPage));
	aLdst(e, L_LDRX, 3, 3, 2, L_UXTW | 0x1000);
	toSlow[slowCount++] = aCbzX(e, 3, NULL);
	if (size > 1) {
		aAndBits(e, 16, 0, 0, size == 4 ? 2 : 1);
		toSlow[slowCount++] = aCbnz(e, 16, NULL);
	}
	aUxth(e, 2, 0);
	if (store) {
		aLdst(e, size == 4 ? L_STR : size == 2 ? L_STRH : L_STRB, 1, 3, 2, L_UXTW);
	} else {
		emitLoadData(e, kind);
	}
	aRet(e);
	if (store) {
		// w3 = the memory's code kind
		patchHere(e, toCode);
		jitField(e, 16, JOFF(codeBase));
		aLdst(e, L_LDR, 16, 16, 3, L_UXTW | 0x1000);
		aDp(e, A_SUB, 16, 0, 16, S_LSL, 0);
		aLsrImm(e, 16, 16, 2);
		jitField(e, 17, JOFF(codeMap));
		aLdst(e, L_LDRX, 17, 17, 3, L_UXTW | 0x1000);
		aLdst(e, L_LDRB, 16, 17, 16, L_UXTW);
		aCbz(e, 16, plain);
		toSlow[slowCount++] = aB(e, NULL);
	}
	for (int i = 0; i < slowCount; ++i) {
		patchHere(e, toSlow[i]);
	}
	emitSlowPath(jit, e, kind);
	return start;
}

// Emits everything shared: the entry and exit, the dispatcher, and the memory routines. They are emitted
// once and sit before the first block.
bool backendInit(struct Jit* jit) {
	struct Emitter e = { .start = jit->codeNext, .p = jit->codeNext, .end = jit->codeEnd };
	codeMemWrite();
	jit->spillRoutine = e.p;
	emitSpill(&e);
	jit->reloadRoutine = e.p;
	emitReload(&e);
	jit->enter = (int (*)(struct I960*, void*)) (void*) e.p;
	emitEnter(jit, &e);
	jit->exitRoutine = e.p;
	emitExit(jit, &e);
	jit->exitLinkRoutine = e.p;
	emitExitLink(jit, &e);
	jit->dispatchKey = e.p;
	emitDispatchKey(jit, &e);
	uint8_t* const routines = e.p;
	for (int kind = 0; kind < 8; ++kind) {
		jit->memRoutines[kind] = emitMemRoutine(jit, &e, kind);
	}
	codeMemRun();
	if (e.p > e.end) {
		return false;
	}
	// For ARQMDL_JIT_PERFMAP.
	static const char* const kinds[8] = { "load32", "load16", "load8", "loadS8", "loadS16", "store32", "store16", "store8" };
	jitNameCode(jit->spillRoutine, jit->reloadRoutine, "spill");
	jitNameCode(jit->reloadRoutine, (void*) jit->enter, "reload");
	jitNameCode((void*) jit->enter, jit->exitRoutine, "enter");
	jitNameCode(jit->exitRoutine, jit->exitLinkRoutine, "exit");
	jitNameCode(jit->exitLinkRoutine, jit->dispatchKey, "exitLink");
	jitNameCode(jit->dispatchKey, routines, "dispatch");
	for (int kind = 0; kind < 8; ++kind) {
		char name[32];
		snprintf(name, sizeof(name), "mem.%s", kinds[kind]);
		jitNameCode(jit->memRoutines[kind], kind < 7 ? jit->memRoutines[kind + 1] : e.p, name);
	}
	flushCode(jit->codeNext, e.p);
	jit->codeNext = e.p;
	return true;
}

// Block compiler.

struct Stub {
	uint8_t* site;
	uint32_t pc;
	int pending;
	// The instruction it comes before.
	int index;
	// In a careful copy: what the check covers (jit-compile.h: ownCost), where the instruction's code
	// continues after the check, and whether events inside it can run after it.
	int cost;
	uint8_t* resume;
	bool deferrable;
};

struct Compiler {
	struct Jit* jit;
	struct Block* block;
	struct Emitter e;
	struct Inst* insts;
	int count;
	// The memory the block runs from (enum CodeKind)
	int kind;
	bool careful;
	// Where a waiting loop's way back out of the block goes, or 0, and the loads it makes through
	// registers it doesn't change, which must be from memory for the loop to be skipped.
	uint32_t idleExit;
	struct {
		uint8_t base;
		int32_t offset;
	} idleLoads[4];
	int idleLoadCount;
	uint8_t liveAfter[MAX_BLOCK_INSTS];
	bool checkpoint[MAX_BLOCK_INSTS + 1];
	int cur;
	// Cycles counted but not yet added to w20.
	int pending;
	struct Stub stubs[MAX_BLOCK_INSTS + 2];
	int stubCount;
	// In a careful copy, the checks after instructions whose events were put off.
	struct {
		uint8_t* site;
		int index;
	} deferred[MAX_BLOCK_INSTS];
	int deferredCount;
	// At most an instruction's check's, its forms' (two each, for a conditional branch) and a rewritten
	// word's way out to compile another form; and the block's last.
	struct Link links[(2 + 2 * MAX_FORMS) * MAX_BLOCK_INSTS + 16];
	uint8_t* linkSites[(2 + 2 * MAX_FORMS) * MAX_BLOCK_INSTS + 16];
	int linkCount;
	// Loads and stores of several words whose memory isn't straight memory: the exact CPU makes them,
	// from the cold code.
	struct SlowTransfer {
		const struct Inst* in;
		// A store's: code in the page, no burst, no memory, misaligned, past the page.
		uint8_t* sites[5];
		int siteCount;
		uint8_t* join;
	} transfers[MAX_FORMS * MAX_BLOCK_INSTS];
	int transferCount;
};

#include "../jit-compile.h"
#include "../jit-layout.h"

// Cycles are counted up while compiling and added to the counter in one go; pending is what has been
// counted since the last add.
static void resetPending(struct Compiler* c) {
	c->pending = 0;
}

static void pendAdd(struct Compiler* c, int cycles) {
	c->pending += cycles;
}

// Adds the cycles counted to the counter. Leaves the flags alone.
static void flushPending(struct Compiler* c) {
	if (c->pending) {
		aAddImm(&c->e, R_CYC, R_CYC, c->pending, 17);
	}
	resetPending(c);
}

// Loads a guest register into a host one.
static void loadGuest(struct Compiler* c, int dst, int r) {
	if (hostReg[r] >= 0) {
		aMov(&c->e, dst, hostReg[r]);
	} else {
		aLdr(&c->e, dst, R_CPU, REG(r));
	}
}

// The host register a guest register's value can be read from: its own, or dst loaded with it.
static int guestIn(struct Compiler* c, int dst, int r) {
	if (hostReg[r] >= 0) {
		return hostReg[r];
	}
	aLdr(&c->e, dst, R_CPU, REG(r));
	return dst;
}

static void storeGuest(struct Compiler* c, int r, int src) {
	if (hostReg[r] >= 0) {
		aMov(&c->e, hostReg[r], src);
	} else {
		aStr(&c->e, src, R_CPU, REG(r));
	}
}

// Uses w16.
static void storeGuestImm(struct Compiler* c, int r, uint32_t value) {
	if (hostReg[r] >= 0) {
		aMovImm(&c->e, hostReg[r], value);
	} else if (!value) {
		aStr(&c->e, ZR, R_CPU, REG(r));
	} else {
		aMovImm(&c->e, 16, value);
		aStr(&c->e, 16, R_CPU, REG(r));
	}
}

// A REG or COBR source: a register, or a literal (its number).
static void loadOperand(struct Compiler* c, int dst, uint8_t reg, bool lit) {
	if (lit) {
		aMovImm(&c->e, dst, reg);
	} else {
		loadGuest(c, dst, reg);
	}
}

static void emitCheck(struct Compiler* c, int index, int ahead) {
	struct Emitter* e = &c->e;
	int const total = c->pending + ahead;
	if (total < 0x1000) {
		aDpImm(e, A_ADDS_IMM, ZR, R_CYC, (unsigned) total);
	} else {
		aAddImm(e, 16, R_CYC, total, 17);
		aDpImm(e, A_SUBS_IMM, ZR, 16, 0);
	}
	struct Stub* stub = &c->stubs[c->stubCount++];
	stub->site = aBcond(e, C_GE, NULL);
	stub->pc = c->insts[index].address;
	stub->pending = c->pending;
	stub->index = index;
}

// Before calling C: brings the cycles up to date and stores the guest registers.
static void spill(struct Compiler* c) {
	flushPending(c);
	aBl(&c->e, c->jit->spillRoutine);
}

// Jumps to the block at a guest address. It is emitted as a jump to a stub that looks the block up, and
// is patched to go straight there once the block exists.
static void emitLinkTo(struct Compiler* c, uint32_t pc) {
	struct Link* link = &c->links[c->linkCount];
	memset(link, 0, sizeof(*link));
	c->linkSites[c->linkCount++] = aB(&c->e, NULL);
	link->targetKey = blockKey(pc);
	link->from = c->block;
}

// On a waiting loop's way back to its start.
static void emitIdleMark(struct Compiler* c, uint32_t to) {
	if (c->idleExit && c->cur == c->count - 1 && to == c->idleExit) {
		storeJitImm(&c->e, JOFF(idleMark), blockKey(c->insts[0].address));
	}
}

// A jump to a known address.
static void emitDirectBranch(struct Compiler* c, uint32_t target) {
	flushPending(c);
	emitIdleMark(c, target);
	emitLinkTo(c, target);
}

// w0 = target address; the instruction's cost is already pending.
static void emitIndirect(struct Compiler* c) {
	flushPending(c);
	aB(&c->e, c->jit->dispatchKey);
}

// Calls a helper with the state in memory, from compiled code: jit, then up to two arguments. The
// helper's result stays in w0.
static void callHelper(struct Compiler* c, const void* fn, uint32_t a, uint32_t b) {
	struct Emitter* e = &c->e;
	aMovX(e, 0, R_JIT);
	aMovImm(e, 1, a);
	aMovImm(e, 2, b);
	callAbs(e, fn);
	aBl(e, c->jit->reloadRoutine);
}

// Compares w1 (t1) with the operand: the flags as for t1 - t2. Uses w2.
static void compareWith(struct Compiler* c, uint8_t src2, bool lit2) {
	struct Emitter* e = &c->e;
	if (lit2) {
		aDpImm(e, A_SUBS_IMM, ZR, 1, src2);
	} else {
		aDp(e, A_SUBS, ZR, 1, guestIn(c, 2, src2), S_LSL, 0);
	}
}

// The condition code of a compare of w1 (t1) with the operand: 4 below, 2 equal, 1 above, in w0. Uses
// w2 and w3.
static void compareCode(struct Compiler* c, uint8_t src2, bool lit2, bool sign) {
	struct Emitter* e = &c->e;
	compareWith(c, src2, lit2);
	aCset(e, 0, sign ? C_LT : C_LO);
	aCset(e, 2, C_EQ);
	aCset(e, 3, sign ? C_GT : C_HI);
	aDp(e, A_ORR, 0, 3, 0, S_LSL, 2);
	aDp(e, A_ORR, 0, 0, 2, S_LSL, 1);
}

// Sets AC's condition code to w0. Uses w2.
static void storeCode(struct Compiler* c) {
	struct Emitter* e = &c->e;
	aLdr(e, 2, R_CPU, OFF(AC));
	aBfi(e, 2, 0, 0, 3);
	aStr(e, 2, R_CPU, OFF(AC));
}

// The four compares, which set the condition code (when anything reads it).
static void emitCompare(struct Compiler* c, const struct Inst* in, int index) {
	struct Emitter* e = &c->e;
	if (!(c->liveAfter[index] & F_CC)) {
		return;
	}
	bool const sign = in->op == REG_CMPI || in->op == REG_CONCMPI;
	if (in->op == REG_CMPO || in->op == REG_CMPI) {
		loadOperand(c, 1, in->src1, in->lit1);
		compareCode(c, in->src2, in->lit2, sign);
		storeCode(c);
		return;
	}
	// concmpo and concmpi: only when the condition code doesn't say less; then 2 if t1 <= t2, else 1.
	aLdr(e, 3, R_CPU, OFF(AC));
	uint8_t* skip = aTbnz(e, 3, 2, NULL);
	loadOperand(c, 1, in->src1, in->lit1);
	compareWith(c, in->src2, in->lit2);
	aCset(e, 0, sign ? C_LE : C_LS);
	aDpImm(e, A_ADD_IMM, 0, 0, 1);
	aBfi(e, 3, 0, 0, 3);
	aStr(e, 3, R_CPU, OFF(AC));
	patchHere(e, skip);
}

// w2 = 1 << (t1 & 31), t1 a register (in w1) or a literal.
static void bitMask(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	if (in->lit1) {
		aMovImm(e, 2, 1u << (in->src1 & 31));
		return;
	}
	int const t1 = guestIn(c, 1, in->src1);
	aMovImm(e, 2, 1);
	aDp(e, A_LSLV, 2, 2, t1, S_LSL, 0);
}

// w0 = w0 <op> t1.
static void aluWithT1(struct Compiler* c, uint32_t alu, const struct Inst* in) {
	struct Emitter* e = &c->e;
	int t1;
	if (in->lit1) {
		aMovImm(e, 1, in->src1);
		t1 = 1;
	} else {
		t1 = guestIn(c, 1, in->src1);
	}
	aDp(e, alu, 0, 0, t1, S_LSL, 0);
}

// The host register holding t1 (w1 for a literal or a register in memory).
static int t1Reg(struct Compiler* c, const struct Inst* in) {
	if (in->lit1) {
		aMovImm(&c->e, 1, in->src1);
		return 1;
	}
	return guestIn(c, 1, in->src1);
}

// A shift of w0 by t1: a literal (below 32) or a register. Shifts of 32 or more give what the exact CPU
// gives: 0, or the sign for shri.
static void emitShift(struct Compiler* c, const struct Inst* in, uint32_t shiftv) {
	struct Emitter* e = &c->e;
	if (in->lit1) {
		if (in->src1) {
			if (shiftv == A_LSLV) {
				aLslImm(e, 0, 0, in->src1);
			} else if (shiftv == A_LSRV) {
				aLsrImm(e, 0, 0, in->src1);
			} else {
				aAsrImm(e, 0, 0, in->src1);
			}
		}
		return;
	}
	int const t1 = guestIn(c, 1, in->src1);
	if (shiftv == A_ASRV) {
		aMovImm(e, 2, 31);
		aDp(e, A_SUBS, ZR, t1, 2, S_LSL, 0);
		aCsel(e, 2, 2, t1, C_HI);
		aDp(e, A_ASRV, 0, 0, 2, S_LSL, 0);
		return;
	}
	aDp(e, shiftv, 2, 0, t1, S_LSL, 0);
	aDpImm(e, A_SUBS_IMM, ZR, t1, 32);
	aCsel(e, 0, ZR, 2, C_HS);
}

// shrdi: the shift right that rounds a negative number towards 0 (the exact CPU's), of w0 by t1.
static void emitShrdi(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	uint8_t* done[4];
	int dones = 0;
	if (in->lit1) {
		if (!in->src1) {
			return;
		}
		aMov(e, 2, 0);
		aAsrImm(e, 0, 0, in->src1);
		done[dones++] = aTbz(e, 2, 31, NULL);
		aAndBits(e, 2, 2, 0, in->src1);
		done[dones++] = aCbz(e, 2, NULL);
		aDpImm(e, A_ADD_IMM, 0, 0, 1);
	} else {
		int const t1 = guestIn(c, 1, in->src1);
		aDpImm(e, A_SUBS_IMM, ZR, t1, 32);
		uint8_t* small = aBcond(e, C_LO, NULL);
		aMov(e, 0, ZR);
		done[dones++] = aB(e, NULL);
		patchHere(e, small);
		aMov(e, 2, 0);
		aDp(e, A_ASRV, 0, 0, t1, S_LSL, 0);
		done[dones++] = aTbz(e, 2, 31, NULL);
		// t2's low t1 bits: they are nonzero if t2 << (32 - t1) is, for t1 from 1; t1 = 0 drops nothing.
		done[dones++] = aCbz(e, t1, NULL);
		aDp(e, A_SUB, 3, ZR, t1, S_LSL, 0);
		aDp(e, A_LSLV, 2, 2, 3, S_LSL, 0);
		done[dones++] = aCbz(e, 2, NULL);
		aDpImm(e, A_ADD_IMM, 0, 0, 1);
	}
	for (int i = 0; i < dones; ++i) {
		patchHere(e, done[i]);
	}
}

// Compiles a REG instruction: w0 = t2 (src2), t1 = src1, the result stored to dst.
static void emitAlu(struct Compiler* c, const struct Inst* in, int index) {
	struct Emitter* e = &c->e;
	pendAdd(c, in->cost);
	if (isCompare(in->op)) {
		emitCompare(c, in, index);
		return;
	}
	if (in->op == REG_NOT) {
		aMvn(e, 0, t1Reg(c, in));
		storeGuest(c, in->dst, 0);
		return;
	}
	loadOperand(c, 0, in->src2, in->lit2);
	switch (in->op) {
	case REG_AND:
		aluWithT1(c, A_AND, in);
		break;
	case REG_ANDNOT:
		aluWithT1(c, A_BIC, in);
		break;
	case REG_NOTAND:
		aDp(e, A_BIC, 0, t1Reg(c, in), 0, S_LSL, 0);
		break;
	case REG_XOR:
		aluWithT1(c, A_EOR, in);
		break;
	case REG_OR:
		aluWithT1(c, A_ORR, in);
		break;
	case REG_NOR:
		aluWithT1(c, A_ORR, in);
		aMvn(e, 0, 0);
		break;
	case REG_XNOR:
		aluWithT1(c, A_EOR, in);
		aMvn(e, 0, 0);
		break;
	case REG_ORNOT:
		aluWithT1(c, A_ORN, in);
		break;
	case REG_NOTOR:
		aDp(e, A_ORN, 0, t1Reg(c, in), 0, S_LSL, 0);
		break;
	case REG_NAND:
		aluWithT1(c, A_AND, in);
		aMvn(e, 0, 0);
		break;
	case REG_NOTBIT:
		bitMask(c, in);
		aDp(e, A_EOR, 0, 0, 2, S_LSL, 0);
		break;
	case REG_SETBIT:
		bitMask(c, in);
		aDp(e, A_ORR, 0, 0, 2, S_LSL, 0);
		break;
	case REG_CLRBIT:
		bitMask(c, in);
		aDp(e, A_BIC, 0, 0, 2, S_LSL, 0);
		break;
	case REG_ALTERBIT:
		// Set if AC's bit 1 is, else cleared.
		bitMask(c, in);
		aDp(e, A_ORR, 3, 0, 2, S_LSL, 0);
		aDp(e, A_BIC, 0, 0, 2, S_LSL, 0);
		aLdr(e, 2, R_CPU, OFF(AC));
		aLogicImm(e, A_ANDS_IMM, ZR, 2, 2);
		aCsel(e, 0, 3, 0, C_NE);
		break;
	case REG_ADDO:
	case REG_ADDI:
		if (in->lit1) {
			aDpImm(e, A_ADD_IMM, 0, 0, in->src1);
		} else {
			aluWithT1(c, A_ADD, in);
		}
		break;
	case REG_SUBO:
	case REG_SUBI:
		if (in->lit1) {
			aDpImm(e, A_SUB_IMM, 0, 0, in->src1);
		} else {
			aluWithT1(c, A_SUB, in);
		}
		break;
	case REG_SHRO:
		emitShift(c, in, A_LSRV);
		break;
	case REG_SHRI:
		emitShift(c, in, A_ASRV);
		break;
	case REG_SHLO:
	case REG_SHLI:
		emitShift(c, in, A_LSLV);
		break;
	case REG_ROTATE:
		// Left by t1: right by 32 - t1, mod 32.
		if (in->lit1) {
			if (in->src1 & 31) {
				aRorImm(e, 0, 0, (32 - (in->src1 & 31)) & 31);
			}
		} else {
			aDp(e, A_SUB, 2, ZR, guestIn(c, 1, in->src1), S_LSL, 0);
			aDp(e, A_RORV, 0, 0, 2, S_LSL, 0);
		}
		break;
	case REG_SHRDI:
		emitShrdi(c, in);
		break;
	default:
		break;
	}
	storeGuest(c, in->dst, 0);
}

// mov, movl, movt and movq: the decoder keeps those whose registers overlap for the exact CPU.
static void emitMov(struct Compiler* c, const struct Inst* in) {
	pendAdd(c, in->cost);
	for (int i = 0; i < in->regs; ++i) {
		if (in->lit1) {
			storeGuestImm(c, in->dst + i, in->src1);
		} else {
			storeGuest(c, in->dst + i, guestIn(c, 0, in->src1 + i));
		}
	}
}

// The flags of AC & mask (bno's and testno's mask is the whole condition code). Uses w0 and w2.
static void testAc(struct Compiler* c, uint8_t mask) {
	struct Emitter* e = &c->e;
	aLdr(e, 0, R_CPU, OFF(AC));
	aMovImm(e, 2, mask ? mask : 7);
	aDp(e, A_ANDS, ZR, 0, 2, S_LSL, 0);
}

// test<cc>: dst = 1 if the condition code matches, else 0.
static void emitTest(struct Compiler* c, const struct Inst* in) {
	pendAdd(c, in->cost);
	testAc(c, in->mask);
	aCset(&c->e, 0, in->mask ? C_NE : C_EQ);
	storeGuest(c, in->dst, 0);
}

// The branches: b and bal always, b<cc> on the condition code (bno on none of it).
static void emitBranch(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	pendAdd(c, in->cost);
	if (in->link) {
		storeGuestImm(c, 30, in->address + 4);
	}
	if (in->mask == 8) {
		emitDirectBranch(c, in->target);
		return;
	}
	flushPending(c);
	testAc(c, in->mask);
	uint8_t* notTaken = aBcond(e, in->mask ? C_EQ : C_NE, NULL);
	emitDirectBranch(c, in->target);
	patchHere(e, notTaken);
	emitDirectBranch(c, in->address + 4);
}

// COBR: compare and branch (on the compare's condition code), or branch on a bit (bbc, bbs).
static void emitCobr(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	pendAdd(c, in->cost);
	flushPending(c);
	if (in->mask == 2 && (in->opcode >> 24 == 0x30 || in->opcode >> 24 == 0x37)) {
		// bbc and bbs: 2 when taken, else 0.
		int const t2 = guestIn(c, 0, in->src2);
		if (in->lit1) {
			aLsrImm(e, 0, t2, in->src1 & 31);
		} else {
			aDp(e, A_LSRV, 0, t2, guestIn(c, 1, in->src1), S_LSL, 0);
		}
		aLdr(e, 2, R_CPU, OFF(AC));
		aBfi(e, 2, ZR, 0, 3);
		uint8_t* other = in->bitSet ? aTbz(e, 0, 0, NULL) : aTbnz(e, 0, 0, NULL);
		aLogicImm(e, A_ORR_IMM, 3, 2, 2);
		aStr(e, 3, R_CPU, OFF(AC));
		emitDirectBranch(c, in->target);
		patchHere(e, other);
		aStr(e, 2, R_CPU, OFF(AC));
		emitDirectBranch(c, in->address + 4);
		return;
	}
	loadOperand(c, 1, in->src1, in->lit1);
	compareCode(c, in->src2, false, in->signedCmp);
	storeCode(c);
	aMovImm(e, 2, in->mask);
	aDp(e, A_ANDS, ZR, 0, 2, S_LSL, 0);
	uint8_t* notTaken = aBcond(e, C_EQ, NULL);
	emitDirectBranch(c, in->target);
	patchHere(e, notTaken);
	emitDirectBranch(c, in->address + 4);
}

// Register-offset loads and stores with a signed 32-bit offset register.
enum {
	L_SXTW = 0xC000,
};

// Loads a word at a signed offset from the state: guest RAM, by jit->ramOffset. Uses w17.
static void loadCpuFar(struct Emitter* e, int rt, int32_t offset) {
	aMovImm(e, 17, (uint32_t) offset);
	aLdst(e, L_LDR, rt, R_CPU, 17, L_SXTW);
}

// Sets the flags for w - value. Uses w16.
static void compareImm(struct Emitter* e, int w, uint32_t value) {
	if (value < 0x1000) {
		aDpImm(e, A_SUBS_IMM, ZR, w, value);
	} else if (-value < 0x1000) {
		aDpImm(e, A_ADDS_IMM, ZR, w, -value);
	} else {
		aMovImm(e, 16, value);
		aDp(e, A_SUBS, ZR, w, 16, S_LSL, 0);
	}
}

// The address of a MEM instruction into w0; uses w2 and w16.
static void emitAddress(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	bool const abase = in->mode == ADDR_ABASE_OFFSET || in->mode == ADDR_ABASE || in->mode == ADDR_ABASE_INDEX || in->mode == ADDR_ABASE_DISP ||
	                   in->mode == ADDR_ABASE_INDEX_DISP;
	bool const index = in->mode == ADDR_ABASE_INDEX || in->mode == ADDR_INDEX_DISP || in->mode == ADDR_ABASE_INDEX_DISP;
	if (in->words == 2 && in->patchable) {
		// The game rewrites the displacement, so it is read from the instruction's second word.
		const struct JitCodeMemory* m = &c->jit->board.code[c->kind - 1];
		loadCpuFar(e, 0, c->jit->ramOffset[c->kind] + (int32_t) (in->address + 4 - m->address));
		if (in->mode == ADDR_IP_DISP) {
			aAddImm(e, 0, 0, (int32_t) (in->address + 8), 16);
		} else if (abase) {
			aDp(e, A_ADD, 0, 0, guestIn(c, 2, in->abase), S_LSL, 0);
		}
	} else if (abase) {
		// abase, plus the offset or displacement (0 for the modes without one)
		if (in->disp) {
			aAddImm(e, 0, guestIn(c, 0, in->abase), (int32_t) in->disp, 16);
		} else {
			loadGuest(c, 0, in->abase);
		}
	} else {
		aMovImm(e, 0, in->disp);
	}
	if (index) {
		aDp(e, A_ADD, 0, 0, guestIn(c, 2, in->index), S_LSL, in->scale);
	}
}

// Runs an instruction on the exact CPU, with its first word fetched. Compiled code goes on after it, or
// to where it went, or leaves for the run loop.
static void emitExecute(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	spill(c);
	callHelper(c, jitHelperExecute, in->opcode, in->address);
	compareImm(e, 0, ~0u);
	uint8_t* goOn = aBcond(e, C_EQ, NULL);
	compareImm(e, 0, JIT_EXACT);
	uint8_t* exact = aBcond(e, C_EQ, NULL);
	aB(e, c->jit->dispatchKey);
	patchHere(e, exact);
	emitExitExact(c->jit, e);
	patchHere(e, goOn);
	if (isTerminator(in)) {
		emitLinkTo(c, in->address + 4 * in->words);
	}
}

// ldl, ldt, ldq, stl, stt and stq: inline when every word is in one page of memory, whole words at a
// time as the exact CPU makes them there; otherwise from the cold code, on the exact CPU.
static void emitTransfer(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	flushPending(c);
	emitAddress(c, in);
	struct SlowTransfer* t = &c->transfers[c->transferCount++];
	t->in = in;
	t->siteCount = 0;
	aLsrImm(e, 2, 0, BOARD_PAGE_SHIFT);
	if (!in->load) {
		jitField(e, 3, JOFF(codePages));
		aLdst(e, L_LDRB, 3, 3, 2, L_UXTW);
		t->sites[t->siteCount++] = aCbnz(e, 3, NULL);
	}
	// Where the bus doesn't go from word to word (MAME's BURST), every word is the same address's.
	jitField(e, 3, JOFF(burstPage));
	aLdst(e, L_LDRB, 3, 3, 2, L_UXTW);
	t->sites[t->siteCount++] = aCbz(e, 3, NULL);
	jitField(e, 3, in->load ? JOFF(readPage) : JOFF(writePage));
	aLdst(e, L_LDRX, 3, 3, 2, L_UXTW | 0x1000);
	t->sites[t->siteCount++] = aCbzX(e, 3, NULL);
	aAndBits(e, 16, 0, 0, 2);
	t->sites[t->siteCount++] = aCbnz(e, 16, NULL);
	aUxth(e, 2, 0);
	compareImm(e, 2, (1u << BOARD_PAGE_SHIFT) - 4 * (uint32_t) in->regs);
	t->sites[t->siteCount++] = aBcond(e, C_HI, NULL);
	aDp(e, A_ADD | W64, 3, 3, 2, S_LSL, 0);
	for (int i = 0; i < in->regs; ++i) {
		int const r = in->dst + i;
		if (in->load) {
			if (hostReg[r] >= 0) {
				aLdr(e, hostReg[r], 3, 4 * (unsigned) i);
			} else {
				aLdr(e, 1, 3, 4 * (unsigned) i);
				aStr(e, 1, R_CPU, REG(r));
			}
		} else {
			aStr(e, guestIn(c, 1, r), 3, 4 * (unsigned) i);
		}
	}
	pendAdd(c, in->cost);
	flushPending(c);
	t->join = e->p;
}

// The cold side of emitTransfer.
static void emitSlowTransfer(struct Compiler* c, const struct SlowTransfer* t) {
	struct Emitter* e = &c->e;
	for (int i = 0; i < t->siteCount; ++i) {
		patchHere(e, t->sites[i]);
	}
	aBl(e, c->jit->spillRoutine);
	callHelper(c, jitHelperExecute, t->in->opcode, t->in->address);
	compareImm(e, 0, ~0u);
	aBcond(e, C_EQ, t->join);
	emitExitExact(c->jit, e);
}

// Loads, stores and lda.
static void emitMem(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	if (in->op == MEM_LDA) {
		pendAdd(c, in->cost);
		emitAddress(c, in);
		storeGuest(c, in->dst, 0);
		return;
	}
	if (in->regs > 1) {
		emitTransfer(c, in);
		return;
	}
	emitAddress(c, in);
	if (!in->load) {
		loadGuest(c, 1, in->dst);
	}
	// The exact CPU counts the cycles before the access, which may ask the time.
	pendAdd(c, in->cost);
	flushPending(c);
	aBl(e, memRoutine(c, memKind(in)));
	jitRecordSite(c->block, (uint32_t) (e->p - c->block->entry), in->address, in->words);
	if (in->load) {
		storeGuest(c, in->dst, 0);
	}
}

// bx and balx: to the effective address, which may be anywhere.
static void emitBx(struct Compiler* c, const struct Inst* in) {
	pendAdd(c, in->cost);
	emitAddress(c, in);
	if (in->link) {
		storeGuestImm(c, in->dst, in->address + 4 * in->words);
	}
	emitIndirect(c);
}

// An instruction left to the exact CPU when debugging (ARQMDL_JIT_STEP): it runs that and what follows
// until compiled code can go on.
static void emitStepExit(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	spill(c);
	callHelper(c, jitHelperStepOne, in->address, 0);
	compareImm(e, 0, ~0u);
	uint8_t* leave = aBcond(e, C_EQ, NULL);
	aB(e, c->jit->dispatchKey);
	patchHere(e, leave);
	emitExitExact(c->jit, e);
}

// Emits one instruction's code, by kind.
static void emitBody(struct Compiler* c, const struct Inst* in, int index) {
	if (jitStepOnly(in)) {
		emitStepExit(c, in);
		return;
	}
	switch (in->kind) {
	case I_ALU:
		emitAlu(c, in, index);
		break;
	case I_MOV:
		emitMov(c, in);
		break;
	case I_TEST:
		emitTest(c, in);
		break;
	case I_COBR:
		emitCobr(c, in);
		break;
	case I_B:
		emitBranch(c, in);
		break;
	case I_MEM:
		emitMem(c, in);
		break;
	case I_BX:
		emitBx(c, in);
		break;
	default:
		emitExecute(c, in);
		break;
	}
}

// Emits an instruction (an i960 instruction has no condition of its own).
static void emitOne(struct Compiler* c, const struct Inst* in, int index) {
	emitBody(c, in, index);
}

// A word the game keeps rewriting: runs the code for the form it holds now, or leaves to compile a new
// form. A form of another length than the one compiled is a new form too.
static void emitPoly(struct Compiler* c, const struct Inst* in, int index) {
	struct Emitter* e = &c->e;
	const struct Poly* poly = in->poly;
	flushPending(c);
	const struct JitCodeMemory* m = &c->jit->board.code[c->kind - 1];
	loadCpuFar(e, 0, c->jit->ramOffset[c->kind] + (int32_t) (in->address - m->address));
	uint8_t* to[MAX_FORMS];
	for (int i = 0; i < poly->count; ++i) {
		to[i] = NULL;
		if (poly->forms[i].words != in->words) {
			continue;
		}
		if (poly->masks[i] == ~0u) {
			compareImm(e, 0, poly->forms[i].opcode);
		} else {
			aMovImm(e, 16, poly->masks[i]);
			aDp(e, A_AND, 1, 0, 16, S_LSL, 0);
			compareImm(e, 1, poly->forms[i].opcode & poly->masks[i]);
		}
		to[i] = aBcond(e, C_EQ, NULL);
	}
	emitLinkTo(c, in->address);
	c->links[c->linkCount - 1].formMiss = true;
	uint8_t* join[MAX_FORMS];
	int joins = 0;
	for (int i = 0; i < poly->count; ++i) {
		const struct Inst* form = &poly->forms[i];
		if (!to[i]) {
			continue;
		}
		patchHere(e, to[i]);
		resetPending(c);
		emitOne(c, form, index);
		if (isTerminator(form) || jitStepOnly(form)) {
			continue;
		}
		flushPending(c);
		join[joins++] = aB(e, NULL);
	}
	for (int i = 0; i < joins; ++i) {
		patchHere(e, join[i]);
	}
}

// Emits one instruction with what surrounds it: the entry point a careful copy needs before it, and the
// check of the time before it.
static void emitInst(struct Compiler* c, int index) {
	const struct Inst* in = &c->insts[index];
	c->cur = index;
	if (c->careful) {
		// Enters here between instructions, with nothing pending.
		c->block->entries[index] = c->e.p;
		int cost = ownCost(c, index);
		emitCheck(c, index, cost);
		struct Stub* stub = &c->stubs[c->stubCount - 1];
		stub->cost = cost;
		stub->resume = c->e.p;
		stub->deferrable = deferrable(c, index);
	} else if (c->checkpoint[index]) {
		emitCheck(c, index, ahead(c, index));
	}
	if (in->poly) {
		emitPoly(c, in, index);
	} else {
		emitOne(c, in, index);
	}
	if (c->careful) {
		flushPending(c);
		if (deferrable(c, index) && fallsThrough(c, index)) {
			aLdrb(&c->e, 16, R_JIT, JOFF(jitDeferred));
			c->deferred[c->deferredCount].site = aCbnz(&c->e, 16, NULL);
			c->deferred[c->deferredCount++].index = index;
		}
	}
}

// At a waiting loop's start: when the last time round came back the same way, in the same run, the times
// round that end before the run does are skipped at once.
static void emitIdleSkip(struct Compiler* c) {
	struct Emitter* e = &c->e;
	uint8_t* again[16];
	int count = 0;
	loadJit(e, 0, JOFF(idleMark), 4);
	compareImm(e, 0, blockKey(c->insts[0].address));
	again[count++] = aBcond(e, C_NE, NULL);
	loadJit(e, 0, JOFF(eventRuns), 4);
	loadJit(e, 1, JOFF(idleRuns), 4);
	aDp(e, A_SUBS, ZR, 0, 1, S_LSL, 0);
	again[count++] = aBcond(e, C_NE, NULL);
	loadJit(e, 0, JOFF(nextEvent), 4);
	loadJit(e, 1, JOFF(idleNext), 4);
	aDp(e, A_SUBS, ZR, 0, 1, S_LSL, 0);
	again[count++] = aBcond(e, C_NE, NULL);
	// w1 = one time round, w0 = the cycles left in the run minus one.
	loadJit(e, 16, JOFF(idleCycles), 4);
	aDp(e, A_SUBS, 1, R_CYC, 16, S_LSL, 0);
	again[count++] = aBcond(e, C_LE, NULL);
	aMvn(e, 0, R_CYC);
	for (int i = 0; i < c->idleLoadCount; ++i) {
		// Through a register: from memory, not the board's registers.
		int r = guestIn(c, 2, c->idleLoads[i].base);
		if (c->idleLoads[i].offset) {
			aAddImm(e, 2, r, c->idleLoads[i].offset, 16);
			r = 2;
		}
		aLsrImm(e, 2, r, BOARD_PAGE_SHIFT);
		jitField(e, 3, JOFF(readPage));
		aLdst(e, L_LDRX, 3, 3, 2, L_UXTW | 0x1000);
		again[count++] = aCbzX(e, 3, NULL);
	}
	again[count++] = aTbnz(e, 0, 31, NULL);
	aUdiv(e, 2, 0, 1);
	aMadd(e, 2, 2, 1, ZR);
	aDp(e, A_ADD, R_CYC, R_CYC, 2, S_LSL, 0);
	for (int i = 0; i < count; ++i) {
		patchHere(e, again[i]);
	}
	storeJit(e, ZR, JOFF(idleMark), 4);
	storeJit(e, R_CYC, JOFF(idleCycles), 4);
	loadJit(e, 0, JOFF(eventRuns), 4);
	storeJit(e, 0, JOFF(idleRuns), 4);
	loadJit(e, 0, JOFF(nextEvent), 4);
	storeJit(e, 0, JOFF(idleNext), 4);
}

// An idle loop's head (jitIsIdleHead): once the run has ended since the run loop last looked at it, it
// leaves for the run loop to look again.
static void emitIdleHead(struct Compiler* c) {
	struct Emitter* e = &c->e;
	loadJit(e, 0, JOFF(eventRuns), 4);
	loadJit(e, 1, JOFF(idleHeadRuns), 4);
	aDp(e, A_SUBS, ZR, 0, 1, S_LSL, 0);
	uint8_t* same = aBcond(e, C_EQ, NULL);
	storeJitImm(e, JOFF(exitPc), c->insts[0].address);
	storeJitImm(e, JOFF(exitReason), EXIT_LOOKUP);
	aB(e, c->jit->exitRoutine);
	patchHere(e, same);
}

// Compiles a block into the stretch being filled: the analysis, then each instruction, then the cold code
// the instructions left for the end (slow paths, exits and stubs). A careful copy goes whole with the cold
// code. Fails if the block doesn't fit, writing nothing past either part.
static bool compileInStretch(struct Jit* jit, struct Block* block, struct Inst* insts, int count) {
	struct Compiler c = {
		.jit = jit,
		.block = block,
		.insts = insts,
		.count = count,
		.kind = block->codeKind,
		.careful = block->careful,
	};
	if (block->careful) {
		c.e = (struct Emitter) { .start = jit->coldNext, .p = jit->coldNext, .end = jit->coldEnd };
	} else {
		c.e = (struct Emitter) { .start = jit->codeNext, .p = jit->codeNext, .end = jit->hotEnd };
	}
	resetPending(&c);
	analyze(&c);
	c.idleExit = idleExit(&c);
	block->entry = c.e.p;
	if (jitIsIdleHead(jit, blockKey(block->pc))) {
		emitIdleHead(&c);
	}
	if (c.idleExit) {
		emitIdleSkip(&c);
	}
	for (int i = 0; i < count; ++i) {
		emitInst(&c, i);
	}
	// A rewritten word's other forms continue past the one it held when compiled.
	const struct Inst* last = &insts[count - 1];
	if ((!isTerminator(last) && !jitStepOnly(last)) || last->poly) {
		flushPending(&c);
		emitLinkTo(&c, last->address + 4 * last->words);
	}
	// Cold code: loads and stores the exact CPU makes, cycle-check exits, and unlinked branches.
	struct Emitter* e = &c.e;
	uint8_t* bodyEnd = e->p;
	if (e->p > e->end) {
		// The body ran past its part: nothing is patched, since the sites past the end were never written.
		abandon(&c);
		return false;
	}
	if (!c.careful) {
		e->p = jit->coldNext;
		e->end = jit->coldEnd;
	}
	uint8_t* cold = e->p;
	block->cold = c.careful ? block->entry : cold;
	resetPending(&c);
	for (int i = 0; i < c.transferCount; ++i) {
		emitSlowTransfer(&c, &c.transfers[i]);
	}
	for (int i = 0; i < c.stubCount; ++i) {
		struct Stub* stub = &c.stubs[i];
		patchHere(e, stub->site);
		if (stub->pending) {
			aAddImm(e, R_CYC, R_CYC, stub->pending, 17);
		}
		if (!block->careful) {
			// Continues in the careful copy from the same instruction, once there is one.
			struct Link* link = &c.links[c.linkCount];
			memset(link, 0, sizeof(*link));
			c.linkSites[c.linkCount++] = aB(e, NULL);
			link->targetKey = blockKey(stub->pc);
			link->careful = true;
			link->index = stub->index;
			link->from = block;
			continue;
		}
		// The run has ended before the instruction, or compiled code has to leave.
		aBl(e, jit->spillRoutine);
		aMovX(e, 0, R_JIT);
		aMovImm(e, 1, (uint32_t) stub->cost);
		aMovImm(e, 2, stub->deferrable);
		aMovImm64(e, 3, (uint64_t) (uintptr_t) block);
		callAbs(e, jitHelperCareful);
		aBl(e, jit->reloadRoutine);
		compareImm(e, 0, CAREFUL_RUN);
		aBcond(e, C_EQ, stub->resume);
		compareImm(e, 0, CAREFUL_LEAVE);
		uint8_t* leaveHere = aBcond(e, C_EQ, NULL);
		// The exact CPU runs the instruction; compiled code continues after it, here if the copy is still
		// there.
		aBl(e, jit->spillRoutine);
		aMovX(e, 0, R_JIT);
		aMovImm(e, 1, stub->pc);
		callAbs(e, jitHelperStepOne);
		aBl(e, jit->reloadRoutine);
		compareImm(e, 0, ~0u);
		uint8_t* leave = aBcond(e, C_EQ, NULL);
		if (stub->index + 1 < count) {
			const struct Inst* in = &insts[stub->index];
			compareImm(e, 0, blockKey(in->address + 4 * in->words));
			uint8_t* elsewhere = aBcond(e, C_NE, NULL);
			aMovImm64(e, 16, (uint64_t) (uintptr_t) &block->valid);
			aLdrb(e, 16, 16, 0);
			uint8_t* gone = aCbz(e, 16, NULL);
			aB(e, block->entries[stub->index + 1]);
			patchHere(e, elsewhere);
			patchHere(e, gone);
		}
		aB(e, jit->dispatchKey);
		patchHere(e, leave);
		emitExitExact(jit, e);
		// Leaves between instructions, for the run loop.
		patchHere(e, leaveHere);
		storeJitImm(e, JOFF(exitPc), stub->pc);
		storeJitImm(e, JOFF(exitReason), EXIT_LOOKUP);
		aB(e, jit->exitRoutine);
	}
	for (int i = 0; i < c.deferredCount; ++i) {
		// The events inside the instruction just done.
		int index = c.deferred[i].index;
		uint32_t next = c.insts[index + 1].address;
		patchHere(e, c.deferred[i].site);
		aBl(e, jit->spillRoutine);
		aMovX(e, 0, R_JIT);
		aMovImm64(e, 1, (uint64_t) (uintptr_t) block);
		callAbs(e, jitHelperDeferred);
		aBl(e, jit->reloadRoutine);
		aCbz(e, 0, block->entries[index + 1]);
		storeJitImm(e, JOFF(exitPc), next);
		storeJitImm(e, JOFF(exitReason), EXIT_LOOKUP);
		aB(e, jit->exitRoutine);
	}
	block->outCount = c.linkCount;
	block->out = malloc((c.linkCount ? c.linkCount : 1) * sizeof(*block->out));
	if (!block->out) {
		abandon(&c);
		return false;
	}
	memcpy(block->out, c.links, c.linkCount * sizeof(*block->out));
	for (int i = 0; i < block->outCount; ++i) {
		struct Link* link = &block->out[i];
		link->site = c.linkSites[i];
		link->stub = e->p;
		aMovImm64(e, 0, (uint64_t) (uintptr_t) link);
		aB(e, jit->exitLinkRoutine);
	}
	if (e->p > e->end) {
		abandon(&c);
		return false;
	}
	for (int i = 0; i < block->outCount; ++i) {
		patchBranch(block->out[i].site, block->out[i].stub);
	}
	if (c.careful) {
		flushCode(c.e.start, e->p);
	} else {
		flushCode(c.e.start, bodyEnd);
		flushCode(cold, e->p);
		jit->codeNext = bodyEnd;
	}
	jitNameBlock(block, bodyEnd, cold, e->p);
	jit->coldNext = e->p;
	return true;
}
