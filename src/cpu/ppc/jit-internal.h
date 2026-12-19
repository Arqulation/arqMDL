/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQMDL_PPC_JIT_INTERNAL_H
#define ARQMDL_PPC_JIT_INTERNAL_H

#include "decode.h"
#include "jit.h"

// The recompiler's own structures (blocks, links, code maps) and what jit.c and the backends share,
// as arqGBA's jit-internal.h. What is the GBA's there and not the PowerPC's (Thumb, the prefetch
// buffer, wait states that change, the BIOS and video memory as code) has no counterpart here. Not
// yet here (docs/PPC-RECOMPILER-PLAN.md's later steps): careful copies, patchable words and forms,
// idle loops, the code memory's stretches and slots, tiny routines and the warm list.

#define backendInit ppcBackendInit
#define backendCompile ppcBackendCompile
#define backendPatchJump ppcBackendPatchJump
#define backendReset ppcBackendReset
#define jitSlowAccess ppcJitSlowAccess
#define jitFetchPage ppcJitFetchPage
#define jitHelperExecute ppcJitHelperExecute
#define jitNameCode ppcJitNameCode
#define jitNameBlock ppcJitNameBlock

enum {
	MAX_BLOCK_INSTS = 64,
	LOOKUP_BITS = 16,
	LOOKUP_SIZE = 1 << LOOKUP_BITS,
	CODE_SIZE = 32 << 20,
	BLOCK_HASH_SIZE = 1 << 16,
	// The RAM's pages in the code pages map (jitCodePages), and the smaller pages blocks are listed
	// by, to find those a store lands in.
	CODE_PAGE_SHIFT = 16,
	PAGE_SHIFT = 8,
	// The data BAT translations compiled code looks up, one per 128 KB of effective addresses.
	DATA_XLATE_SIZE = 64,
};

// How the compiled code covering a word of RAM depends on it.
enum {
	CODE_MAP_BAKED = 1,
};

enum ExitReason {
	// Stopped at an instruction boundary inside or at the start of a block, before an event; exitPc is
	// valid.
	EXIT_CHECK,
	// An indirect branch target wasn't in the lookup table.
	EXIT_LOOKUP,
	// A direct branch that isn't linked yet; exitLink is the link to patch.
	EXIT_LINK,
	// Stopped before an instruction compiled code leaves to the exact CPU.
	EXIT_STEP,
	// The exact CPU ran an instruction for compiled code (or took an exception in an access) and left
	// the state as it is.
	EXIT_EXACT,
};

// Keys: the effective address of the block's first instruction, with the translation it was
// compiled under in the low bits (word alignment leaves them clear): MSR[IR] in bit 0 and MSR[PR]
// in bit 1. Code is fetched through BATs (or untranslated) only, which change only before a flush,
// so a key's code is always at the same physical address.
static inline uint32_t blockKey(uint32_t pc, uint32_t msr) {
	return pc | (msr >> 5 & 1) | (msr >> 13 & 2);
}

static inline uint32_t lookupHash(uint32_t key) {
	return (key ^ (key >> 13)) & (LOOKUP_SIZE - 1);
}

struct LookupEntry {
	uint32_t key;
	uint32_t pad;
	void* entry;
};

struct Block;

struct Link {
	uint8_t* site;
	uint8_t* stub;
	uint32_t targetKey;
	struct Block* from;
	struct Block* to;
	struct Link* nextIncoming;
};

struct PageNode {
	struct Block* block;
	struct PageNode* next;
};

// A compiled run of guest instructions, entered at its first.
struct Block {
	uint32_t key;
	// The guest addresses it runs from and to, and the physical address of its first word
	uint32_t pc;
	uint32_t end;
	uint32_t pa;
	// From the RAM (its words are in the code map) or the ROM
	bool ram;
	// Fetched through the TLB's translation of its page (not untranslated or through a BAT): its
	// entry checks that the exact CPU's fetch still has that page translated.
	bool tlb;
	// Cleared once the code it was compiled from has changed; then nothing links or dispatches to it.
	bool valid;
	int count;
	uint8_t* entry;
	struct Link* incoming;
	struct Link* out;
	int outCount;
	struct Block* hashNext;
	struct Block* allNext;
};

