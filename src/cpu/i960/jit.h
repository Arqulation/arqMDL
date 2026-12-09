/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQMDL_I960_JIT_H
#define ARQMDL_I960_JIT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "i960.h"

// The i960's recompiler as the board sees it, laid out as arqGBA's (its jit.h, jit.c, jit-internal.h,
// jit-compile.h, jit-layout.h, jit-tiny.h, decode.c, nojit.c and a backend per host). The board's exact
// CPU (i960.inc) stays the reference: compiled code does what it does, instruction for instruction and
// cycle for cycle, and hands it anything else.

struct Jit;

// A memory code can run from: the program ROM (or a mirror of it) or a RAM, at its address. Stores to a
// RAM go through the code maps (jitCodePages, jitCodeWritten); ROM never changes.
struct JitCodeMemory {
	uint32_t address;
	uint32_t size;
	const uint8_t* data;
	bool ram;
};

// What the board gives the recompiler.
struct I960Board {
	// The exact CPU's state. Compiled code works from its address; the memories code runs from that are
	// RAM must sit in the same object, after it (their offsets from it are compiled in).
	struct I960* cpu;
	// The memory map in 64 KB pages, as the board's bus reads and writes it: memory, or NULL for the
	// board's registers (the slow path).
	const uint8_t* const* readPage;
	uint8_t* const* writePage;
	// Nonzero for a page all of whose loads and stores of several words go from word to word (MAME's
	// BURST): compiled code makes those itself, the exact CPU the others.
	const uint8_t* burstPage;
	struct JitCodeMemory code[4];
	int codeCount;
	// The exact CPU: one instruction as its run loop runs it (i960Run's loop body), and one instruction's
	// work once its first word is fetched and IP is past it (i960_execute_op).
	void (*step)(void);
	void (*execute)(uint32_t opcode);
	// The exact CPU's loads and stores of 1, 2 or 4 bytes (signed: -1, -2), unaligned ones split as it
	// splits them. An access the board can't make yet stalls (i960Stall), as it does for the exact CPU.
	uint32_t (*read)(uint32_t address, int size);
	void (*write)(uint32_t address, uint32_t value, int size);
	// The board's frame count, for what the recompiler counts per frame.
	const uint64_t* frame;
};

struct Jit* jitInit(const struct I960Board*);
void jitDeinit(struct Jit*);

// Runs the CPU until its icount is used up, as the exact CPU's run loop does once i960Run has added the
// cycles and taken any interrupt: compiled code, with the exact CPU around what compiled code leaves.
void jitRunLoop(struct Jit*);

// Called when memory changed under compiled code other than through the CPU's stores.
void jitInvalidate(struct Jit*, uint32_t address, uint32_t size);
// One byte per 64 KB page: nonzero where compiled code depends on a word of RAM, so that the board's
// store path calls jitCodeWritten after a store there.
const uint8_t* jitCodePages(struct Jit*);
void jitCodeWritten(struct Jit*, uint32_t address, int size);
bool jitCovers(struct Jit*, uint32_t address);
// Brings IP and PIP up to date when C code reached from compiled code needs them (a stall).
void jitSyncPc(struct Jit*);
void jitFlush(struct Jit*);
// The code memory compiled code takes so far, and (size) all there is.
size_t jitCodeUsed(struct Jit*, size_t* size);
// Forgets which code the game rewrites, and starts learning again.
void jitForgetRewrites(struct Jit*);
void jitStateLoaded(struct Jit*, bool codeChanged);
// While probing an idle loop (jit.c), the board's bus hands the exact CPU's data reads and writes here,
// before a write lands. The board calls these only while jitIdleProbing.
bool jitIdleProbing(const struct Jit*);
void jitIdleRead(struct Jit*, uint32_t address, int size, uint32_t value);
void jitIdleWrite(struct Jit*, uint32_t address, uint32_t value, int size);

// The warm list: which ROM code a game ran compiled, for a frontend to keep between runs so the next
// run compiles it in time it has to spare, before the game gets there. Entries are block keys.
size_t jitWarmTake(struct Jit*, uint32_t* keys, size_t max);
void jitWarmGive(struct Jit*, const uint32_t* keys, size_t count);
// Compiles the next block of the list; false when there is none. Called between frames.
bool jitWarmStep(struct Jit*);

// At exit with ARQMDL_JIT_STATS set: what the recompiler did.
void jitPrintStats(struct Jit*);

#endif
