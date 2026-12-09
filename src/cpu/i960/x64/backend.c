/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "../jit-internal.h"
#include "../../../../arqulators/emit/x64/emit.h"
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The x86-64 backend, laid out as arqGBA's. Register use in generated code:
//   r15  the i960's state (struct I960)        rbp  the recompiler's (struct Jit)
//   r14d  cycles counted from the run's end: -icount, less jit->nextEvent (0 unless compiled code was
//         made to leave)
//   rbx rsi rdi r8 r9 r10  guest g0-g5         r11 r12 r13  guest r3-r5
//   rax rcx rdx  scratch; memory routines take the address in ecx and a store value in edx, return a
//   load in eax and clobber only these three
// The condition code stays in AC, in the state.

#define OFF(field) ((int32_t) offsetof(struct I960, field))
#define JOFF(field) ((int32_t) offsetof(struct Jit, field))
#define REG(n) (OFF(r) + 4 * (n))

static const int8_t hostReg[32] = {
	-1, -1, -1, R11, R12, R13, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
	RBX, RSI, RDI, R8, R9, R10, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
};
static const int pinned[] = { RBX, RSI, RDI, R8, R9, R10, R11, R12, R13 };
static const int pinnedGuest[] = { 16, 17, 18, 19, 20, 21, 3, 4, 5 };

// Calls a C function anywhere in the address space.
static void callAbs(struct Emitter* e, const void* fn) {
	xMovI64(e, RAX, (uint64_t) (uintptr_t) fn);
	xCallR(e, RAX);
}

// Points the branch at site somewhere else. This is how blocks are linked and unlinked.
void backendPatchJump(uint8_t* site, const void* target) {
	patchRel32(site, target);
}

// Shared routines.

// The routine that stores the guest registers held in host registers, and the cycle counter, to the CPU
// state. Clobbers rdx.
static void emitSpill(struct Emitter* e) {
	for (int i = 0; i < 9; ++i) {
		xStore(e, 4, M(R15, REG(pinnedGuest[i])), pinned[i]);
	}
	xMovRR(e, 4, RDX, R14);
	xAluRM(e, X_ADD, 4, RDX, M(RBP, JOFF(nextEvent)));
	xNeg(e, 4, R(RDX));
	xStore(e, 4, M(R15, OFF(icount)), RDX);
	xRet(e);
}

// Preserves rax.
static void emitReload(struct Emitter* e) {
	for (int i = 0; i < 9; ++i) {
		xLoad(e, 4, pinned[i], M(R15, REG(pinnedGuest[i])));
	}
	xLoad(e, 4, R14, M(R15, OFF(icount)));
	xNeg(e, 4, R(R14));
	xAluRM(e, X_SUB, 4, R14, M(RBP, JOFF(nextEvent)));
	xRet(e);
}

// The routine C calls to run compiled code: saves the host's registers, loads the guest's, and jumps to
// the given block.
static void emitEnter(struct Jit* jit, struct Emitter* e) {
	xPush(e, RBX);
	xPush(e, RBP);
	xPush(e, R12);
	xPush(e, R13);
	xPush(e, R14);
	xPush(e, R15);
	xAluI(e, X_SUB, 8, R(RSP), 8);
	xMovRR(e, 8, R15, RDI);
	xMovI64(e, RBP, (uint64_t) (uintptr_t) jit);
	xStore(e, 8, M(RBP, JOFF(hostStack)), RSP);
	xMovRR(e, 8, RAX, RSI);
	xCall(e, jit->reloadRoutine);
	xJmpR(e, RAX);
}

// The way back out: stores the guest registers, restores the host's, and returns the reason.
static void emitExit(struct Jit* jit, struct Emitter* e) {
	xLoad(e, 8, RSP, M(RBP, JOFF(hostStack)));
	xCall(e, jit->spillRoutine);
	xLoad(e, 4, RAX, M(RBP, JOFF(exitReason)));
	xAluI(e, X_ADD, 8, R(RSP), 8);
	xPop(e, R15);
	xPop(e, R14);
	xPop(e, R13);
	xPop(e, R12);
	xPop(e, RBP);
	xPop(e, RBX);
	xRet(e);
}

// The shared tail of the exit stubs of unlinked branches; rax holds the link.
static void emitExitLink(struct Jit* jit, struct Emitter* e) {
	xLoad(e, 4, RCX, M(RAX, offsetof(struct Link, targetKey)));
	xStore(e, 4, M(RBP, JOFF(exitPc)), RCX);
	xStore(e, 8, M(RBP, JOFF(exitLink)), RAX);
	xStoreI(e, 4, M(RBP, JOFF(exitReason)), EXIT_LINK);
	xJmp(e, jit->exitRoutine);
}

// Looks up the block for a key in eax and jumps to it, or leaves for the run loop.
static void emitDispatchKey(struct Jit* jit, struct Emitter* e) {
	xMovRR(e, 4, RDX, RAX);
	xShiftI(e, X_SHR, 4, R(RDX), 13);
	xAluRR(e, X_XOR, 4, R(RDX), RAX);
	xAluI(e, X_AND, 4, R(RDX), LOOKUP_SIZE - 1);
	xShiftI(e, X_SHL, 4, R(RDX), 4);
	xLoad(e, 8, RCX, M(RBP, JOFF(lookup)));
	xAluRM(e, X_CMP, 4, RAX, MI(RCX, RDX, 1, 0));
	uint8_t* miss = xJcc(e, CC_NE, NULL);
	xJmpM(e, MI(RCX, RDX, 1, 8));
	patchHere(e, miss);
	jit->lookupMiss = e->p;
	xStore(e, 4, M(RBP, JOFF(exitPc)), RAX);
	xStoreI(e, 4, M(RBP, JOFF(exitReason)), EXIT_LOOKUP);
	xJmp(e, jit->exitRoutine);
}

