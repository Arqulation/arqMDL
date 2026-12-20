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
//   r15  the PowerPC's state (struct PPC)        rbp  the recompiler's (struct Jit)
//   r14d cycles counted from the run's end (jit->runEnd): negative while instructions may start
//   rbx  the RAM                                  r12  the ROM, less its bus address
//   r13d an update form's address across its access
//   rax rcx rdx rsi rdi r8-r11  scratch; memory routines take the effective address in ecx and a
//   store's value in edx, and return a load's in eax
// The guest's registers, CR and XER stay in the state. (Not yet as arqGBA's: guest registers held in
// host registers, and flags kept in the host's between instructions.)
//
// Compiled code keeps the exact CPU's counts as it does: cycles, instructions (insn), the last
// instruction to write the CR (crInsn, for the branches' and CR instructions' folding), the last
// instruction run (op) and the fetch's page. They are brought up to date where something may look
// at them: before an access that may go to the board, before the exact CPU runs an instruction, and
// when compiled code leaves.

#define OFF(field) ((int32_t) offsetof(struct PPC, field))
#define JOFF(field) ((int32_t) offsetof(struct Jit, field))
#define GPR(n) (OFF(gpr) + 4 * (int32_t) (n))

static void callAbs(struct Emitter* e, const void* fn) {
	xMovI64(e, RAX, (uint64_t) (uintptr_t) fn);
	xCallR(e, RAX);
}

void backendPatchJump(uint8_t* site, const void* target) {
	patchRel32(site, target);
}

// ---- Shared routines

static uint8_t* syncRoutine;
static uint8_t* reloadRoutine;
static uint8_t* cr0Routine;

// The cycle counter into the state's icount and cycles. Clobbers rax and rcx.
static void emitSync(struct Emitter* e) {
	xMovRR(e, 4, RAX, R14);
	xAluRM(e, X_ADD, 4, RAX, M(RBP, JOFF(runEnd)));
	xLoad(e, 4, RCX, M(RBP, JOFF(baseIcount)));
	xAluRR(e, X_SUB, 4, R(RCX), RAX);
	xStore(e, 4, M(R15, OFF(icount)), RCX);
	xLoad(e, 8, RCX, M(RBP, JOFF(baseCycles)));
	xAluRR(e, X_ADD, 8, R(RCX), RAX);
	xStore(e, 8, M(R15, OFF(cycles)), RCX);
	xRet(e);
}

// The cycle counter from the state's icount, after the exact CPU ran. Clobbers rcx.
static void emitReload(struct Emitter* e) {
	xLoad(e, 4, RCX, M(RBP, JOFF(baseIcount)));
	xAluRM(e, X_SUB, 4, RCX, M(R15, OFF(icount)));
	xAluRM(e, X_SUB, 4, RCX, M(RBP, JOFF(runEnd)));
	xMovRR(e, 4, R14, RCX);
	xRet(e);
}

// CR0 from eax: LT, GT or EQ, and XER[SO] (ppc.inc's ppc_cr0). Clobbers rcx and rdx.
static void emitCr0(struct Emitter* e) {
	xMovI(e, RCX, 2);
	xMovI(e, RDX, 4);
	xTest(e, 4, R(RAX), RAX);
	xCmov(e, CC_G, 4, RCX, R(RDX));
	xMovI(e, RDX, 8);
	xCmov(e, CC_L, 4, RCX, R(RDX));
	xLoad(e, 4, RDX, M(R15, OFF(xer)));
	xShiftI(e, X_SHR, 4, R(RDX), 31);
	xAluRR(e, X_OR, 4, R(RCX), RDX);
	xShiftI(e, X_SHL, 4, R(RCX), 28);
	xLoad(e, 4, RDX, M(R15, OFF(cr)));
	xAluI(e, X_AND, 4, R(RDX), 0x0fffffff);
	xAluRR(e, X_OR, 4, R(RDX), RCX);
	xStore(e, 4, M(R15, OFF(cr)), RDX);
	xRet(e);
}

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
	xMovI64(e, RBX, (uint64_t) (uintptr_t) jit->board.ram);
	xMovI64(e, R12, (uint64_t) (uintptr_t) jit->board.rom - jit->board.romBase);
	xStore(e, 8, M(RBP, JOFF(hostStack)), RSP);
	xLoad(e, 4, R14, M(RBP, JOFF(runEnd)));
	xNeg(e, 4, R(R14));
	xJmpR(e, RSI);
}

// The way back out: the cycle counter into the state (unless the exact CPU left it), the host's
// registers back, and the reason returned.
static void emitExit(struct Jit* jit, struct Emitter* e) {
	xLoad(e, 8, RSP, M(RBP, JOFF(hostStack)));
	xAluI(e, X_CMP, 4, M(RBP, JOFF(exitReason)), EXIT_EXACT);
	uint8_t* exact = xJcc(e, CC_E, NULL);
	xCall(e, syncRoutine);
	patchHere(e, exact);
	xLoad(e, 4, RAX, M(RBP, JOFF(exitReason)));
	xAluI(e, X_ADD, 8, R(RSP), 8);
	xPop(e, R15);
	xPop(e, R14);
	xPop(e, R13);
	xPop(e, R12);
	xPop(e, RBP);
	xPop(e, RBX);
	xRet(e);
	(void) jit;
}

static void emitExitExact(struct Jit* jit, struct Emitter* e) {
	xStoreI(e, 4, M(RBP, JOFF(exitReason)), EXIT_EXACT);
	xJmp(e, jit->exitRoutine);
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
	xAluI(e, X_AND, 4, R(RAX), ~3);
	xStore(e, 4, M(RBP, JOFF(exitPc)), RAX);
	xStoreI(e, 4, M(RBP, JOFF(exitReason)), EXIT_LOOKUP);
	xJmp(e, jit->exitRoutine);
}

