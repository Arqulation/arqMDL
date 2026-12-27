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
// the code memory's stretches and slots, tiny routines and the warm list.

#define backendInit ppcBackendInit
#define backendCompile ppcBackendCompile
#define backendPatchJump ppcBackendPatchJump
#define backendReset ppcBackendReset
#define jitSlowAccess ppcJitSlowAccess
#define jitDeviceAccess ppcJitDeviceAccess
#define jitFetchPage ppcJitFetchPage
#define jitHelperExecute ppcJitHelperExecute
#define jitSettleFprf ppcJitSettleFprf
#define jitFpExecute ppcJitFpExecute
#define jitNameCode ppcJitNameCode
#define jitNameBlock ppcJitNameBlock
#define jitIsIdleHead ppcJitIsIdleHead
#define jitCountdownForm ppcJitCountdownForm
#define jitCountdown ppcJitCountdown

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
	// At an idle loop's head (jitIsIdleHead), the first time since the run loop last looked there
	// that a run began; exitPc is the head.
	EXIT_IDLE,
	EXIT_REASONS,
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
	bool near;  // from the same page, still the exact CPU's fetch's: may enter at entryNear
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
	// Compiled as an idle loop's head, with the check that leaves for the run loop at its start.
	bool idleHead;
	int count;
	uint8_t* entry;
	uint8_t* entryNear;  // past the setting of its page for the exact CPU's fetch (NULL: none)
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

// A loop the CPU was seen going round twice the same way: from the same state back to it, in the
// same cycles and instructions, the second time reading and writing just as the first. As long as
// what it reads before writing is unchanged, each time round is the same until the run ends. (As
// arqGBA's; a run's end is the PowerPC's event, since the board's devices run between runs.)
enum {
	IDLE_LOOPS = 32,
	IDLE_READS = 8,
	// The instructions a probe follows looking for two times round.
	IDLE_PROBE_STEPS = 128,
	// Each time round's loads and stores.
	IDLE_ACCESSES = 32,
	IDLE_SPANS = 64,
	IDLE_HEADS = 8,
	// Runs ending in a loop this many times in a frame make its head an idle head; a head where this
	// many probes skipped nothing stops being one.
	IDLE_NOMINATE = 16,
	IDLE_GIVE_UP = 64,
	// A waiting loop spans at most this many bytes of code.
	IDLE_SPAN_BYTES = 1024,
	// Skips only with at least this many cycles left in the run.
	IDLE_MIN_ROOM = 256,
	// Times a probe begins its first time round again from a new state at the start.
	IDLE_RESTARTS = 2,
};

// The CPU's state a time round starts from, with times relative to now.
struct IdleState {
	uint32_t pc;
	uint32_t msr;
	uint32_t gpr[32];
	uint32_t tgpr[4];
	uint64_t fpr[32];
	uint32_t cr, xer, lr, ctr, fpscr;
	// Instructions since the last CR write, up to 2 (all that branch folding looks at).
	uint32_t crGap;
	uint32_t reserveAddr;
	uint32_t fetchPageEa, fetchPagePa;
	uint32_t lines, edges;
	uint8_t reserved, fetchValid, decPending, pad;
	uint8_t itlbLru[32], dtlbLru[32];
};

struct IdleAccess {
	uint32_t address;
	int size;
	uint64_t value;
	bool store;
};

struct IdleLoop {
	bool valid;
	struct IdleState start;
	int32_t period;
	uint32_t insns;
	// Whether a time round writes the CR, and the instructions from its last write to its end.
	bool crWritten;
	uint32_t crGap;
	// What a time round reads without having stored it first, to check on arrival; and every access
	// it makes, in order, for idleRepeat.
	int reads;
	struct IdleAccess read[IDLE_READS];
	int accesses;
	struct IdleAccess access[IDLE_ACCESSES];
};

// An I_FARITH instruction the backends compile with the host's floating point (PpcBoard's fpFast):
// one of enum FastFp, with whether it rounds to single precision; FAST_FP_NONE for the rest. The
// multiply-adds are frA times frC plus or minus frB, the negated forms negated after (as ppcfpu.inc's
// ppc_fpFastArith); FAST_FP_FRSP is frsp.
enum FastFp {
	FAST_FP_NONE = -1,
	FAST_FP_ADD, FAST_FP_SUB, FAST_FP_MUL, FAST_FP_DIV, FAST_FP_MADD, FAST_FP_MSUB, FAST_FP_NMADD,
	FAST_FP_NMSUB, FAST_FP_FRSP,
};

// The FPSCR's bits it looks at (ppcfpu.inc's): RN and the enables VE, OE, UE, ZE and XE for the
// arithmetic, RN and XE for frsp; and FPRF, which it sets.
enum { FPSCR_FAST_ARITH = 0xfb, FPSCR_FAST_FRSP = 0x0b, FPSCR_FPRF = 0x1f000 };

#define FPRF_SETTLED UINT64_MAX