// Leaves with the state as it is (EXIT_EXACT): after a stall, or after the exact CPU went somewhere
// compiled code doesn't follow.
static void emitExitExact(struct Jit* jit, struct Emitter* e) {
	xStoreI(e, 4, M(RBP, JOFF(exitReason)), EXIT_EXACT);
	xJmp(e, jit->exitRoutine);
}

// Memory access routines: memory straight through the board's page tables, everything else through the
// exact CPU's accesses (jitSlowAccess).

// Goes through the board's bus; ecx = address, edx = a value to store. After a stall the instruction
// leaves its destination as it was, and compiled code leaves for the run loop.
static void emitSlowPath(struct Jit* jit, struct Emitter* e, int kind) {
	// The return address identifies the guest instruction, should the access stall.
	xLoad(e, 8, RAX, M(RSP, 0));
	xStore(e, 8, M(RBP, JOFF(siteReturn)), RAX);
	xMovRR(e, 4, RAX, R14);
	xAluRM(e, X_ADD, 4, RAX, M(RBP, JOFF(nextEvent)));
	xNeg(e, 4, R(RAX));
	xStore(e, 4, M(R15, OFF(icount)), RAX);
	static const int saved[] = { RSI, RDI, R8, R9, R10, R11 };
	for (int i = 0; i < 6; ++i) {
		xPush(e, saved[i]);
	}
	// This also aligns the stack.
	xPush(e, RCX);
	xMovRR(e, 8, RDI, RBP);
	xMovI(e, RSI, (uint32_t) kind);
	xMovRR(e, 4, RAX, RDX);
	xMovRR(e, 4, RDX, RCX);
	xMovRR(e, 4, RCX, RAX);
	callAbs(e, jitSlowAccess);
	xPop(e, RCX);
	for (int i = 5; i >= 0; --i) {
		xPop(e, saved[i]);
	}
	xLoad(e, 4, R14, M(R15, OFF(icount)));
	xNeg(e, 4, R(R14));
	xAluRM(e, X_SUB, 4, R14, M(RBP, JOFF(nextEvent)));
	xAluI(e, X_CMP, 1, M(R15, OFF(stalled)), 0);
	uint8_t* stalled = xJcc(e, CC_NE, NULL);
	xRet(e);
	patchHere(e, stalled);
	emitExitExact(jit, e);
}