// A load or store of a byte, halfword, word or doubleword at the effective address in ecx (ppc.inc's
// ppc_read32 and the rest; a doubleword's value in rax or rdx). Untranslated, or through a data BAT translation the slow path kept, an aligned
// access to the RAM or (a load) the ROM is made here, and one to a device through jitDeviceAccess;
// anything else, and a store to a word compiled code was made from, goes through the exact CPU's
// access (jitSlowAccess).
static uint8_t* emitMemRoutine(struct Jit* jit, struct Emitter* e, int kind) {
	uint8_t* start = e->p;
	bool const store = kind >= MEM_STORE32;
	int const size = accessSize(kind);
	xLoad(e, 4, RAX, M(R15, OFF(msr)));
	xTestI(e, 4, R(RAX), PPC_MSR_DR | PPC_MSR_LE);
	uint8_t* xlate = xJcc(e, CC_NE, NULL);
	xMovRR(e, 4, RAX, RCX);
	uint8_t* havePa = e->p;
	uint8_t* misaligned = NULL;
	if (size > 1) {
		xTestI(e, 4, R(RCX), (uint32_t) size - 1);
		misaligned = xJcc(e, CC_NE, NULL);
	}
	xAluI(e, X_CMP, 4, R(RAX), (int32_t) jit->board.ramSize);
	uint8_t* notRam = xJcc(e, CC_AE, NULL);
	uint8_t* codeHere = NULL;
	if (store) {
		// a word compiled code was made from (its code map's; a doubleword's two)
		xLoad(e, 8, R8, M(RBP, JOFF(codeMap)));
		xMovRR(e, 4, R9, RAX);
		xShiftI(e, X_SHR, 4, R(R9), 2);
		xAluI(e, X_CMP, kind == MEM_STORE64 ? 2 : 1, MI(R8, R9, 1, 0), 0);
		codeHere = xJcc(e, CC_NE, NULL);
	}
	switch (kind) {
	case MEM_LOAD32:
		xLoad(e, 4, RAX, MI(RBX, RAX, 1, 0));
		xBswap(e, 4, RAX);
		break;
	case MEM_LOAD16:
	case MEM_LOADS16:
		xMovzx(e, RAX, 2, MI(RBX, RAX, 1, 0));
		xBswap(e, 4, RAX);
		xShiftI(e, kind == MEM_LOADS16 ? X_SAR : X_SHR, 4, R(RAX), 16);
		break;
	case MEM_LOAD8:
		xMovzx(e, RAX, 1, MI(RBX, RAX, 1, 0));
		break;
	case MEM_LOAD64:
		xLoad(e, 8, RAX, MI(RBX, RAX, 1, 0));
		xBswap(e, 8, RAX);
		break;
	case MEM_STORE64:
		xBswap(e, 8, RDX);
		xStore(e, 8, MI(RBX, RAX, 1, 0), RDX);
		break;
	case MEM_STORE32:
		xBswap(e, 4, RDX);
		xStore(e, 4, MI(RBX, RAX, 1, 0), RDX);
		break;
	case MEM_STORE16:
		xBswap(e, 4, RDX);
		xShiftI(e, X_SHR, 4, R(RDX), 16);
		xStore(e, 2, MI(RBX, RAX, 1, 0), RDX);
		break;
	default:
		xStore(e, 1, MI(RBX, RAX, 1, 0), RDX);
		break;
	}
	xRet(e);
	uint8_t* notRom = NULL;
	if (!store) {
		patchHere(e, notRam);
		xAluI(e, X_CMP, 4, R(RAX), (int32_t) jit->board.romBase);
		notRom = xJcc(e, CC_B, NULL);
		switch (kind) {
		case MEM_LOAD32:
			xLoad(e, 4, RAX, MI(R12, RAX, 1, 0));
			xBswap(e, 4, RAX);
			break;
		case MEM_LOAD64:
			xLoad(e, 8, RAX, MI(R12, RAX, 1, 0));
			xBswap(e, 8, RAX);
			break;
		case MEM_LOAD16:
		case MEM_LOADS16:
			xMovzx(e, RAX, 2, MI(R12, RAX, 1, 0));
			xBswap(e, 4, RAX);
			xShiftI(e, kind == MEM_LOADS16 ? X_SAR : X_SHR, 4, R(RAX), 16);
			break;
		default:
			xMovzx(e, RAX, 1, MI(R12, RAX, 1, 0));
			break;
		}
		xRet(e);
	}
	// Translated: little-endian mode goes to the exact CPU; otherwise the kept translation of the
	// address's 128 KB, tagged with MSR[PR].
	patchHere(e, xlate);
	xTestI(e, 4, R(RAX), PPC_MSR_LE);
	uint8_t* le = xJcc(e, CC_NE, NULL);
	xMovRR(e, 4, R8, RAX);
	xShiftI(e, X_SHR, 4, R(R8), 13);
	xAluI(e, X_AND, 4, R(R8), 2);
	xAluI(e, X_OR, 4, R(R8), 1);
	xMovRR(e, 4, R9, RCX);
	xAluI(e, X_AND, 4, R(R9), (int32_t) 0xfffe0000);
	xAluRR(e, X_OR, 4, R(R9), R8);
	xMovRR(e, 4, R10, RCX);
	xShiftI(e, X_SHR, 4, R(R10), 17);
	xAluI(e, X_AND, 4, R(R10), DATA_XLATE_SIZE - 1);
	int32_t const table = store ? JOFF(storeXlate) : JOFF(loadXlate);
	xAluRM(e, X_CMP, 4, R9, MI(RBP, R10, 8, table));
	uint8_t* noBat = xJcc(e, CC_NE, NULL);
	xMovRR(e, 4, RAX, RCX);
	xAluRM(e, X_ADD, 4, RAX, MI(RBP, R10, 8, table + 4));
	xJmp(e, havePa);
	// Or the kept TLB translation of its 4 KB page, the TLB's order of use set as a hit sets it.
	patchHere(e, noBat);
	int32_t const tlbTable = store ? JOFF(storeTlb) : JOFF(loadTlb);
	xMovRR(e, 4, R9, RCX);
	xAluI(e, X_AND, 4, R(R9), (int32_t) 0xfffff000);
	xAluRR(e, X_OR, 4, R(R9), R8);
	xMovRR(e, 4, R10, RCX);
	xShiftI(e, X_SHR, 4, R(R10), 12);
	xAluI(e, X_AND, 4, R(R10), DATA_XLATE_SIZE - 1);
	xShiftI(e, X_SHL, 4, R(R10), 4);
	xAluRM(e, X_CMP, 4, R9, MI(RBP, R10, 1, tlbTable));
	uint8_t* noXlate = xJcc(e, CC_NE, NULL);
	xLoad(e, 4, R9, MI(RBP, R10, 1, tlbTable + 8));
	xLoad(e, 4, R11, MI(RBP, R10, 1, tlbTable + 12));
	xStore(e, 1, MI(R15, R9, 1, 0), R11);
	xMovRR(e, 4, RAX, RCX);
	xAluRM(e, X_ADD, 4, RAX, MI(RBP, R10, 1, tlbTable + 4));
	xJmp(e, havePa);
	// A device (the physical address in eax, neither RAM nor, for a load, ROM): the counts into the
	// state, and the board's bus (jitDeviceAccess), the translation already made.
	patchHere(e, notRom ? notRom : notRam);
	xPush(e, RCX);
	xPush(e, RDX);
	xPush(e, RAX);
	xCall(e, syncRoutine);
	xLoad(e, 4, RDX, M(RSP, 0));
	xLoad(e, 8, RCX, M(RSP, 8));
	xMovRR(e, 8, RDI, RBP);
	xMovI(e, RSI, (uint32_t) kind);
	callAbs(e, jitDeviceAccess);
	xAluI(e, X_ADD, 8, R(RSP), 8);
	xPop(e, RDX);
	xPop(e, RCX);
	xCall(e, reloadRoutine);
	xRet(e);
	// The slow path: the counts into the state, and the exact CPU's access.
	patchHere(e, le);
	patchHere(e, noXlate);
	if (misaligned) {
		patchHere(e, misaligned);
	}
	if (codeHere) {
		patchHere(e, codeHere);
	}
	xPush(e, RCX);
	xPush(e, RDX);
	xCall(e, syncRoutine);
	// The sync clobbered rcx: the value and the address back from the stack.
	xLoad(e, 8, RCX, M(RSP, 0));
	xLoad(e, 4, RDX, M(RSP, 8));
	xMovRR(e, 8, RDI, RBP);
	xMovI(e, RSI, (uint32_t) kind);
	xAluI(e, X_SUB, 8, R(RSP), 8);
	callAbs(e, jitSlowAccess);
	xAluI(e, X_ADD, 8, R(RSP), 8);
	xPop(e, RDX);
	xPop(e, RCX);
	xAluI(e, X_CMP, 1, M(RBP, JOFF(accessFault)), 0);
	xJcc(e, CC_NE, jit->exitExactRoutine);
	xCall(e, reloadRoutine);
	xRet(e);
	return start;
}

