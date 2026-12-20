/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQMDL_PPC_JIT_H
#define ARQMDL_PPC_JIT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ppc.h"

// The i960's recompiler (src/cpu/i960), in the same program, uses arqGBA's names too: the PowerPC's
// keep them in the source and take a prefix in the object files.
#define Jit PpcJit
#define jitInit ppcJitInit
#define jitDeinit ppcJitDeinit
#define jitRunLoop ppcJitRunLoop
#define jitInvalidate ppcJitInvalidate
#define jitCodePages ppcJitCodePages
#define jitCodeWritten ppcJitCodeWritten
#define jitFlush ppcJitFlush
#define jitStateLoaded ppcJitStateLoaded
#define jitPrintStats ppcJitPrintStats
#define jitIdleAccess ppcJitIdleAccess

// The PowerPC's recompiler as the board sees it, laid out as arqGBA's (its jit.h, jit.c,
// jit-internal.h, decode.c, nojit.c and a backend per host). The board's exact CPU (ppc.inc) stays
// the reference: compiled code does what it does, instruction for instruction and cycle for cycle,
// and hands it anything else (docs/PPC-RECOMPILER-PLAN.md).

struct Jit;

// The exact CPU's loads and stores, by kind.
enum MemKind {
	MEM_LOAD32,
	MEM_LOAD16,
	MEM_LOAD8,
	MEM_LOADS16,
	MEM_LOAD64,
	MEM_STORE32,
	MEM_STORE16,
	MEM_STORE8,
	MEM_STORE64,
	MEM_KINDS,
};

// What the board gives the recompiler.
struct PpcBoard {
	struct PPC* cpu;
	// The RAM at physical address 0 and the program ROM at romBase (to the top of the address space),
	// big-endian, which compiled code reads (and writes, the RAM) itself; the rest goes through the
	// board. Code runs from both.
	uint8_t* ram;
	uint32_t ramSize;
	const uint8_t* rom;
	uint32_t romBase;
	// The exact CPU: one instruction as ppcRun's loop runs it (ppcStep), an exception taken in it
	// counted as ppcRun counts one. Returns whether it took one.
	bool (*step)(void);
	// The exact CPU's loads and stores (ppc_read32 and the rest) at an effective address, by enum
	// MemKind: a load's value in *value, a store's from it. An exception the access raises is taken,
	// counted as ppcRun counts one, and true returned.
	bool (*access)(int kind, uint32_t ea, uint64_t* value);
	// The exact CPU's bus (PPC_READ32 and the rest) at a physical address, by enum MemKind: what
	// access does once the address is translated. It takes no exception.
	void (*physAccess)(int kind, uint32_t pa, uint64_t* value);
	// The exact CPU's floating-point operation for an I_FARITH instruction (decode.h), with MSR[FP] set
	// and FE0 and FE1 clear, so that it raises nothing: ppc_fpOp59 or ppc_fpOp63 with ppc.op the
	// instruction. NULL: the exact CPU runs those instructions.
	void (*fpExecute)(uint32_t op);
	// Where it points at true when a block is compiled (the board flushes compiled code when it changes):
	// the arithmetic instructions among those (the add, subtract, multiply, divide and multiply-add
	// forms) and frsp are compiled with the host's own floating point, as the exact CPU's fast floating
	// point (ppcfpu.inc's ppc_fpFast) works them out, where its rules hold; elsewhere they still call
	// fpExecute, which works them out the same way or takes the exact path. NULL: never.
	const bool* fpFast;
	// The board's frame count, for what the recompiler counts per frame.
	const uint64_t* frame;
	// A debugging hook, or NULL: called at the start of every block run, the CPU's state up to date
	// but for pc (given) and the cycle counts.
	void (*trace)(uint32_t pc);
	// Idle loops (jit.c). While *idleProbing is set, the exact CPU's loads and stores (not its
	// fetches) call jitIdleAccess with the physical address. idlePeek reads what a loop may wait on:
	// memory and registers nothing but the CPU changes during a run, and that a read leaves as they
	// were; it returns false for anything else. idleRepeat accounts for an access made times more,
	// and makes a store (once).
	bool* idleProbing;
	bool (*idlePeek)(uint32_t pa, int size, uint64_t* value);
	void (*idleRepeat)(uint32_t pa, int size, bool store, uint64_t value, uint64_t times);
};

struct Jit* jitInit(const struct PpcBoard*);
void jitDeinit(struct Jit*);

// Runs the CPU until its icount is used up, as ppcRun's loop does once ppcRun has added the cycles:
// compiled code, with the exact CPU around what compiled code leaves.
void jitRunLoop(struct Jit*);

// Called when memory changed under compiled code other than through the CPU's stores.
void jitInvalidate(struct Jit*, uint32_t address, uint32_t size);
// One byte per 64 KB page of the RAM: nonzero where compiled code depends on a word of it, so that the
// board's store path calls jitCodeWritten after a store there.
const uint8_t* jitCodePages(struct Jit*);
void jitCodeWritten(struct Jit*, uint32_t address, int size);
void jitFlush(struct Jit*);
void jitStateLoaded(struct Jit*);

// A load or store the exact CPU made while an idle loop is probed (PpcBoard's idleProbing).
void jitIdleAccess(struct Jit*, uint32_t pa, int size, uint64_t value, bool store);

// At exit with ARQMDL_PPC_JIT_STATS set: what the recompiler did.
void jitPrintStats(struct Jit*);

#endif