// A data BAT translation compiled code makes itself: the effective address's 128 KB block with
// MSR[PR] in bit 1 and valid in bit 0, and what to add to make the physical address.
struct TlbXlate {
	uint32_t tag;
	uint32_t delta;
	uint32_t lruOffset;  // of the set's dtlbLru byte in struct PPC
	uint32_t lruValue;
};

struct DataXlate {
	uint32_t tag;
	uint32_t delta;
};

struct Jit {
	// What compiled code reads and writes, first (the backends address it from the struct's address).
	int32_t exitReason;
	// Set by jitSlowAccess when the access took an exception.
	uint8_t accessFault;
	uint32_t exitPc;
	struct Link* exitLink;
	void* hostStack;
	struct LookupEntry* lookup;
	// The run: compiled code counts cycles from its end, run (min of the cycles left and those before
	// the decrementer's next underflow); icount and cycles were baseIcount and baseCycles at its
	// start. yield moves the end to where compiled code is.
	int32_t runEnd;
	int32_t baseIcount;
	uint64_t baseCycles;
	struct DataXlate loadXlate[DATA_XLATE_SIZE];
	struct DataXlate storeXlate[DATA_XLATE_SIZE];
	// Pages of 4 KB the TLB translated for a load or store the slow path made, tagged as the BATs'
	// (with MSR[PR]); a hit sets the TLB's order of use as the exact CPU's hit does.
	struct TlbXlate loadTlb[DATA_XLATE_SIZE];
	struct TlbXlate storeTlb[DATA_XLATE_SIZE];
	uint8_t codePages[256];
	bool jitRunning;

	struct PpcBoard board;
	struct PPC* cpu;
	// The code map: a byte per word of RAM.
	uint8_t* codeMap;
	struct PageNode** pages;
	uint32_t pageCount;
	// The BATs blocks and data translations were made under.
	uint32_t ibat[8];
	uint32_t dbat[8];

	struct Block* hash[BLOCK_HASH_SIZE];
	struct Block* allBlocks;
	uint8_t* code;
	uint8_t* codeEnd;
	size_t codeSize;
	uint8_t* codeStart;
	uint8_t* codeNext;

	bool flushRequested;
	// Instructions the exact CPU still has to run after compiled code left, and a time it runs until.
	int steps;
	uint64_t stepUntil;
	bool stepping;

	// Shared routines
	int (*enter)(struct PPC*, void* entry);
	uint8_t* exitRoutine;
	uint8_t* exitExactRoutine;
	uint8_t* dispatchKey;
	uint8_t* lookupMiss;
	uint8_t* exitLinkRoutine;
	uint8_t* memRoutines[MEM_KINDS];

	uint64_t compiled;
	uint64_t flushes;
	uint64_t invalidations;
	uint64_t stepped;
	uint64_t exits[5];
	uint64_t executes;
	uint64_t slowAccesses;
};

// Returned by a helper for compiled code to leave with the state as the exact CPU left it.
#define JIT_EXACT (~1u)

static inline int accessSize(int kind) {
	switch (kind) {
	case MEM_LOAD64:
	case MEM_STORE64:
		return 8;
	case MEM_LOAD32:
	case MEM_STORE32:
		return 4;
	case MEM_LOAD16:
	case MEM_LOADS16:
	case MEM_STORE16:
		return 2;
	default:
		return 1;
	}
}

void jitNameCode(const void* start, const void* end, const char* name);
void jitNameBlock(const struct Block*, const void* end);
// A load or store compiled code couldn't make inline, at an effective address, the instruction's state
// already in the CPU's: the value loaded, or JIT_EXACT when it took an exception.
uint64_t jitSlowAccess(struct Jit*, int kind, uint32_t address, uint64_t value);
int jitFetchPage(struct Jit*, uint32_t pc);

// Backend
bool backendInit(struct Jit*);
bool backendCompile(struct Jit*, struct Block*, struct Inst* insts, int count);
void backendPatchJump(uint8_t* site, const void* target);
void backendReset(struct Jit*);

// Runs the instruction at the CPU's pc on the exact CPU: 0 to go on after it, else nonzero, to leave
// with the state as it is.
int jitHelperExecute(struct Jit*);

#endif