bool backendInit(struct Jit* jit) {
	struct Emitter em = { jit->code, jit->code, jit->codeEnd };
	struct Emitter* e = &em;
	// Each routine named in a perf map (ARQMDL_PPC_JIT_PERFMAP) as it is made.
	uint8_t* named = e->p;
#define NAMED(name) (jitNameCode(named, e->p, name), named = e->p)
	syncRoutine = e->p;
	emitSync(e);
	NAMED("ppc_jit_sync");
	reloadRoutine = e->p;
	emitReload(e);
	NAMED("ppc_jit_reload");
	cr0Routine = e->p;
	emitCr0(e);
	NAMED("ppc_jit_cr0");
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
	if (e->p > e->end) {
		return false;
	}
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
};

struct Ctx {
	struct Jit* jit;
	struct Emitter e;
	struct Block* block;
	const struct Inst* insts;
	int count;
	// Cycles and instructions counted but not yet in r14 and the state; the instructions since the
	// state's insn was last brought up to date (idx), and the one among them that last wrote the CR.
	int pendCost;
	int pendInsn;
	int idx;
	int crIdx;
	bool crDirty;
	struct Stub stubs[MAX_STUBS];
	int stubCount;
};

static void emitCrInsn(struct Emitter* e, int back) {
	xLoad(e, 4, RAX, M(R15, OFF(insn)));
	if (back) {
		xAluI(e, X_SUB, 4, R(RAX), back);
	}
	xStore(e, 4, M(R15, OFF(crInsn)), RAX);
}

// Brings the state's counts up to date to the instruction about to start.
static void syncState(struct Ctx* c) {
	struct Emitter* e = &c->e;
	if (c->pendCost) {
		xAluI(e, X_ADD, 4, R(R14), c->pendCost);
	}
	if (c->pendInsn) {
		xAluI(e, X_ADD, 4, M(R15, OFF(insn)), c->pendInsn);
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
}

// An instruction compiled code leaves to the exact CPU in some cases: an exit before it when the
// condition code holds, after which the exact CPU runs it and compiled code goes on.
static void stepIf(struct Ctx* c, int cc, const struct Inst* in) {
	addStub(c, xJcc(&c->e, cc, NULL), in->address, false, 0);
	c->stubs[c->stubCount - 1].step = true;
}

// The cycles the instructions from index s up to (not including) index t cost at most.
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
	if (s) {
		xLea(e, 4, RAX, M(R14, s));
		xTest(e, 4, R(RAX), RAX);
	} else {
		xTest(e, 4, R(R14), R14);
	}
	uint8_t* site = xJcc(e, CC_NS, NULL);
	addStub(c, site, c->insts[from].address, false, 0);
}