static inline int jitFastFpKind(uint32_t opcode, bool* single) {
	uint32_t const primary = opcode >> 26;
	*single = primary == 59;
	if (primary == 63 && (opcode & 0x7ff) == 12 << 1) {
		return FAST_FP_FRSP;
	}
	if (primary != 59 && primary != 63) {
		return FAST_FP_NONE;
	}
	switch (opcode >> 1 & 31) {
	case 18: return FAST_FP_DIV;
	case 20: return FAST_FP_SUB;
	case 21: return FAST_FP_ADD;
	case 25: return FAST_FP_MUL;
	case 28: return FAST_FP_MSUB;
	case 29: return FAST_FP_MADD;
	case 30: return FAST_FP_NMSUB;
	case 31: return FAST_FP_NMADD;
	}
	return FAST_FP_NONE;
}

struct Jit {
	// What compiled code reads and writes, first (the backends address it from the struct's address).
	int32_t exitReason;
	// Set by jitSlowAccess when the access took an exception.
	uint8_t accessFault;
	uint32_t exitPc;
	// The last floating-point result compiled code made whose class FPSCR[FPRF] is still to have
	// (jitSettleFprf), a normal number or a zero, or FPRF_SETTLED. Compiled code leaves it so, and
	// whatever looks at the FPSCR settles it first; the exact CPU, and all outside a run, find it done.
	uint64_t fprfOf;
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

	// Idle loops (jit.c, as arqGBA's). events counts runs begun; an idle head leaves for the run loop
	// when it differs from idleHeadEvents, which the run loop sets when it looks.
	uint32_t events;
	uint32_t idleHeadEvents;
	struct IdleLoop idleLoops[IDLE_LOOPS];
	int idleNext;
	const struct IdleLoop* idleNewest;  // the loop the last probe found, or NULL
	// Loops compiled code may go round: from a block ending in a branch back to an earlier address
	// (the head, as a block key) through that branch, with how many runs ended in them this frame.
	struct {
		uint32_t head;
		uint32_t end;
		uint32_t hits;
		uint64_t frame;
	} idleSpans[IDLE_SPANS];
	int idleSpanNext;
	// Heads compiled to leave for the run loop once a run has begun since it last looked, with the
	// probes made at each and the times it skipped.
	struct {
		uint32_t key;
		uint32_t probes;
		uint32_t skips;
	} idleHeads[IDLE_HEADS];
	// Heads that never skipped, not made heads again until a flush.
	uint32_t idleRejected[IDLE_HEADS];
	int idleRejectedNext;
	// While probing: which time round it is (1 or 2), each one's accesses, and whether anything rules
	// the loop out.
	int idleLap;
	int idleAccesses[2];
	struct IdleAccess idleAccess[2][IDLE_ACCESSES];
	bool idleBad;
	// Arrivals by a hash of their state: a probe is made only at a state seen before, and a failed
	// probe puts off the next one there.
	struct {
		uint32_t hash;
		uint8_t wait;
		uint8_t fails;
	} idleSeen[256];

	uint64_t compiled;
	uint64_t flushes;
	uint64_t invalidations;
	uint64_t stepped;
	uint64_t exits[EXIT_REASONS];
	uint64_t timeReads;
	uint64_t idleProbes;
	uint64_t idleFound;
	uint64_t idleSkips;
	uint64_t idleSkippedCycles;
	uint64_t executes;
	uint64_t slowAccesses;
	uint64_t deviceAccesses;
	uint64_t countdownRounds;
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
// An aligned access in big-endian mode that compiled code translated itself (untranslated, or through
// a translation jitSlowAccess kept) to a physical address outside the RAM and ROM: the board's bus
// there, as jitSlowAccess makes it, without translating again.
uint64_t jitDeviceAccess(struct Jit*, int kind, uint32_t pa, uint64_t value);
int jitFetchPage(struct Jit*, uint32_t pc);

// Whether compiled code for the block with this key starts by leaving for the run loop once a run
// has begun since the run loop last looked at it as an idle loop's head.
bool jitIsIdleHead(const struct Jit*, uint32_t key);

// Backend
bool backendInit(struct Jit*);
bool backendCompile(struct Jit*, struct Block*, struct Inst* insts, int count);
void backendPatchJump(uint8_t* site, const void* target);
void backendReset(struct Jit*);

// A countdown loop: a block that is all of a waiting loop counting a register down to nothing, as
// arqGBA's: "addic. rA,rA,-1" and "bne" back to it (COUNTDOWN_ADDIC, rA in the low bits), or "bdnz" to
// itself (COUNTDOWN_BDNZ). jitCountdownForm gives a block's form (or -1); compiled code calls
// jitCountdown at the block's start, after its check, with its counts in the state.
enum { COUNTDOWN_ADDIC = 0x100, COUNTDOWN_BDNZ = 0x200 };
int jitCountdownForm(const struct Inst* insts, int count, uint32_t pc);
// Makes, in one go, the times round of the countdown loop (form) that would all start before the
// run's end, short of its last, as the exact CPU makes them.
void jitCountdown(struct Jit*, uint32_t form);

// Runs the instruction at the CPU's pc (op, the word compiled there) on the exact CPU: 0 to go on
// after it, else nonzero, to leave with the state as it is.
int jitHelperExecute(struct Jit*, uint32_t op);
// The last result's class into FPSCR[FPRF], where that is still to be done (fprfOf).
void jitSettleFprf(struct Jit*);
// The board's fpExecute, with that done.
void jitFpExecute(struct Jit*, uint32_t op);

#endif