// Loads data into eax from [rax + rdx].
static void emitLoadData(struct Emitter* e, int kind) {
	switch (kind) {
	case MEM_LOAD32:
		xLoad(e, 4, RAX, MI(RAX, RDX, 1, 0));
		break;
	case MEM_LOAD16:
		xMovzx(e, RAX, 2, MI(RAX, RDX, 1, 0));
		break;
	case MEM_LOADS16:
		xMovsx(e, RAX, 2, MI(RAX, RDX, 1, 0));
		break;
	case MEM_LOADS8:
		xMovsx(e, RAX, 1, MI(RAX, RDX, 1, 0));
		break;
	default:
		xMovzx(e, RAX, 1, MI(RAX, RDX, 1, 0));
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
	xMovRR(e, 4, RAX, RCX);
	xShiftI(e, X_SHR, 4, R(RAX), BOARD_PAGE_SHIFT);
	if (store) {
		// A page with compiled code: the word's code map says whether this store lands on it.
		xMovzx(e, RAX, 1, MI(RBP, RAX, 1, JOFF(codePages)));
		xTest(e, 4, R(RAX), RAX);
		toCode = xJcc(e, CC_NE, NULL);
		plain = e->p;
		xMovRR(e, 4, RAX, RCX);
		xShiftI(e, X_SHR, 4, R(RAX), BOARD_PAGE_SHIFT);
	}
	xLoad(e, 8, RAX, MI(RBP, RAX, 8, store ? JOFF(writePage) : JOFF(readPage)));
	xTest(e, 8, R(RAX), RAX);
	toSlow[slowCount++] = xJcc(e, CC_E, NULL);
	if (size > 1) {
		xTestI(e, 1, R(RCX), (uint32_t) size - 1);
		toSlow[slowCount++] = xJcc(e, CC_NE, NULL);
	}
	if (store) {
		xMovzx(e, RCX, 2, R(RCX));
		xStore(e, size, MI(RAX, RCX, 1, 0), RDX);
	} else {
		xMovzx(e, RDX, 2, R(RCX));
		emitLoadData(e, kind);
	}
	xRet(e);
	if (store) {
		// eax = the memory's code kind
		patchHere(e, toCode);
		xPush(e, RDX);
		xMovRR(e, 4, RDX, RCX);
		xAluRM(e, X_SUB, 4, RDX, MI(RBP, RAX, 4, JOFF(codeBase)));
		xShiftI(e, X_SHR, 4, R(RDX), 2);
		xLoad(e, 8, RAX, MI(RBP, RAX, 8, JOFF(codeMap)));
		xAluI(e, X_CMP, 1, MI(RAX, RDX, 1, 0), 0);
		xPop(e, RDX);
		xJcc(e, CC_E, plain);
		toSlow[slowCount++] = xJmp(e, NULL);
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
	// Cycles counted but not yet added to r14d.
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
		xLea(&c->e, 4, R14, M(R14, c->pending));
	}
	resetPending(c);
}

// Loads a guest register into a host one.
static void loadGuest(struct Compiler* c, int dst, int r) {
	if (hostReg[r] >= 0) {
		xMovRR(&c->e, 4, dst, hostReg[r]);
	} else {
		xLoad(&c->e, 4, dst, M(R15, REG(r)));
	}
}

static void storeGuest(struct Compiler* c, int r, int src) {
	if (hostReg[r] >= 0) {
		xMovRR(&c->e, 4, hostReg[r], src);
	} else {
		xStore(&c->e, 4, M(R15, REG(r)), src);
	}
}

static void storeGuestImm(struct Compiler* c, int r, uint32_t value) {
	if (hostReg[r] >= 0) {
		xMovIKeepFlags(&c->e, hostReg[r], value);
	} else {
		xStoreI(&c->e, 4, M(R15, REG(r)), value);
	}
}

// A REG or COBR source: a register, or a literal (its number).
static void loadOperand(struct Compiler* c, int dst, uint8_t reg, bool lit) {
	if (lit) {
		xMovIKeepFlags(&c->e, dst, reg);
	} else {
		loadGuest(c, dst, reg);
	}
}

static void emitCheck(struct Compiler* c, int index, int ahead) {
	struct Emitter* e = &c->e;
	xAluI(e, X_CMP, 4, R(R14), -(c->pending + ahead));
	struct Stub* stub = &c->stubs[c->stubCount++];
	stub->site = xJcc(e, CC_GE, NULL);
	stub->pc = c->insts[index].address;
	stub->pending = c->pending;
	stub->index = index;
}

// Before calling C: brings the cycles up to date and stores the guest registers.
static void spill(struct Compiler* c) {
	flushPending(c);
	xCall(&c->e, c->jit->spillRoutine);
}

// Jumps to the block at a guest address. It is emitted as a jump to a stub that looks the block up, and
// is patched to go straight there once the block exists.
static void emitLinkTo(struct Compiler* c, uint32_t pc) {
	struct Link* link = &c->links[c->linkCount];
	memset(link, 0, sizeof(*link));
	c->linkSites[c->linkCount++] = xJmp(&c->e, NULL);
	link->targetKey = blockKey(pc);
	link->from = c->block;
}

// On a waiting loop's way back to its start.
static void emitIdleMark(struct Compiler* c, uint32_t to) {
	if (c->idleExit && c->cur == c->count - 1 && to == c->idleExit) {
		xStoreI(&c->e, 4, M(RBP, JOFF(idleMark)), blockKey(c->insts[0].address));
	}
}

// A jump to a known address.
static void emitDirectBranch(struct Compiler* c, uint32_t target) {
	flushPending(c);
	emitIdleMark(c, target);
	emitLinkTo(c, target);
}

// eax = target address; the instruction's cost is already pending.
static void emitIndirect(struct Compiler* c) {
	flushPending(c);
	xJmp(&c->e, c->jit->dispatchKey);
}

// Calls a helper with the state in memory, from compiled code: jit, then up to two arguments. The
// helper's result stays in eax.
static void callHelper(struct Compiler* c, const void* fn, uint32_t a, uint32_t b) {
	struct Emitter* e = &c->e;
	xMovRR(e, 8, RDI, RBP);
	xMovI(e, RSI, a);
	xMovI(e, RDX, b);
	callAbs(e, fn);
	xCall(e, c->jit->reloadRoutine);
}

// The condition code of a compare of ecx (t1) with the operand: 4 below, 2 equal, 1 above, in eax.
// Clobbers edx.
static void compareCode(struct Compiler* c, uint8_t src2, bool lit2, bool sign) {
	struct Emitter* e = &c->e;
	xAluRR(e, X_XOR, 4, R(RAX), RAX);
	xAluRR(e, X_XOR, 4, R(RDX), RDX);
	if (lit2) {
		xAluI(e, X_CMP, 4, R(RCX), src2);
	} else if (hostReg[src2] >= 0) {
		xAluRR(e, X_CMP, 4, R(RCX), hostReg[src2]);
	} else {
		xAluRM(e, X_CMP, 4, RCX, M(R15, REG(src2)));
	}
	xSetcc(e, sign ? CC_L : CC_B, R(RAX));
	xSetcc(e, sign ? CC_G : CC_A, R(RDX));
	xShiftI(e, X_SHL, 4, R(RAX), 2);
	xAluRR(e, X_OR, 4, R(RAX), RDX);
	xMovIKeepFlags(e, RDX, 2);
	xTest(e, 4, R(RAX), RAX);
	xCmov(e, CC_E, 4, RAX, R(RDX));
}

// Sets AC's condition code to eax. Clobbers edx and the flags.
static void storeCode(struct Compiler* c) {
	struct Emitter* e = &c->e;
	xLoad(e, 4, RDX, M(R15, OFF(AC)));
	xAluI(e, X_AND, 4, R(RDX), ~7);
	xAluRR(e, X_OR, 4, R(RDX), RAX);
	xStore(e, 4, M(R15, OFF(AC)), RDX);
}

// The four compares, which set the condition code (when anything reads it).
static void emitCompare(struct Compiler* c, const struct Inst* in, int index) {
	struct Emitter* e = &c->e;
	if (!(c->liveAfter[index] & F_CC)) {
		return;
	}
	bool const sign = in->op == REG_CMPI || in->op == REG_CONCMPI;
	if (in->op == REG_CMPO || in->op == REG_CMPI) {
		loadOperand(c, RCX, in->src1, in->lit1);
		compareCode(c, in->src2, in->lit2, sign);
		storeCode(c);
		return;
	}
	// concmpo and concmpi: only when the condition code doesn't say less; then 2 if t1 <= t2, else 1.
	xTestI(e, 1, M(R15, OFF(AC)), 4);
	uint8_t* skip = xJcc(e, CC_NE, NULL);
	loadOperand(c, RCX, in->src1, in->lit1);
	xAluRR(e, X_XOR, 4, R(RAX), RAX);
	if (in->lit2) {
		xAluI(e, X_CMP, 4, R(RCX), in->src2);
	} else if (hostReg[in->src2] >= 0) {
		xAluRR(e, X_CMP, 4, R(RCX), hostReg[in->src2]);
	} else {
		xAluRM(e, X_CMP, 4, RCX, M(R15, REG(in->src2)));
	}
	xSetcc(e, sign ? CC_LE : CC_BE, R(RAX));
	xAluI(e, X_ADD, 4, R(RAX), 1);
	storeCode(c);
	patchHere(e, skip);
}

// edx = 1 << (t1 & 31), t1 a register in ecx or a literal.
static void bitMask(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	if (in->lit1) {
		xMovI(e, RDX, 1u << (in->src1 & 31));
		return;
	}
	loadGuest(c, RCX, in->src1);
	xMovI(e, RDX, 1);
	xShiftCl(e, X_SHL, 4, R(RDX));
}

// t1 into ecx, or an ALU operation with it into eax as a literal.
static void aluWithT1(struct Compiler* c, int alu, const struct Inst* in) {
	struct Emitter* e = &c->e;
	if (in->lit1) {
		xAluI(e, alu, 4, R(RAX), in->src1);
	} else if (hostReg[in->src1] >= 0) {
		xAluRR(e, alu, 4, R(RAX), hostReg[in->src1]);
	} else {
		xAluRM(e, alu, 4, RAX, M(R15, REG(in->src1)));
	}
}

// A shift by t1: a literal (below 32) or a register in ecx. Shifts of 32 or more give what the exact CPU
// gives: 0, or the sign for shri.
static void emitShift(struct Compiler* c, const struct Inst* in, int shift) {
	struct Emitter* e = &c->e;
	if (in->lit1) {
		if (in->src1) {
			xShiftI(e, shift, 4, R(RAX), in->src1);
		}
		return;
	}
	loadGuest(c, RCX, in->src1);
	if (shift == X_SAR) {
		xMovI(e, RDX, 31);
		xAluRR(e, X_CMP, 4, R(RCX), RDX);
		xCmov(e, CC_A, 4, RCX, R(RDX));
		xShiftCl(e, X_SAR, 4, R(RAX));
		return;
	}
	xShiftCl(e, shift, 4, R(RAX));
	xAluI(e, X_CMP, 4, R(RCX), 32);
	xMovIKeepFlags(e, RDX, 0);
	xCmov(e, CC_AE, 4, RAX, R(RDX));
}

// shrdi: the shift right that rounds a negative number towards 0 (the exact CPU's), of eax by t1.
static void emitShrdi(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	uint8_t* done[3];
	int dones = 0;
	if (in->lit1) {
		if (!in->src1) {
			return;
		}
		xMovRR(e, 4, RDX, RAX);
		xShiftI(e, X_SAR, 4, R(RAX), in->src1);
		xTest(e, 4, R(RDX), RDX);
		done[dones++] = xJcc(e, CC_NS, NULL);
		xAluI(e, X_AND, 4, R(RDX), (int32_t) ((1u << in->src1) - 1));
		done[dones++] = xJcc(e, CC_E, NULL);
		xAluI(e, X_ADD, 4, R(RAX), 1);
	} else {
		loadGuest(c, RCX, in->src1);
		xAluI(e, X_CMP, 4, R(RCX), 32);
		uint8_t* small = xJcc(e, CC_B, NULL);
		xAluRR(e, X_XOR, 4, R(RAX), RAX);
		done[dones++] = xJmp(e, NULL);
		patchHere(e, small);
		xMovRR(e, 4, RDX, RAX);
		xShiftCl(e, X_SAR, 4, R(RAX));
		xTest(e, 4, R(RDX), RDX);
		done[dones++] = xJcc(e, CC_NS, NULL);
		// t2's low t1 bits: they are nonzero if t2 << (32 - t1) is, for t1 from 1; t1 = 0 drops nothing.
		xTest(e, 4, R(RCX), RCX);
		done[dones++] = xJcc(e, CC_E, NULL);
		xNeg(e, 4, R(RCX));
		xShiftCl(e, X_SHL, 4, R(RDX));
		uint8_t* exact = xJcc(e, CC_E, NULL);
		xAluI(e, X_ADD, 4, R(RAX), 1);
		patchHere(e, exact);
	}
	for (int i = 0; i < dones; ++i) {
		patchHere(e, done[i]);
	}
}

// Compiles a REG instruction: eax = t2 (src2), ecx = t1 (src1), the result stored to dst.
static void emitAlu(struct Compiler* c, const struct Inst* in, int index) {
	struct Emitter* e = &c->e;
	pendAdd(c, in->cost);
	if (isCompare(in->op)) {
		emitCompare(c, in, index);
		return;
	}
	if (in->op == REG_NOT) {
		loadOperand(c, RAX, in->src1, in->lit1);
		xNot(e, 4, R(RAX));
		storeGuest(c, in->dst, RAX);
		return;
	}
	loadOperand(c, RAX, in->src2, in->lit2);
	switch (in->op) {
	case REG_AND:
		aluWithT1(c, X_AND, in);
		break;
	case REG_ANDNOT:
		loadOperand(c, RCX, in->src1, in->lit1);
		xNot(e, 4, R(RCX));
		xAluRR(e, X_AND, 4, R(RAX), RCX);
		break;
	case REG_NOTAND:
		xNot(e, 4, R(RAX));
		aluWithT1(c, X_AND, in);
		break;
	case REG_XOR:
		aluWithT1(c, X_XOR, in);
		break;
	case REG_OR:
		aluWithT1(c, X_OR, in);
		break;
	case REG_NOR:
		aluWithT1(c, X_OR, in);
		xNot(e, 4, R(RAX));
		break;
	case REG_XNOR:
		aluWithT1(c, X_XOR, in);
		xNot(e, 4, R(RAX));
		break;
	case REG_ORNOT:
		loadOperand(c, RCX, in->src1, in->lit1);
		xNot(e, 4, R(RCX));
		xAluRR(e, X_OR, 4, R(RAX), RCX);
		break;
	case REG_NOTOR:
		xNot(e, 4, R(RAX));
		aluWithT1(c, X_OR, in);
		break;
	case REG_NAND:
		aluWithT1(c, X_AND, in);
		xNot(e, 4, R(RAX));
		break;
	case REG_NOTBIT:
		bitMask(c, in);
		xAluRR(e, X_XOR, 4, R(RAX), RDX);
		break;
	case REG_SETBIT:
		bitMask(c, in);
		xAluRR(e, X_OR, 4, R(RAX), RDX);
		break;
	case REG_CLRBIT:
		bitMask(c, in);
		xNot(e, 4, R(RDX));
		xAluRR(e, X_AND, 4, R(RAX), RDX);
		break;
	case REG_ALTERBIT:
		// Set if AC's bit 1 is, else cleared.
		bitMask(c, in);
		xMovRR(e, 4, RCX, RAX);
		xAluRR(e, X_OR, 4, R(RCX), RDX);
		xNot(e, 4, R(RDX));
		xAluRR(e, X_AND, 4, R(RAX), RDX);
		xTestI(e, 1, M(R15, OFF(AC)), 2);
		xCmov(e, CC_NE, 4, RAX, R(RCX));
		break;
	case REG_ADDO:
	case REG_ADDI:
		aluWithT1(c, X_ADD, in);
		break;
	case REG_SUBO:
	case REG_SUBI:
		aluWithT1(c, X_SUB, in);
		break;
	case REG_SHRO:
		emitShift(c, in, X_SHR);
		break;
	case REG_SHRI:
		emitShift(c, in, X_SAR);
		break;
	case REG_SHLO:
	case REG_SHLI:
		emitShift(c, in, X_SHL);
		break;
	case REG_ROTATE:
		if (in->lit1) {
			if (in->src1 & 31) {
				xShiftI(e, X_ROL, 4, R(RAX), in->src1 & 31);
			}
		} else {
			loadGuest(c, RCX, in->src1);
			xShiftCl(e, X_ROL, 4, R(RAX));
		}
		break;
	case REG_SHRDI:
		emitShrdi(c, in);
		break;
	default:
		break;
	}
	storeGuest(c, in->dst, RAX);
}

// mov, movl, movt and movq: the decoder keeps those whose registers overlap for the exact CPU.
static void emitMov(struct Compiler* c, const struct Inst* in) {
	pendAdd(c, in->cost);
	for (int i = 0; i < in->regs; ++i) {
		if (in->lit1) {
			storeGuestImm(c, in->dst + i, in->src1);
		} else {
			loadGuest(c, RAX, in->src1 + i);
			storeGuest(c, in->dst + i, RAX);
		}
	}
}

// test<cc>: dst = 1 if the condition code matches, else 0.
static void emitTest(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	pendAdd(c, in->cost);
	xAluRR(e, X_XOR, 4, R(RAX), RAX);
	xTestI(e, 1, M(R15, OFF(AC)), in->mask ? in->mask : 7);
	xSetcc(e, in->mask ? CC_NE : CC_E, R(RAX));
	storeGuest(c, in->dst, RAX);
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
	xTestI(e, 1, M(R15, OFF(AC)), in->mask ? in->mask : 7);
	uint8_t* notTaken = xJcc(e, in->mask ? CC_E : CC_NE, NULL);
	emitDirectBranch(c, in->target);
	patchHere(e, notTaken);
	emitDirectBranch(c, in->address + 4);
}

// COBR: compare and branch (on the compare's condition code), or branch on a bit (bbc, bbs).
static void emitCobr(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	pendAdd(c, in->cost);
	flushPending(c);
	loadOperand(c, RCX, in->src1, in->lit1);
	uint8_t* notTaken;
	if (in->mask == 2 && (in->opcode >> 24 == 0x30 || in->opcode >> 24 == 0x37)) {
		// bbc and bbs: 2 when taken, else 0.
		loadGuest(c, RAX, in->src2);
		xShiftCl(e, X_SHR, 4, R(RAX));
		xLoad(e, 4, RDX, M(R15, OFF(AC)));
		xAluI(e, X_AND, 4, R(RDX), ~7);
		xTestI(e, 1, R(RAX), 1);
		uint8_t* other = xJcc(e, in->bitSet ? CC_E : CC_NE, NULL);
		xAluI(e, X_OR, 4, R(RDX), 2);
		xStore(e, 4, M(R15, OFF(AC)), RDX);
		emitDirectBranch(c, in->target);
		patchHere(e, other);
		xStore(e, 4, M(R15, OFF(AC)), RDX);
		emitDirectBranch(c, in->address + 4);
		return;
	}
	compareCode(c, in->src2, false, in->signedCmp);
	storeCode(c);
	xTestI(e, 1, R(RAX), in->mask);
	notTaken = xJcc(e, CC_E, NULL);
	emitDirectBranch(c, in->target);
	patchHere(e, notTaken);
	emitDirectBranch(c, in->address + 4);
}

// The address of a MEM instruction into ecx; clobbers edx.
static void emitAddress(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	bool const abase = in->mode == ADDR_ABASE_OFFSET || in->mode == ADDR_ABASE || in->mode == ADDR_ABASE_INDEX || in->mode == ADDR_ABASE_DISP ||
	                   in->mode == ADDR_ABASE_INDEX_DISP;
	bool const index = in->mode == ADDR_ABASE_INDEX || in->mode == ADDR_INDEX_DISP || in->mode == ADDR_ABASE_INDEX_DISP;
	if (in->words == 2 && in->patchable) {
		// The game rewrites the displacement, so it is read from the instruction's second word.
		const struct JitCodeMemory* m = &c->jit->board.code[c->kind - 1];
		xLoad(e, 4, RCX, M(R15, c->jit->ramOffset[c->kind] + (int32_t) (in->address + 4 - m->address)));
		if (in->mode == ADDR_IP_DISP) {
			xLea(e, 4, RCX, M(RCX, (int32_t) (in->address + 8)));
		} else if (abase) {
			loadGuest(c, RDX, in->abase);
			xAluRR(e, X_ADD, 4, R(RCX), RDX);
		}
	} else if (abase) {
		// abase, plus the offset or displacement (0 for the modes without one)
		loadGuest(c, RCX, in->abase);
		if (in->disp) {
			xLea(e, 4, RCX, M(RCX, (int32_t) in->disp));
		}
	} else {
		xMovI(e, RCX, in->disp);
	}
	if (index) {
		loadGuest(c, RDX, in->index);
		if (in->scale) {
			xShiftI(e, X_SHL, 4, R(RDX), in->scale);
		}
		xAluRR(e, X_ADD, 4, R(RCX), RDX);
	}
}

// Runs an instruction on the exact CPU, with its first word fetched. Compiled code goes on after it, or
// to where it went, or leaves for the run loop.
static void emitExecute(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	spill(c);
	callHelper(c, jitHelperExecute, in->opcode, in->address);
	xAluI(e, X_CMP, 4, R(RAX), -1);
	uint8_t* goOn = xJcc(e, CC_E, NULL);
	xAluI(e, X_CMP, 4, R(RAX), (int32_t) JIT_EXACT);
	uint8_t* exact = xJcc(e, CC_E, NULL);
	xJmp(e, c->jit->dispatchKey);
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
	xMovRR(e, 4, RAX, RCX);
	xShiftI(e, X_SHR, 4, R(RAX), BOARD_PAGE_SHIFT);
	if (!in->load) {
		xAluI(e, X_CMP, 1, MI(RBP, RAX, 1, JOFF(codePages)), 0);
		t->sites[t->siteCount++] = xJcc(e, CC_NE, NULL);
	}
	// Where the bus doesn't go from word to word (MAME's BURST), every word is the same address's.
	xAluI(e, X_CMP, 1, MI(RBP, RAX, 1, JOFF(burstPage)), 0);
	t->sites[t->siteCount++] = xJcc(e, CC_E, NULL);
	xLoad(e, 8, RAX, MI(RBP, RAX, 8, in->load ? JOFF(readPage) : JOFF(writePage)));
	xTest(e, 8, R(RAX), RAX);
	t->sites[t->siteCount++] = xJcc(e, CC_E, NULL);
	xTestI(e, 1, R(RCX), 3);
	t->sites[t->siteCount++] = xJcc(e, CC_NE, NULL);
	xMovzx(e, RCX, 2, R(RCX));
	xAluI(e, X_CMP, 4, R(RCX), (1 << BOARD_PAGE_SHIFT) - 4 * in->regs);
	t->sites[t->siteCount++] = xJcc(e, CC_A, NULL);
	for (int i = 0; i < in->regs; ++i) {
		if (in->load) {
			xLoad(e, 4, RDX, MI(RAX, RCX, 1, 4 * i));
			storeGuest(c, in->dst + i, RDX);
		} else {
			loadGuest(c, RDX, in->dst + i);
			xStore(e, 4, MI(RAX, RCX, 1, 4 * i), RDX);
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
	xCall(e, c->jit->spillRoutine);
	callHelper(c, jitHelperExecute, t->in->opcode, t->in->address);
	xAluI(e, X_CMP, 4, R(RAX), -1);
	xJcc(e, CC_E, t->join);
	emitExitExact(c->jit, e);
}

// Loads, stores and lda.
static void emitMem(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	if (in->op == MEM_LDA) {
		pendAdd(c, in->cost);
		emitAddress(c, in);
		storeGuest(c, in->dst, RCX);
		return;
	}
	if (in->regs > 1) {
		emitTransfer(c, in);
		return;
	}
	emitAddress(c, in);
	if (!in->load) {
		loadGuest(c, RDX, in->dst);
	}
	// The exact CPU counts the cycles before the access, which may ask the time.
	pendAdd(c, in->cost);
	flushPending(c);
	xCall(e, memRoutine(c, memKind(in)));
	jitRecordSite(c->block, (uint32_t) (e->p - c->block->entry), in->address, in->words);
	if (in->load) {
		storeGuest(c, in->dst, RAX);
	}
}

// bx and balx: to the effective address, which may be anywhere.
static void emitBx(struct Compiler* c, const struct Inst* in) {
	pendAdd(c, in->cost);
	emitAddress(c, in);
	if (in->link) {
		storeGuestImm(c, in->dst, in->address + 4 * in->words);
	}
	xMovRR(&c->e, 4, RAX, RCX);
	emitIndirect(c);
}

// An instruction left to the exact CPU when debugging (ARQMDL_JIT_STEP): it runs that and what follows
// until compiled code can go on.
static void emitStepExit(struct Compiler* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	spill(c);
	callHelper(c, jitHelperStepOne, in->address, 0);
	xAluI(e, X_CMP, 4, R(RAX), -1);
	uint8_t* leave = xJcc(e, CC_E, NULL);
	xJmp(e, c->jit->dispatchKey);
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
	xLoad(e, 4, RAX, M(R15, c->jit->ramOffset[c->kind] + (int32_t) (in->address - m->address)));
	uint8_t* to[MAX_FORMS];
	for (int i = 0; i < poly->count; ++i) {
		to[i] = NULL;
		if (poly->forms[i].words != in->words) {
			continue;
		}
		if (poly->masks[i] == ~0u) {
			xAluI(e, X_CMP, 4, R(RAX), (int32_t) poly->forms[i].opcode);
		} else {
			xMovRR(e, 4, RCX, RAX);
			xAluI(e, X_AND, 4, R(RCX), (int32_t) poly->masks[i]);
			xAluI(e, X_CMP, 4, R(RCX), (int32_t) (poly->forms[i].opcode & poly->masks[i]));
		}
		to[i] = xJcc(e, CC_E, NULL);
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
		join[joins++] = xJmp(e, NULL);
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
			xAluI(&c->e, X_CMP, 1, M(RBP, JOFF(jitDeferred)), 0);
			c->deferred[c->deferredCount].site = xJcc(&c->e, CC_NE, NULL);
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
	xAluI(e, X_CMP, 4, M(RBP, JOFF(idleMark)), (int32_t) blockKey(c->insts[0].address));
	again[count++] = xJcc(e, CC_NE, NULL);
	xLoad(e, 4, RAX, M(RBP, JOFF(eventRuns)));
	xAluRM(e, X_CMP, 4, RAX, M(RBP, JOFF(idleRuns)));
	again[count++] = xJcc(e, CC_NE, NULL);
	xLoad(e, 4, RAX, M(RBP, JOFF(nextEvent)));
	xAluRM(e, X_CMP, 4, RAX, M(RBP, JOFF(idleNext)));
	again[count++] = xJcc(e, CC_NE, NULL);
	// ecx = one time round, eax = the cycles left in the run minus one.
	xMovRR(e, 4, RCX, R14);
	xAluRM(e, X_SUB, 4, RCX, M(RBP, JOFF(idleCycles)));
	again[count++] = xJcc(e, CC_LE, NULL);
	xMovRR(e, 4, RAX, R14);
	xNot(e, 4, R(RAX));
	for (int i = 0; i < c->idleLoadCount; ++i) {
		// Through a register: from memory, not the board's registers.
		int base = c->idleLoads[i].base;
		loadGuest(c, RDX, base);
		if (c->idleLoads[i].offset) {
			xLea(e, 4, RDX, M(RDX, c->idleLoads[i].offset));
		}
		xShiftI(e, X_SHR, 4, R(RDX), BOARD_PAGE_SHIFT);
		xAluI(e, X_CMP, 8, MI(RBP, RDX, 8, JOFF(readPage)), 0);
		again[count++] = xJcc(e, CC_E, NULL);
	}
	xTest(e, 4, R(RAX), RAX);
	again[count++] = xJcc(e, CC_S, NULL);
	xAluRR(e, X_XOR, 4, R(RDX), RDX);
	xDiv(e, 4, R(RCX));
	xImul(e, 4, RAX, R(RCX));
	xAluRR(e, X_ADD, 4, R(R14), RAX);
	for (int i = 0; i < count; ++i) {
		patchHere(e, again[i]);
	}
	xStoreI(e, 4, M(RBP, JOFF(idleMark)), 0);
	xStore(e, 4, M(RBP, JOFF(idleCycles)), R14);
	xLoad(e, 4, RAX, M(RBP, JOFF(eventRuns)));
	xStore(e, 4, M(RBP, JOFF(idleRuns)), RAX);
	xLoad(e, 4, RAX, M(RBP, JOFF(nextEvent)));
	xStore(e, 4, M(RBP, JOFF(idleNext)), RAX);
}

// An idle loop's head (jitIsIdleHead): once the run has ended since the run loop last looked at it, it
// leaves for the run loop to look again.
static void emitIdleHead(struct Compiler* c) {
	struct Emitter* e = &c->e;
	xLoad(e, 4, RAX, M(RBP, JOFF(eventRuns)));
	xAluRM(e, X_CMP, 4, RAX, M(RBP, JOFF(idleHeadRuns)));
	uint8_t* same = xJcc(e, CC_E, NULL);
	xStoreI(e, 4, M(RBP, JOFF(exitPc)), c->insts[0].address);
	xStoreI(e, 4, M(RBP, JOFF(exitReason)), EXIT_LOOKUP);
	xJmp(e, c->jit->exitRoutine);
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
			xLea(e, 4, R14, M(R14, stub->pending));
		}
		if (!block->careful) {
			// Continues in the careful copy from the same instruction, once there is one.
			struct Link* link = &c.links[c.linkCount];
			memset(link, 0, sizeof(*link));
			c.linkSites[c.linkCount++] = xJmp(e, NULL);
			link->targetKey = blockKey(stub->pc);
			link->careful = true;
			link->index = stub->index;
			link->from = block;
			continue;
		}
		// The run has ended before the instruction, or compiled code has to leave.
		xCall(e, jit->spillRoutine);
		xMovRR(e, 8, RDI, RBP);
		xMovI(e, RSI, (uint32_t) stub->cost);
		xMovI(e, RDX, stub->deferrable);
		xMovI64(e, RCX, (uint64_t) (uintptr_t) block);
		callAbs(e, jitHelperCareful);
		xCall(e, jit->reloadRoutine);
		xAluI(e, X_CMP, 4, R(RAX), CAREFUL_RUN);
		xJcc(e, CC_E, stub->resume);
		xAluI(e, X_CMP, 4, R(RAX), CAREFUL_LEAVE);
		uint8_t* leaveHere = xJcc(e, CC_E, NULL);
		// The exact CPU runs the instruction; compiled code continues after it, here if the copy is still
		// there.
		xCall(e, jit->spillRoutine);
		xMovRR(e, 8, RDI, RBP);
		xMovI(e, RSI, stub->pc);
		callAbs(e, jitHelperStepOne);
		xCall(e, jit->reloadRoutine);
		xAluI(e, X_CMP, 4, R(RAX), -1);
		uint8_t* leave = xJcc(e, CC_E, NULL);
		if (stub->index + 1 < count) {
			const struct Inst* in = &insts[stub->index];
			xAluI(e, X_CMP, 4, R(RAX), (int32_t) blockKey(in->address + 4 * in->words));
			uint8_t* elsewhere = xJcc(e, CC_NE, NULL);
			xMovI64(e, RCX, (uint64_t) (uintptr_t) &block->valid);
			xAluI(e, X_CMP, 1, M(RCX, 0), 0);
			uint8_t* gone = xJcc(e, CC_E, NULL);
			xJmp(e, block->entries[stub->index + 1]);
			patchHere(e, elsewhere);
			patchHere(e, gone);
		}
		xJmp(e, jit->dispatchKey);
		patchHere(e, leave);
		emitExitExact(jit, e);
		// Leaves between instructions, for the run loop.
		patchHere(e, leaveHere);
		xStoreI(e, 4, M(RBP, JOFF(exitPc)), stub->pc);
		xStoreI(e, 4, M(RBP, JOFF(exitReason)), EXIT_LOOKUP);
		xJmp(e, jit->exitRoutine);
	}
	for (int i = 0; i < c.deferredCount; ++i) {
		// The events inside the instruction just done.
		int index = c.deferred[i].index;
		uint32_t next = c.insts[index + 1].address;
		patchHere(e, c.deferred[i].site);
		xCall(e, jit->spillRoutine);
		xMovRR(e, 8, RDI, RBP);
		xMovI64(e, RSI, (uint64_t) (uintptr_t) block);
		callAbs(e, jitHelperDeferred);
		xCall(e, jit->reloadRoutine);
		xTest(e, 4, R(RAX), RAX);
		xJcc(e, CC_E, block->entries[index + 1]);
		xStoreI(e, 4, M(RBP, JOFF(exitPc)), next);
		xStoreI(e, 4, M(RBP, JOFF(exitReason)), EXIT_LOOKUP);
		xJmp(e, jit->exitRoutine);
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
		xMovI64(e, RAX, (uint64_t) (uintptr_t) link);
		xJmp(e, jit->exitLinkRoutine);
	}
	if (e->p > e->end) {
		abandon(&c);
		return false;
	}
	for (int i = 0; i < block->outCount; ++i) {
		patchRel32(block->out[i].site, block->out[i].stub);
	}
	if (!c.careful) {
		jit->codeNext = bodyEnd;
	}
	jitNameBlock(block, bodyEnd, cold, e->p);
	jit->coldNext = e->p;
	return true;
}