// A fold instruction's cycle: 1 unless the instruction before it wrote the CR. Returns the cycles to
// count, or -1 when that was added at run time (the instruction before is another block's, or the exact
// CPU's).
static int foldCost(struct Ctx* c, int i) {
	const struct Inst* in = &c->insts[i];
	if (in->kind == I_BC && in->selfTarget) {
		return 1;
	}
	if (i > 0 && c->insts[i - 1].kind != I_EXECUTE) {
		return c->insts[i - 1].crWrite ? 1 : 0;
	}
	struct Emitter* e = &c->e;
	xLoad(e, 4, RAX, M(R15, OFF(insn)));
	xAluI(e, X_SUB, 4, R(RAX), 1);
	xAluRR(e, X_XOR, 4, R(RCX), RCX);
	xAluRM(e, X_CMP, 4, RAX, M(R15, OFF(crInsn)));
	xSetcc(e, CC_E, R(RCX));
	xAluRR(e, X_ADD, 4, R(R14), RCX);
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

static void loadGpr(struct Emitter* e, int reg, int n) {
	xLoad(e, 4, reg, M(R15, GPR(n)));
}

static void storeGpr(struct Emitter* e, int n, int reg) {
	xStore(e, 4, M(R15, GPR(n)), reg);
}

// XER[CA] from the host's carry flag (or its complement).
static void setCa(struct Emitter* e, int cc) {
	xSetcc(e, cc, R(RCX));
	xMovzx(e, RCX, 1, R(RCX));
	xShiftI(e, X_SHL, 4, R(RCX), 29);
	xLoad(e, 4, RDX, M(R15, OFF(xer)));
	xAluI(e, X_AND, 4, R(RDX), (int32_t) ~PPC_XER_CA);
	xAluRR(e, X_OR, 4, R(RDX), RCX);
	xStore(e, 4, M(R15, OFF(xer)), RDX);
}

static void caToCarry(struct Emitter* e) {
	xBtI(e, 4, M(R15, OFF(xer)), 29);
}

static void emitAlu(struct Ctx* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	int dst = in->rd;
	switch (in->op) {
	case ALU_ADDI:
	case ALU_ADDIS:
		if (in->ra) {
			loadGpr(e, RAX, in->ra);
			xAluI(e, X_ADD, 4, R(RAX), (int32_t) in->imm);
		} else {
			xMovI(e, RAX, in->imm);
		}
		break;
	case ALU_ORI: case ALU_ORIS: case ALU_XORI: case ALU_XORIS: case ALU_ANDI: case ALU_ANDIS:
		loadGpr(e, RAX, in->rd);
		xAluI(e, in->op == ALU_ORI || in->op == ALU_ORIS ? X_OR : in->op == ALU_XORI || in->op == ALU_XORIS ? X_XOR : X_AND,
			4, R(RAX), (int32_t) in->imm);
		dst = in->ra;
		break;
	case ALU_MULLI:
		loadGpr(e, RAX, in->ra);
		xMovI(e, RCX, in->imm);
		xImul(e, 4, RAX, R(RCX));
		break;
	case ALU_SUBFIC:
		xMovI(e, RAX, in->imm);
		xAluRM(e, X_SUB, 4, RAX, M(R15, GPR(in->ra)));
		setCa(e, CC_AE);
		break;
	case ALU_ADDIC:
		loadGpr(e, RAX, in->ra);
		xAluI(e, X_ADD, 4, R(RAX), (int32_t) in->imm);
		setCa(e, CC_B);
		break;
	case ALU_ADD:
		loadGpr(e, RAX, in->ra);
		xAluRM(e, X_ADD, 4, RAX, M(R15, GPR(in->rb)));
		break;
	case ALU_SUBF:
		loadGpr(e, RAX, in->rb);
		xAluRM(e, X_SUB, 4, RAX, M(R15, GPR(in->ra)));
		break;
	case ALU_NEG:
		loadGpr(e, RAX, in->ra);
		xNeg(e, 4, R(RAX));
		break;
	case ALU_ADDC:
		loadGpr(e, RAX, in->ra);
		xAluRM(e, X_ADD, 4, RAX, M(R15, GPR(in->rb)));
		setCa(e, CC_B);
		break;
	case ALU_SUBFC:
		loadGpr(e, RAX, in->rb);
		xAluRM(e, X_SUB, 4, RAX, M(R15, GPR(in->ra)));
		setCa(e, CC_AE);
		break;
	case ALU_ADDE:
	case ALU_ADDZE:
	case ALU_ADDME:
	case ALU_SUBFE:
	case ALU_SUBFZE:
	case ALU_SUBFME: {
		bool const sub = in->op == ALU_SUBFE || in->op == ALU_SUBFZE || in->op == ALU_SUBFME;
		loadGpr(e, RAX, in->ra);
		if (sub) {
			xNot(e, 4, R(RAX));
		}
		caToCarry(e);
		if (in->op == ALU_ADDE || in->op == ALU_SUBFE) {
			xAluRM(e, X_ADC, 4, RAX, M(R15, GPR(in->rb)));
		} else {
			xAluI(e, X_ADC, 4, R(RAX), in->op == ALU_ADDME || in->op == ALU_SUBFME ? -1 : 0);
		}
		setCa(e, CC_B);
		break;
	}
	case ALU_MULLW:
		loadGpr(e, RAX, in->ra);
		xImul(e, 4, RAX, M(R15, GPR(in->rb)));
		break;
	case ALU_MULHW:
	case ALU_MULHWU:
		loadGpr(e, RAX, in->ra);
		xMulWide(e, 4, M(R15, GPR(in->rb)), in->op == ALU_MULHW);
		xMovRR(e, 4, RAX, RDX);
		break;
	case ALU_AND: case ALU_ANDC: case ALU_OR: case ALU_ORC: case ALU_XOR: case ALU_NOR: case ALU_NAND: case ALU_EQV:
		loadGpr(e, RAX, in->rd);
		loadGpr(e, RCX, in->rb);
		if (in->op == ALU_ANDC || in->op == ALU_ORC) {
			xNot(e, 4, R(RCX));
		}
		xAluRR(e, in->op == ALU_AND || in->op == ALU_ANDC || in->op == ALU_NAND ? X_AND
			: in->op == ALU_XOR || in->op == ALU_EQV ? X_XOR : X_OR, 4, R(RAX), RCX);
		if (in->op == ALU_NOR || in->op == ALU_NAND || in->op == ALU_EQV) {
			xNot(e, 4, R(RAX));
		}
		dst = in->ra;
		break;
	case ALU_SLW:
	case ALU_SRW:
		loadGpr(e, RAX, in->rd);
		loadGpr(e, RCX, in->rb);
		xShiftCl(e, in->op == ALU_SLW ? X_SHL : X_SHR, 4, R(RAX));
		xAluRR(e, X_XOR, 4, R(RDX), RDX);
		xTestI(e, 4, R(RCX), 0x20);
		xCmov(e, CC_NE, 4, RAX, R(RDX));
		dst = in->ra;
		break;
	case ALU_SRAWI: {
		unsigned const n = in->rb;
		loadGpr(e, RAX, in->rd);
		xMovRR(e, 4, RCX, RAX);
		if (n) {
			xShiftI(e, X_SAR, 4, R(RAX), (int) n);
			// CA: negative, and a 1 shifted out
			xMovRR(e, 4, RDX, RCX);
			xShiftI(e, X_SHR, 4, R(RDX), 31);
			xTestI(e, 4, R(RCX), (1u << n) - 1);
			xMovIKeepFlags(e, RCX, 0);
			xCmov(e, CC_NE, 4, RCX, R(RDX));
		} else {
			xMovI(e, RCX, 0);
		}
		xShiftI(e, X_SHL, 4, R(RCX), 29);
		xLoad(e, 4, RDX, M(R15, OFF(xer)));
		xAluI(e, X_AND, 4, R(RDX), (int32_t) ~PPC_XER_CA);
		xAluRR(e, X_OR, 4, R(RDX), RCX);
		xStore(e, 4, M(R15, OFF(xer)), RDX);
		dst = in->ra;
		break;
	}
	case ALU_CNTLZW:
		loadGpr(e, RAX, in->rd);
		xMovI(e, RDX, 0xffffffffu);
		xBsr(e, 4, RAX, R(RAX));
		xCmov(e, CC_E, 4, RAX, R(RDX));
		xMovI(e, RCX, 31);
		xAluRR(e, X_SUB, 4, R(RCX), RAX);
		xMovRR(e, 4, RAX, RCX);
		dst = in->ra;
		break;
	case ALU_EXTSB:
	case ALU_EXTSH:
		xMovsx(e, RAX, in->op == ALU_EXTSB ? 1 : 2, M(R15, GPR(in->rd)));
		dst = in->ra;
		break;
	case ALU_RLWINM:
	case ALU_RLWNM:
	case ALU_RLWIMI:
		loadGpr(e, RAX, in->rd);
		if (in->op == ALU_RLWNM) {
			loadGpr(e, RCX, in->rb);
			xShiftCl(e, X_ROL, 4, R(RAX));
		} else if (in->rb) {
			xShiftI(e, X_ROL, 4, R(RAX), in->rb);
		}
		xAluI(e, X_AND, 4, R(RAX), (int32_t) in->mask);
		if (in->op == ALU_RLWIMI) {
			loadGpr(e, RDX, in->ra);
			xAluI(e, X_AND, 4, R(RDX), (int32_t) ~in->mask);
			xAluRR(e, X_OR, 4, R(RAX), RDX);
		}
		dst = in->ra;
		break;
	}
	storeGpr(e, dst, RAX);
	if (in->rc) {
		xCall(e, cr0Routine);
	}
}

static void emitCmp(struct Ctx* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	loadGpr(e, RAX, in->ra);
	if (in->immCmp) {
		xAluI(e, X_CMP, 4, R(RAX), (int32_t) in->imm);
	} else {
		xAluRM(e, X_CMP, 4, RAX, M(R15, GPR(in->rb)));
	}
	xMovI(e, RCX, 2);
	xMovI(e, RDX, 4);
	xCmov(e, in->signedCmp ? CC_G : CC_A, 4, RCX, R(RDX));
	xMovI(e, RDX, 8);
	xCmov(e, in->signedCmp ? CC_L : CC_B, 4, RCX, R(RDX));
	xLoad(e, 4, RDX, M(R15, OFF(xer)));
	xShiftI(e, X_SHR, 4, R(RDX), 31);
	xAluRR(e, X_OR, 4, R(RCX), RDX);
	int const shift = 28 - 4 * in->crf;
	if (shift) {
		xShiftI(e, X_SHL, 4, R(RCX), shift);
	}
	xLoad(e, 4, RDX, M(R15, OFF(cr)));
	xAluI(e, X_AND, 4, R(RDX), (int32_t) ~(0xfu << shift));
	xAluRR(e, X_OR, 4, R(RDX), RCX);
	xStore(e, 4, M(R15, OFF(cr)), RDX);
}

static void emitCr(struct Ctx* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	if (!in->op) {
		// mcrf
		int const from = 28 - 4 * (in->ra >> 2), to = 28 - 4 * (in->rd >> 2);
		xLoad(e, 4, RAX, M(R15, OFF(cr)));
		if (from) {
			xShiftI(e, X_SHR, 4, R(RAX), from);
		}
		xAluI(e, X_AND, 4, R(RAX), 15);
		if (to) {
			xShiftI(e, X_SHL, 4, R(RAX), to);
		}
		xLoad(e, 4, RDX, M(R15, OFF(cr)));
		xAluI(e, X_AND, 4, R(RDX), (int32_t) ~(0xfu << to));
		xAluRR(e, X_OR, 4, R(RDX), RAX);
		xStore(e, 4, M(R15, OFF(cr)), RDX);
		return;
	}
	xLoad(e, 4, RAX, M(R15, OFF(cr)));
	xMovRR(e, 4, RCX, RAX);
	if (31 - in->ra) {
		xShiftI(e, X_SHR, 4, R(RAX), 31 - in->ra);
	}
	if (31 - in->rb) {
		xShiftI(e, X_SHR, 4, R(RCX), 31 - in->rb);
	}
	xAluI(e, X_AND, 4, R(RAX), 1);
	xAluI(e, X_AND, 4, R(RCX), 1);
	switch (in->op) {
	case 1: xAluRR(e, X_OR, 4, R(RAX), RCX); xAluI(e, X_XOR, 4, R(RAX), 1); break;     // crnor
	case 4: xAluI(e, X_XOR, 4, R(RCX), 1); xAluRR(e, X_AND, 4, R(RAX), RCX); break;   // crandc
	case 6: xAluRR(e, X_XOR, 4, R(RAX), RCX); break;                                  // crxor
	case 7: xAluRR(e, X_AND, 4, R(RAX), RCX); xAluI(e, X_XOR, 4, R(RAX), 1); break;   // crnand
	case 8: xAluRR(e, X_AND, 4, R(RAX), RCX); break;                                  // crand
	case 9: xAluRR(e, X_XOR, 4, R(RAX), RCX); xAluI(e, X_XOR, 4, R(RAX), 1); break;   // creqv
	case 13: xAluI(e, X_XOR, 4, R(RCX), 1); xAluRR(e, X_OR, 4, R(RAX), RCX); break;    // crorc
	default: xAluRR(e, X_OR, 4, R(RAX), RCX); break;                                    // cror
	}
	if (31 - in->rd) {
		xShiftI(e, X_SHL, 4, R(RAX), 31 - in->rd);
	}
	xLoad(e, 4, RDX, M(R15, OFF(cr)));
	xAluI(e, X_AND, 4, R(RDX), (int32_t) ~(0x80000000u >> in->rd));
	xAluRR(e, X_OR, 4, R(RDX), RAX);
	xStore(e, 4, M(R15, OFF(cr)), RDX);
}

static void emitSpr(struct Ctx* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	switch (in->op) {
	case SPR_MFLR: xLoad(e, 4, RAX, M(R15, OFF(lr))); storeGpr(e, in->rd, RAX); break;
	case SPR_MFCTR: xLoad(e, 4, RAX, M(R15, OFF(ctr))); storeGpr(e, in->rd, RAX); break;
	case SPR_MFXER: xLoad(e, 4, RAX, M(R15, OFF(xer))); storeGpr(e, in->rd, RAX); break;
	case SPR_MFCR: xLoad(e, 4, RAX, M(R15, OFF(cr))); storeGpr(e, in->rd, RAX); break;
	case SPR_MTLR: loadGpr(e, RAX, in->rd); xStore(e, 4, M(R15, OFF(lr)), RAX); break;
	case SPR_MTCTR: loadGpr(e, RAX, in->rd); xStore(e, 4, M(R15, OFF(ctr)), RAX); break;
	case SPR_MTXER:
		loadGpr(e, RAX, in->rd);
		xAluI(e, X_AND, 4, R(RAX), (int32_t) 0xe000007f);
		xStore(e, 4, M(R15, OFF(xer)), RAX);
		break;
	case SPR_MTCRF:
		loadGpr(e, RAX, in->rd);
		xAluI(e, X_AND, 4, R(RAX), (int32_t) in->crm);
		xLoad(e, 4, RDX, M(R15, OFF(cr)));
		xAluI(e, X_AND, 4, R(RDX), (int32_t) ~in->crm);
		xAluRR(e, X_OR, 4, R(RDX), RAX);
		xStore(e, 4, M(R15, OFF(cr)), RDX);
		break;
	default:
		// The privileged ones: the exact CPU's where MSR[PR] is set (it takes the exception).
		xLoad(e, 4, RAX, M(R15, OFF(msr)));
		xTestI(e, 4, R(RAX), PPC_MSR_PR);
		stepIf(c, CC_NE, in);
		if (in->op == SPR_MFMSR) {
			storeGpr(e, in->rd, RAX);
		} else if (in->op == SPR_MFSPR) {
			xLoad(e, 4, RAX, M(R15, sprOffset(in->imm)));
			storeGpr(e, in->rd, RAX);
		} else {
			loadGpr(e, RAX, in->rd);
			xStore(e, 4, M(R15, sprOffset(in->imm)), RAX);
		}
		break;
	}
}

// mftb and mfspr of DEC (I_TIME): ppc.inc's ppc_tb and ppc_dec at this instruction's cycle, which
// comes before the decrementer's next underflow (decZero - cycles > 0).
static void emitTime(struct Ctx* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	if (in->op == 2) {
		xLoad(e, 4, RAX, M(R15, OFF(msr)));
		xTestI(e, 4, R(RAX), PPC_MSR_PR);
		stepIf(c, CC_NE, in);
	}
	if (c->pendCost) {
		xLea(e, 4, RAX, M(R14, c->pendCost));
		xAluRM(e, X_ADD, 4, RAX, M(RBP, JOFF(runEnd)));
	} else {
		xMovRR(e, 4, RAX, R14);
		xAluRM(e, X_ADD, 4, RAX, M(RBP, JOFF(runEnd)));
	}
	xAluRM(e, X_ADD, 8, RAX, M(RBP, JOFF(baseCycles)));
	xLoad(e, 4, RCX, M(R15, OFF(tbDivider)));
	if (in->op == 2) {
		// ceil((decZero - cycles) / divider) - 1
		xLoad(e, 8, RDX, M(R15, OFF(decZero)));
		xAluRR(e, X_SUB, 8, R(RDX), RAX);
		xLea(e, 8, RAX, MI(RDX, RCX, 1, -1));
		xMovI(e, RDX, 0);
		xDiv(e, 8, R(RCX));
		xAluI(e, X_SUB, 4, R(RAX), 1);
	} else {
		xAluRM(e, X_SUB, 8, RAX, M(R15, OFF(tbCycles)));
		xMovI(e, RDX, 0);
		xDiv(e, 8, R(RCX));
		xAluRM(e, X_ADD, 8, RAX, M(R15, OFF(tbBase)));
		if (in->op == 1) {
			xShiftI(e, X_SHR, 8, R(RAX), 32);
		}
	}
	storeGpr(e, in->rd, RAX);
}

// tw and twi: the exact CPU's where the trap's condition holds (TO's bits: less, greater, equal, less
// and greater unsigned), else nothing.
static void emitTrap(struct Ctx* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	unsigned const to = in->rd;
	if (!to) {
		return;
	}
	static const int regs[5] = { RCX, RDX, RSI, RDI, R8 };
	static const int conds[5] = { CC_L, CC_G, CC_E, CC_B, CC_A };
	for (int k = 0; k < 5; ++k) {
		xMovI(e, regs[k], 0);
	}
	loadGpr(e, RAX, in->ra);
	if (in->opcode >> 26 == 3) {
		xAluI(e, X_CMP, 4, R(RAX), (int32_t) in->imm);
	} else {
		loadGpr(e, R9, in->rb);
		xAluRR(e, X_CMP, 4, R(RAX), R9);
	}
	for (int k = 0; k < 5; ++k) {
		if (to & (16 >> k)) {
			xSetcc(e, conds[k], R(regs[k]));
		}
	}
	for (int k = 1; k < 5; ++k) {
		xAluRR(e, X_OR, 4, R(RCX), regs[k]);
	}
	xTest(e, 4, R(RCX), RCX);
	stepIf(c, CC_NE, in);
}

static int memKind(const struct Inst* in) {
	if (in->load) {
		return in->size == 4 ? MEM_LOAD32 : in->size == 1 ? MEM_LOAD8 : in->signExtend ? MEM_LOADS16 : MEM_LOAD16;
	}
	return in->size == 4 ? MEM_STORE32 : in->size == 2 ? MEM_STORE16 : MEM_STORE8;
}

// The effective address into ecx: rA (or 0 where it is r0, but for the update forms) plus d or rB.
static void emitEa(struct Ctx* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	if (in->ra || in->update) {
		loadGpr(e, RCX, in->ra);
		if (in->indexed) {
			xAluRM(e, X_ADD, 4, RCX, M(R15, GPR(in->rb)));
		} else if (in->imm) {
			xAluI(e, X_ADD, 4, R(RCX), (int32_t) in->imm);
		}
	} else if (in->indexed) {
		loadGpr(e, RCX, in->rb);
	} else {
		xMovI(e, RCX, in->imm);
	}
}

static void emitMem(struct Ctx* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	syncState(c);
	xStoreI(e, 4, M(R15, OFF(pc)), in->address);
	xStoreI(e, 4, M(R15, OFF(op)), in->opcode);
	emitEa(c, in);
	if (in->update) {
		xMovRR(e, 4, R13, RCX);
	}
	if (!in->load) {
		loadGpr(e, RDX, in->rd);
		if (in->reverse) {
			xBswap(e, 4, RDX);
			if (in->size == 2) {
				xShiftI(e, X_SHR, 4, R(RDX), 16);
			}
		}
	}
	xCall(e, c->jit->memRoutines[memKind(in)]);
	if (in->load) {
		if (in->reverse) {
			xBswap(e, 4, RAX);
			if (in->size == 2) {
				xShiftI(e, X_SHR, 4, R(RAX), 16);
			}
		}
		storeGpr(e, in->rd, RAX);
	}
	if (in->update) {
		storeGpr(e, in->ra, R13);
	}
}

// lmw and stmw: the address in r13 across the accesses, each a word's through the memory routines
// (one that takes an exception leaves for the exact CPU, the registers before it done, as the exact
// CPU leaves them).
static void emitMulti(struct Ctx* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	syncState(c);
	xStoreI(e, 4, M(R15, OFF(pc)), in->address);
	xStoreI(e, 4, M(R15, OFF(op)), in->opcode);
	emitEa(c, in);
	xTestI(e, 4, R(RCX), 3);
	stepIf(c, CC_NE, in);
	xLoad(e, 4, RAX, M(R15, OFF(msr)));
	xTestI(e, 4, R(RAX), PPC_MSR_LE);
	stepIf(c, CC_NE, in);
	xMovRR(e, 4, R13, RCX);
	for (int r = in->rd; r < 32; ++r) {
		if (r > in->rd) {
			xLea(e, 4, RCX, M(R13, 4 * (r - in->rd)));
		}
		if (in->load) {
			xCall(e, c->jit->memRoutines[MEM_LOAD32]);
			storeGpr(e, r, RAX);
		} else {
			loadGpr(e, RDX, r);
			xCall(e, c->jit->memRoutines[MEM_STORE32]);
		}
	}
}

#define FPR(n) (OFF(fpr) + 8 * (n))

// Floating-point loads and stores (ppcfpu.inc's ppc_fpLoadStoreEa), with the exact CPU running the
// cases this leaves out: MSR[FP] clear, a misaligned address (or a double's not on 8 bytes), and
// stfs of a value that would denormalize.
static void emitFMem(struct Ctx* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	xTestI(e, 4, M(R15, OFF(msr)), PPC_MSR_FP);
	stepIf(c, CC_E, in);
	emitEa(c, in);
	xTestI(e, 4, R(RCX), in->size == 8 ? 7 : 3);
	stepIf(c, CC_NE, in);
	if (!in->load) {
		if (in->single) {
			// stfs: exponents above 896, and zeros, convert by taking bits; the rest denormalize.
			xLoad(e, 8, RDX, M(R15, FPR(in->rd)));
			xMovRR(e, 8, RAX, RDX);
			xShiftI(e, X_SHR, 8, R(RAX), 52);
			xAluI(e, X_AND, 4, R(RAX), 0x7ff);
			xAluI(e, X_CMP, 4, R(RAX), 896);
			uint8_t* normal = xJcc(e, CC_A, NULL);
			xMovRR(e, 8, RAX, RDX);
			xAluRR(e, X_ADD, 8, R(RAX), RAX);
			stepIf(c, CC_NE, in);
			patchHere(e, normal);
			xMovRR(e, 8, RAX, RDX);
			xShiftI(e, X_SHR, 8, R(RAX), 32);
			xAluI(e, X_AND, 4, R(RAX), (int32_t) 0xc0000000);
			xShiftI(e, X_SHR, 8, R(RDX), 29);
			xAluI(e, X_AND, 4, R(RDX), 0x3fffffff);
			xAluRR(e, X_OR, 4, R(RDX), RAX);
		} else {
			xLoad(e, in->size, RDX, M(R15, FPR(in->rd)));
		}
	}
	syncState(c);
	xStoreI(e, 4, M(R15, OFF(pc)), in->address);
	xStoreI(e, 4, M(R15, OFF(op)), in->opcode);
	if (in->update) {
		xMovRR(e, 4, R13, RCX);
	}
	int const kind = in->load ? (in->size == 8 ? MEM_LOAD64 : MEM_LOAD32) : (in->size == 8 ? MEM_STORE64 : MEM_STORE32);
	xCall(e, c->jit->memRoutines[kind]);
	if (in->load) {
		if (in->single) {
			// lfs: a NaN or infinity by taking bits (not quieted), the rest as the host converts.
			xMovRR(e, 4, RDX, RAX);
			xAluI(e, X_AND, 4, R(RDX), 0x7f800000);
			xAluI(e, X_CMP, 4, R(RDX), 0x7f800000);
			uint8_t* finite = xJcc(e, CC_NE, NULL);
			xMovRR(e, 4, RDX, RAX);
			xAluI(e, X_AND, 4, R(RDX), (int32_t) 0x80000000);
			xShiftI(e, X_SHL, 8, R(RDX), 32);
			xAluI(e, X_AND, 4, R(RAX), 0x7fffff);
			xShiftI(e, X_SHL, 8, R(RAX), 29);
			xAluRR(e, X_OR, 8, R(RAX), RDX);
			xMovI64(e, RDX, UINT64_C(0x7ff0000000000000));
			xAluRR(e, X_OR, 8, R(RAX), RDX);
			uint8_t* done = xJmp(e, NULL);
			patchHere(e, finite);
			xMovToXmm(e, 4, 0, RAX);
			xCvtss2sd(e, 0, 0);
			xMovFromXmm(e, 8, RAX, 0);
			patchHere(e, done);
		}
		xStore(e, 8, M(R15, FPR(in->rd)), RAX);
	}
	if (in->update) {
		storeGpr(e, in->ra, R13);
	}
}

// fmr, fneg, fabs, fnabs.
static void emitFMove(struct Ctx* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	xTestI(e, 4, M(R15, OFF(msr)), PPC_MSR_FP);
	stepIf(c, CC_E, in);
	xLoad(e, 8, RAX, M(R15, FPR(in->rb)));
	if (in->op != FMOVE_FMR) {
		xMovI64(e, RDX, UINT64_C(0x8000000000000000));
		if (in->op == FMOVE_FNEG) {
			xAluRR(e, X_XOR, 8, R(RAX), RDX);
		} else if (in->op == FMOVE_FNABS) {
			xAluRR(e, X_OR, 8, R(RAX), RDX);
		} else {
			xNot(e, 8, R(RDX));
			xAluRR(e, X_AND, 8, R(RAX), RDX);
		}
	}
	xStore(e, 8, M(R15, FPR(in->rd)), RAX);
}

// Floating-point arithmetic (I_FARITH): the exact CPU's operation, called where MSR[FP] is set and FE0
// and FE1 are clear; else the exact CPU runs the instruction. It reads and writes the FPRs and FPSCR
// alone, which compiled code keeps in the state.
//
// With the board's fast floating point (PpcBoard's fpFast), the arithmetic and frsp are compiled with
// the host's (the AArch64 backend's emitFArithFast, which says more); the multiply-adds where the host
// has FMA3, which rounds once, as the exact CPU's fma does.

// VFMADD231SD (op 0xB9) and VFMSUB231SD (0xBB): xmm dst = xmm a * xmm b + (or -) xmm dst (registers 0-7).
static void xFma231sd(struct Emitter* e, uint8_t op, int dst, int a, int b) {
	e8(e, 0xC4);
	e8(e, 0xE2);
	e8(e, (uint8_t) (0x80 | (~a & 15) << 3 | 0x01));
	e8(e, op);
	e8(e, (uint8_t) (0xC0 | dst << 3 | b));
}

static void emitFArithFast(struct Ctx* c, const struct Inst* in, int kind, bool single, uint8_t** slow,
	int* n) {
	struct Emitter* e = &c->e;
	uint32_t const op = in->opcode;
	unsigned const d = op >> 21 & 31, ra = op >> 16 & 31, rb = op >> 11 & 31, rc = op >> 6 & 31;
	int result = 1;   // the xmm register with the result
	xLoad(e, 4, RAX, M(R15, OFF(fpscr)));
	if (kind == FAST_FP_FRSP) {
		// a zero, or a value well inside single precision's normal range (exponents 904 to 1148)
		xTestI(e, 4, R(RAX), FPSCR_FAST_FRSP);
		slow[(*n)++] = xJcc(e, CC_NE, NULL);
		xLoad(e, 8, RCX, M(R15, FPR(rb)));
		xMovRR(e, 8, R8, RCX);
		xShiftI(e, X_SHL, 8, R(R8), 1);
		uint8_t* const isZero = xJcc(e, CC_E, NULL);
		xMovRR(e, 8, R8, RCX);
		xShiftI(e, X_SHR, 8, R(R8), 52);
		xAluI(e, X_AND, 4, R(R8), 0x7ff);
		xAluI(e, X_SUB, 4, R(R8), 904);
		xAluI(e, X_CMP, 4, R(R8), 1148 - 904);
		slow[(*n)++] = xJcc(e, CC_A, NULL);
		patchHere(e, isZero);
		xMovToXmm(e, 8, 1, RCX);
		xCvtsd2ss(e, 1, 1);
		xCvtss2sd(e, 1, 1);
	} else {
		bool const usesB = kind != FAST_FP_MUL, usesC = kind == FAST_FP_MUL || kind >= FAST_FP_MADD;
		xTestI(e, 4, R(RAX), FPSCR_FAST_ARITH);
		slow[(*n)++] = xJcc(e, CC_NE, NULL);
		int const regs[3] = {(int) ra, usesB ? (int) rb : -1, usesC ? (int) rc : -1};
		int const host[3] = {RCX, RDX, RSI};
		for (int i = 0; i < 3; i++) {
			if (regs[i] < 0) {
				continue;
			}
			xLoad(e, 8, host[i], M(R15, FPR(regs[i])));
			xMovRR(e, 8, R8, host[i]);
			xShiftI(e, X_SHR, 8, R(R8), 52);
			xAluI(e, X_AND, 4, R(R8), 0x7ff);
			xAluI(e, X_CMP, 4, R(R8), 0x7ff);
			slow[(*n)++] = xJcc(e, CC_E, NULL);   // an infinity or NaN
			xMovToXmm(e, 8, 1 + i, host[i]);
		}
		if (kind == FAST_FP_DIV) {
			xMovRR(e, 8, R8, RDX);
			xShiftI(e, X_SHL, 8, R(R8), 1);
			slow[(*n)++] = xJcc(e, CC_E, NULL);
		}
		switch (kind) {
		case FAST_FP_ADD: xSseD(e, X_ADDSD, 1, 2); break;
		case FAST_FP_SUB: xSseD(e, X_SUBSD, 1, 2); break;
		case FAST_FP_MUL: xSseD(e, X_MULSD, 1, 3); break;
		case FAST_FP_DIV: xSseD(e, X_DIVSD, 1, 2); break;
		case FAST_FP_MADD: case FAST_FP_NMADD: xFma231sd(e, 0xB9, 2, 1, 3); result = 2; break;
		default: xFma231sd(e, 0xBB, 2, 1, 3); result = 2; break;
		}
		if (single) {
			xCvtsd2ss(e, result, result);
			xCvtss2sd(e, result, result);
		}
	}
	// a zero, or a normal result (exponents 1 to 2046; 897 to 1150 single precision's)
	xMovFromXmm(e, 8, R9, result);
	xMovRR(e, 8, R10, R9);
	xShiftI(e, X_SHL, 8, R(R10), 1);
	uint8_t* const isZero = xJcc(e, CC_E, NULL);
	if (kind != FAST_FP_FRSP) {
		int32_t const lo = single ? 897 : 1, hi = single ? 1150 : 2046;
		xMovRR(e, 8, R10, R9);
		xShiftI(e, X_SHR, 8, R(R10), 52);
		xAluI(e, X_AND, 4, R(R10), 0x7ff);
		xAluI(e, X_SUB, 4, R(R10), lo);
		xAluI(e, X_CMP, 4, R(R10), hi - lo);
		slow[(*n)++] = xJcc(e, CC_A, NULL);
	}
	patchHere(e, isZero);
	if (kind == FAST_FP_NMADD || kind == FAST_FP_NMSUB) {
		xMovI64(e, R10, UINT64_C(0x8000000000000000));
		xAluRR(e, X_XOR, 8, R(R9), R10);
	}
	xStore(e, 8, M(R15, FPR(d)), R9);
	// FPRF: a zero's 0x02 (0x12 negative), a normal number's 0x04 (0x08)
	xMovRR(e, 8, R11, R9);
	xShiftI(e, X_SHR, 8, R(R11), 63);
	xMovRR(e, 8, R10, R9);
	xShiftI(e, X_SHL, 8, R(R10), 1);
	uint8_t* const normal = xJcc(e, CC_NE, NULL);
	xShiftI(e, X_SHL, 4, R(R11), 4);
	xAluI(e, X_ADD, 4, R(R11), 2);
	uint8_t* const classDone = xJmp(e, NULL);
	patchHere(e, normal);
	xAluI(e, X_ADD, 4, R(R11), 1);
	xShiftI(e, X_SHL, 4, R(R11), 2);
	patchHere(e, classDone);
	xShiftI(e, X_SHL, 4, R(R11), 12);
	xAluI(e, X_AND, 4, R(RAX), (int32_t) ~(uint32_t) FPSCR_FPRF);
	xAluRR(e, X_OR, 4, R(RAX), R11);
	xStore(e, 4, M(R15, OFF(fpscr)), RAX);
}

static void emitFArith(struct Ctx* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	xLoad(e, 4, RAX, M(R15, OFF(msr)));
	xAluI(e, X_XOR, 4, R(RAX), PPC_MSR_FP);
	xAluI(e, X_AND, 4, R(RAX), PPC_MSR_FP | PPC_MSR_FE0 | PPC_MSR_FE1);
	stepIf(c, CC_NE, in);
	bool single;
	int kind = jitFastFpKind(in->opcode, &single);
	if (kind >= FAST_FP_MADD && kind <= FAST_FP_NMSUB && !__builtin_cpu_supports("fma")) {
		kind = FAST_FP_NONE;
	}
	uint8_t* slow[8];
	int n = 0;
	uint8_t* over = NULL;
	if (kind != FAST_FP_NONE && c->jit->board.fpFast && *c->jit->board.fpFast) {
		emitFArithFast(c, in, kind, single, slow, &n);
		over = xJmp(e, NULL);
		for (int i = 0; i < n; i++) {
			patchHere(e, slow[i]);
		}
	}
	xMovI(e, RDI, in->opcode);
	callAbs(e, c->jit->board.fpExecute);
	if (over) {
		patchHere(e, over);
	}
}

// A direct branch out of the block: linked once its target is compiled.
static void emitLinkJump(struct Ctx* c, uint32_t target) {
	struct Block* block = c->block;
	struct Link* link = &block->out[block->outCount++];
	link->site = xJmp(&c->e, NULL);
	link->targetKey = target;
	link->from = block;
}

// What a branch's BO and BI test (ppc.inc's ppc_branchTaken): jumps to the returned site when the
// branch isn't taken.
static void emitBranchTest(struct Ctx* c, const struct Inst* in, bool decrement, uint8_t** notTaken, int* n) {
	struct Emitter* e = &c->e;
	if (decrement && !(in->bo & 4)) {
		xAluI(e, X_SUB, 4, M(R15, OFF(ctr)), 1);
		notTaken[(*n)++] = xJcc(e, in->bo & 2 ? CC_NE : CC_E, NULL);
	}
	if (!(in->bo & 16)) {
		xBtI(e, 4, M(R15, OFF(cr)), 31 - in->bi);
		notTaken[(*n)++] = xJcc(e, in->bo & 8 ? CC_AE : CC_B, NULL);
	}
}

static void emitBlockEnd(struct Ctx* c, const struct Inst* in) {
	struct Emitter* e = &c->e;
	syncState(c);
	xStoreI(e, 4, M(R15, OFF(op)), in->opcode);
	uint32_t const next = in->address + 4;
	uint8_t* notTaken[2];
	int n = 0;
	switch (in->kind) {
	case I_B:
		if (in->link) {
			xStoreI(e, 4, M(R15, OFF(lr)), next);
		}
		emitLinkJump(c, in->target);
		return;
	case I_BC:
		if (in->link) {
			xStoreI(e, 4, M(R15, OFF(lr)), next);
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
		xLoad(e, 4, RSI, M(R15, in->kind == I_BCLR ? OFF(lr) : OFF(ctr)));
		xAluI(e, X_AND, 4, R(RSI), ~3);
		if (in->link) {
			xStoreI(e, 4, M(R15, OFF(lr)), next);
		}
		emitBranchTest(c, in, in->kind == I_BCLR, notTaken, &n);
		xMovRR(e, 4, RAX, RSI);
		{
			uint32_t const mode = c->block->key & 3;
			if (mode) {
				xAluI(e, X_OR, 4, R(RAX), (int32_t) mode);
			}
		}
		xJmp(e, c->jit->dispatchKey);
		for (int i = 0; i < n; ++i) {
			patchHere(e, notTaken[i]);
		}
		emitLinkJump(c, next);
		return;
	case I_ISYNC:
		xStoreI(e, 1, M(R15, OFF(fetchValid)), 0);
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
	xStoreI(e, 4, M(R15, OFF(pc)), in->address);
	xCall(e, syncRoutine);
	xMovRR(e, 8, RDI, RBP);
	xMovI(e, RSI, in->opcode);
	callAbs(e, jitHelperExecute);
	xTest(e, 4, R(RAX), RAX);
	xJcc(e, CC_NE, c->jit->exitExactRoutine);
	xCall(e, reloadRoutine);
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
	block->out = calloc(2, sizeof(*block->out));
	struct Emitter* e = &c->e;
	block->entry = e->p;
	if (block->idleHead) {
		// An idle loop's head (jitIsIdleHead): once a run has begun since the run loop last looked at
		// one, it leaves for the run loop to look again.
		xLoad(e, 4, RAX, M(RBP, JOFF(events)));
		xAluRM(e, X_CMP, 4, RAX, M(RBP, JOFF(idleHeadEvents)));
		addStub(c, xJcc(e, CC_NE, NULL), block->pc, false, 0);
		c->stubs[c->stubCount - 1].idle = true;
	}
	emitCheck(c, 0);
	if (block->tlb) {
		// Where the exact CPU's fetch hasn't this page, it translates it, through the TLB
		// (jitFetchPage); the block runs where that gives the page it was made from.
		xAluI(e, X_CMP, 1, M(R15, OFF(fetchValid)), 0);
		uint8_t* none = xJcc(e, CC_E, NULL);
		xAluI(e, X_CMP, 4, M(R15, OFF(fetchPageEa)), (int32_t) (block->pc & ~0xfffu));
		uint8_t* same = xJcc(e, CC_E, NULL);
		patchHere(e, none);
		xMovRR(e, 8, RDI, RBP);
		xMovI(e, RSI, block->pc);
		callAbs(e, jitFetchPage);
		xTest(e, 4, R(RAX), RAX);
		stepIf(c, CC_NE, &insts[0]);
		patchHere(e, same);
		xAluI(e, X_CMP, 4, M(R15, OFF(fetchPagePa)), (int32_t) (block->pa & ~0xfffu));
		stepIf(c, CC_NE, &insts[0]);
	} else {
		// The fetch's page, as the exact CPU's fetch would have translated it (with nothing kept).
		xStoreI(e, 4, M(R15, OFF(fetchPageEa)), block->pc & ~0xfffu);
		xStoreI(e, 4, M(R15, OFF(fetchPagePa)), block->pa & ~0xfffu);
		xStoreI(e, 1, M(R15, OFF(fetchValid)), 1);
	}
	if (jit->board.trace) {
		xMovI(e, RDI, block->pc);
		callAbs(e, jit->board.trace);
	} else {
		// A countdown loop makes the times round it surely has room for at once (jitCountdown).
		int const form = jitCountdownForm(insts, count, block->pc);
		if (form >= 0) {
			xCall(e, syncRoutine);
			xMovRR(e, 8, RDI, RBP);
			xMovI(e, RSI, (uint32_t) form);
			callAbs(e, jitCountdown);
			xCall(e, reloadRoutine);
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
				emitFMem(c, in);
			} else if (in->kind == I_MULTI) {
				emitMulti(c, in);
			} else {
				emitMem(c, in);
			}
			done(c, i, cost);
			// An interrupt the access raised, or code it wrote over, ends the run here.
			xTest(e, 4, R(R14), R14);
			addStub(c, xJcc(e, CC_NS, NULL), in->address + 4, true, in->opcode);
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
		xStoreI(e, 4, M(R15, OFF(op)), last->opcode);
		emitLinkJump(c, last->address + 4);
	}
	// The exits from inside the block.
	for (int s = 0; s < c->stubCount; ++s) {
		struct Stub* st = &c->stubs[s];
		patchHere(e, st->site);
		if (st->cost) {
			xAluI(e, X_ADD, 4, R(R14), st->cost);
		}
		if (st->insn) {
			xAluI(e, X_ADD, 4, M(R15, OFF(insn)), st->insn);
		}
		if (st->crBack >= 0) {
			emitCrInsn(e, st->crBack);
		}
		if (st->after) {
			xStoreI(e, 4, M(R15, OFF(op)), st->opcode);
		}
		xStoreI(e, 4, M(RBP, JOFF(exitPc)), st->pc);
		xStoreI(e, 4, M(RBP, JOFF(exitReason)), st->idle ? EXIT_IDLE : st->step ? EXIT_STEP : EXIT_CHECK);
		xJmp(e, jit->exitRoutine);
	}
	// The stubs of the links, which leave to have them linked.
	for (int l = 0; l < block->outCount; ++l) {
		struct Link* link = &block->out[l];
		link->stub = e->p;
		patchHere(e, link->site);
		xMovI64(e, RAX, (uint64_t) (uintptr_t) link);
		xJmp(e, jit->exitLinkRoutine);
	}
	bool const fits = e->p <= e->end;
	if (fits) {
		jitNameBlock(block, e->p);
		jit->codeNext = e->p;
	}
	free(c);
	return fits;
}
