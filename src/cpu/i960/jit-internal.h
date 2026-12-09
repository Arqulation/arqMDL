/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQMDL_I960_JIT_INTERNAL_H
#define ARQMDL_I960_JIT_INTERNAL_H

#include "decode.h"
#include "jit.h"

// The recompiler's own structures (blocks, links, code maps, idle loops) and what jit.c and the backends
// share, as arqGBA's jit-internal.h. What is the GBA's there and not the i960's (Thumb, the prefetch
// buffer and the ARM pipeline's prefetched words, wait states that change, the BIOS and video memory as
// code) has no counterpart here.

enum {
	MAX_BLOCK_INSTS = 64,
	// The code memory's stretches come from it in slots of this size (jit-layout.h's STRETCH)
	JIT_SLOT = 1 << 20,
	LOOKUP_BITS = 16,
	LOOKUP_SIZE = 1 << LOOKUP_BITS,
	// The code memory: an eighth of the device's RAM (jit.c: codeSizeFor), from CODE_SIZE_MIN to
	// CODE_SIZE, as arqGBA's. A full code memory reclaims the slot least in use (jitReclaimSlot).
	CODE_SIZE = 32 << 20,
	CODE_SIZE_MIN = 16 << 20,
	MARKS_PER_MIB = 8,
	BLOCK_HASH_SIZE = 1 << 16,
	SITE_CACHE_SIZE = 1024,
	TINY_ROUTINES = 1024,
	// The board's memory map's pages (struct I960Board's readPage and writePage)
	BOARD_PAGE_SHIFT = 16,
	BOARD_PAGES = 1 << (32 - BOARD_PAGE_SHIFT),
};

// How the compiled code covering a word of RAM depends on it. (arqGBA's CODE_MAP_TAIL, 3, marks the two
// words past a block the ARM pipeline has fetched; MAME's i960 fetches each instruction as it runs it,
// so nothing past a block is fetched early.)
enum {
	CODE_MAP_BAKED = 1,
	CODE_MAP_PATCHABLE = 2,
	// Compiled to check the word when it runs
	CODE_MAP_CHECKED = 4,
};

enum {
	MAX_FORMS = 4,
	FORM_SET_BITS = 11,
	FORM_SETS = 1 << FORM_SET_BITS,
};

// A word the game keeps rewriting, compiled to run whichever of the forms seen there it currently holds.
struct Poly {
	int count;
	struct Inst forms[MAX_FORMS];
	// The bits that tell the forms apart; a patchable instruction reads its field when it runs, so its
	// field doesn't count.
	uint32_t masks[MAX_FORMS];
};

// The forms seen at a word the game keeps rewriting, most recent first
struct FormSet {
	// Its index in smcWord plus one; 0 when the slot is free.
	uint32_t word;
	uint32_t ops[MAX_FORMS];
	uint8_t count;
	// Forms that had to make room for another. Past a limit, the word is compiled as it stands and
	// thrown away when it changes, like other code.
	uint8_t dropped;
};

enum ExitReason {
	// Stopped at an instruction boundary inside a block; exitPc is valid.
	EXIT_CHECK,
	// An indirect branch target wasn't in the lookup table.
	EXIT_LOOKUP,
	// A direct branch that isn't linked yet; exitLink is the link to patch.
	EXIT_LINK,
	// Stopped before an instruction compiled code leaves to the exact CPU.
	EXIT_STEP,
	// The exact CPU ran an instruction for compiled code (or the board stalled one) and left the state
	// as it is.
	EXIT_EXACT,
};

// Keys are the address. i960 instructions are word aligned, so a key's low two bits are clear; a branch
// to an address that isn't (b's displacement can make one) is left to the exact CPU.
static inline uint32_t blockKey(uint32_t pc) {
	return pc;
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
	// A rewritten word holds a form its block wasn't compiled for.
	bool formMiss;
	// Leaves a block's check for its careful copy, at an instruction index.
	bool careful;
	int index;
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
	// The idle span (see jit.c) this block lies in, plus one, or 0. Worked out again when the spans
	// change.
	uint8_t idleSpan;
	// Times the run's end fell inside it before it had a careful copy (jit.c: CAREFUL_AFTER), counted
	// from the frame in firesFrom.
	uint8_t checkFires;
	uint32_t firesFrom;
	uint32_t idleSpanGen;
	// The guest addresses it runs from and to
	uint32_t pc;
	uint32_t end;
	// In the dispatcher's direct-mapped table
	bool cached;
	// Cleared once the code it was compiled from has changed; then nothing links or dispatches to it.
	bool valid;
	// Whether this is a careful copy, which checks the time before each instruction. Entries are where
	// each instruction's code starts.
	bool careful;
	// A block's careful copy, and the copy's block
	struct Block* twin;
	uint8_t** entries;
	// Instructions in it, and which of them take two words (a MEMB displacement), bit per instruction:
	// an i960 instruction's address is its block's plus the words before it.
	int count;
	uint64_t twoWords;
	// One bit per instruction: set when it's compiled to read its operand from memory as it runs.
	uint64_t patchable;
	// Instructions compiled for each form their word has had.
	uint64_t polymorphic;
	// The memory it was compiled from (enum CodeKind) and the offsets there of its first word and of the
	// end of its instructions.
	int codeKind;
	uint32_t start;
	uint32_t stop;
	// Its host code
	uint8_t* entry;
	// Where its cold code starts, when a backend keeps that apart from the bodies; NULL when it doesn't.
	uint8_t* cold;
	// Jumps into it from other blocks, and its own jumps out
	struct Link* incoming;
	struct Link* out;
	int outCount;
	// Its calls out to C, in the order they were emitted
	struct Site* sites;
	int siteCount;
	int siteCap;
	// The hash chain, and the list of every block
	struct Block* hashNext;
	struct Block* allNext;
	struct Block* allPrev;
	// Blocks from RAM keep a copy of their code, so they can come back when that code is copied in again.
	uint8_t* bytes;
	// Removed blocks from RAM wait on this list in case the same code returns.
	struct Block* dormantNext;
	// Compiled as an idle loop's head, with the check that leaves for the run loop at its start.
	bool idleHead;
	// The bytes of code it took, body and cold code, for choosing a slot to reclaim
	uint32_t codeBytes;
	// A careful copy's block, for as long as that block keeps it
	struct Block* parent;
	// Going away with a slot of the code memory being reclaimed
	bool evicting;
};

// The memories code can run from: the board's (struct I960Board's code[], in its order) as kind 1 on.
enum CodeKind {
	CODE_NONE,
	CODE_KINDS = 5,
};

// Where a call out of compiled code came from, so a helper can rebuild IP.
struct Site {
	// Bytes from the block's entry to the call's return address.
	uint32_t offset;
	// The instruction's address
	uint32_t pc;
	// The words it takes
	uint32_t words;
};

// The last sites looked up, by return address.
struct SiteCacheEntry {
	const uint8_t* ret;
	uint32_t pc;
	uint32_t words;
};

// A loop the CPU was seen going round twice the same way: from the same state back to it, in the same
// number of cycles, with the second time reading and writing just as the first. As long as what it reads
// before writing is unchanged, each time round is the same until the run ends.
enum {
	IDLE_LOOPS = 32,
	IDLE_READS = 8,
	// The instructions a probe follows looking for two times round.
	IDLE_PROBE_STEPS = 128,
	// Each time round's reads and writes of memory that can change.
	IDLE_ACCESSES = 32,
	IDLE_SPANS = 64,
	IDLE_HEADS = 8,
	// The run's end landing in a loop this many times in a frame makes its head an idle head; a head
	// where this many probes skipped nothing stops being one.
	IDLE_NOMINATE = 16,
	IDLE_GIVE_UP = 64,
	// A waiting loop spans at most this many bytes of code.
	IDLE_SPAN_BYTES = 1024,
};

// Whether compiled code for the block with this key starts by checking for events since the run loop
// last looked at it as an idle loop's head.
bool jitIsIdleHead(const struct Jit*, uint32_t key);

// The CPU state a time round starts from.
struct IdleState {
	uint32_t r[32];
	uint32_t AC;
	uint32_t PC;
	uint32_t IP;
	int32_t rcachePos;
};

struct IdleRead {
	uint32_t address;
	uint32_t value;
	int size;
};

struct IdleAccess {
	uint32_t address;
	uint32_t value;
	int size;
	bool write;
};

struct IdleLoop {
	bool valid;
	struct IdleState start;
	int32_t period;
	// What a time round reads without having written it first, and what it writes.
	int reads;
	struct IdleRead read[IDLE_READS];
	int writes;
	struct IdleRead write[IDLE_READS];
};

// An instruction the exact CPU runs over and over for compiled code, kept decoded.
struct DecodedInst {
	uint32_t opcode;
	uint32_t address;
	bool valid;
	struct Inst in;
};

struct Jit {
	// What compiled code reads and writes, first, so it is near the start (the backends address it
	// from the struct's address, as arqGBA's from struct GBA's).
	// Why and where compiled code left, and the link it left by.
	int32_t exitReason;
	uint32_t exitPc;
	struct Link* exitLink;
	// The host stack pointer at entry, so compiled code can leave from any depth.
	void* hostStack;
	struct LookupEntry* lookup;
	// The return address into compiled code of the helper being called, and whether a site may be looked
	// up from it (syncSite).
	uint8_t* siteReturn;
	bool siteValid;
	bool jitRunning;
	// Set by yield: compiled code leaves at its next check. Compiled code's counter is the cycles past
	// the run's end, -icount, less nextEvent: nextEvent is 0, or where yield put it.
	int32_t nextEvent;
	// Idle loops (jit.c): the head a time round came back to, when and how; and the run loop's count of
	// arrivals at an idle head.
	uint32_t idleMark;
	int32_t idleCycles;
	uint32_t idleRuns;
	int32_t idleNext;
	uint32_t eventRuns;
	uint32_t idleHeadRuns;
	bool idleProbing;
	// Events put off to the end of the instruction they fall in (never, on Model 2: jit-compile.h).
	bool jitDeferred;
	// Where each code memory starts on the bus, for the stores that check its code map.
	uint32_t codeBase[CODE_KINDS];

	struct I960Board board;
	struct I960* cpu;
	// The CPU's state's distance from each RAM's, which compiled code adds to the state register.
	int32_t ramOffset[CODE_KINDS];
	// The code maps: for each RAM code memory, a byte per word; and a byte per 64 KB page of the map,
	// the memory's code kind where a word has compiled code, else 0.
	uint8_t* codeMap[CODE_KINDS];
	uint8_t codePages[BOARD_PAGES];
	// Where each RAM's words start in the rewrite tables (smcIndex), and how many words there are.
	uint32_t smcBase[CODE_KINDS];
	uint32_t smcWords;

	struct DecodedInst decoded[64];
	struct IdleLoop idleLoops[IDLE_LOOPS];
	int idleNextLoop;
	// Loops compiled code may go round: from a block ending in a branch back to an earlier block (the
	// head) through that branch, as block keys, with how many times the run's end fell in one of their
	// blocks.
	struct {
		uint32_t head;
		uint32_t end;
		uint32_t hits;
		uint32_t frame;
	} idleSpans[IDLE_SPANS];
	int idleSpanNext;
	// Changes whenever a span is added, so blocks know to look up their span again.
	uint32_t idleSpanGen;
	// Heads compiled to leave for the run loop once the run has ended since it last looked (idleCheck),
	// with the probes made at each and the times round skipped there.
	struct {
		uint32_t key;
		uint32_t probes;
		uint32_t skips;
	} idleHeads[IDLE_HEADS];
	// Heads that never skipped, which aren't made heads again until a flush.
	uint32_t idleRejected[IDLE_HEADS];
	int idleRejectedNext;

	// While probing: which time round it is (1 or 2), each one's accesses, and whether anything rules the
	// loop out.
	int idleLap;
	int idleAccesses[2];
	struct IdleAccess idleAccess[2][IDLE_ACCESSES];
	bool idleBad;
	// Arrivals by a hash of their state. A probe is made only at a state seen before, since an idle loop
	// comes round again and again; a failed probe puts off the next one at that state.
	struct {
		uint32_t hash;
		uint8_t wait;
		uint8_t fails;
	} idleSeen[256];
	// The code memory in slots of JIT_SLOT bytes from codeStart, each the stretches jit-layout.h lays out
	// in it: the unit a full code memory reclaims (jitReclaimSlot). In each, its blocks in the order of
	// their bodies, and those with cold code in its order, to find the block a return address is in.
	struct CodeSlot {
		struct Block** hot;
		size_t hotCount;
		size_t hotCap;
		struct Block** cold;
		size_t coldCount;
		size_t coldCap;
		// Bytes of the code of its blocks still in use
		uint64_t live;
	}* slots;
	int slotCount;
	// The slot the stretch being filled is in, and the block whose careful copy is being compiled, whose
	// slot isn't reclaimed under it.
	int currentSlot;
	const struct Block* pinned;
	// For a slot being reclaimed: its blocks, and the pages they were listed on
	struct Block** evicted;
	int evictedCount;
	int evictedCap;
	uint32_t* evictPages;
	int evictPageCount;
	int evictPageCap;
	// Bumped whenever compiled code goes away (a flush or a reclaimed slot), so the run loop knows what
	// it held on to may be gone.
	uint64_t codeEpoch;
	uint64_t reclaims;
	// Bytes of compiled code in use, and the most there has been (ARQMDL_JIT_STATS)
	uint64_t liveBytes;
	uint64_t peakLiveBytes;
	// Sites found from their return addresses, valid until a flush reuses the code memory.
	struct SiteCacheEntry siteCache[SITE_CACHE_SIZE];
	struct FormSet formSets[FORM_SETS];
	uint8_t* code;
	uint8_t* codeEnd;
	size_t codeSize;
	uint8_t* codeStart;
	uint8_t* codeNext;
	// For a backend that keeps blocks' bodies apart from their cold code: the end of the bodies' part,
	// the cold cursor and the end of its part.
	uint8_t* hotEnd;
	uint8_t* coldNext;
	uint8_t* coldEnd;
	struct Block* hash[BLOCK_HASH_SIZE];
	struct Block* dormant[BLOCK_HASH_SIZE];
	struct Block* allBlocks;
	struct PageNode** pages[CODE_KINDS];
	uint32_t pageCount[CODE_KINDS];

	// The warm list (jit.c): ROM blocks compiled this run, and those a frontend handed back from an
	// earlier run, compiled ahead of need. warmNext is how far through them compiling has got.
	uint32_t* made;
	uint32_t madeCount;
	uint32_t* warm;
	uint32_t warmCount;
	uint32_t warmNext;

	bool flushRequested;
	// Instructions the exact CPU still has to run after compiled code left, and a time it runs until.
	int steps;
	int32_t stepUntil;
	bool stepping;
	// The frame being run (for the counts kept per frame): runs of the CPU since jitInit, of which a
	// frame is about 17,400 on Model 2 (a run per microsecond).
	uint32_t frame;
	uint32_t runsInFrame;

	// Short sequences compiled code would otherwise repeat, emitted once each and called (the ARM
	// backends'; emptied with the code memory).
	struct TinyRoutine {
		uint64_t key;
		uint8_t* code;
	} tiny[TINY_ROUTINES];
	// Shared routines
	int (*enter)(struct I960*, void* entry);
	uint8_t* exitRoutine;
	uint8_t* spillRoutine;
	uint8_t* reloadRoutine;
	uint8_t* dispatchKey;
	// The dispatch routine's miss path, the key still where the routine takes it: an empty or dropped
	// lookup entry points here, so a key equal to the empty mark (~0u) leaves for the run loop rather
	// than jumping through a stale or null pointer.
	uint8_t* lookupMiss;
	// The shared tail of the exit stubs, for backends that use one.
	uint8_t* exitLinkRoutine;
	// load32, load16, load8, loadS8, loadS16, store32, store16, store8
	uint8_t* memRoutines[8];

	// For each RAM word: the opcode last compiled there, and how many times in a row only its patchable
	// field has been rewritten.
	uint32_t* smcWord;
	uint8_t* smcCount;
	// Rewrites that changed more than a patchable field, each soon after the one before, and the frame of
	// the last one.
	uint8_t* smcShapes;
	uint16_t* smcShapeFrame;

	uint64_t compiled;
	// Code bytes: block bodies, cold code, and parts of stretches left unused.
	uint64_t hotBytes, coldBytes, wastedBytes;
	// Careful copies (all cold code) among them.
	uint64_t carefulCompiles, carefulBytes;
	// carefulBytes when the code memory was last emptied (CAREFUL_SHARE)
	uint64_t carefulAtFlush;
	// Runs' ends that fell in a block stepped through instead, before it earned a careful copy.
	uint64_t carefulPutOff;
	// Block starts stepped through instead of compiled, being met for the first time; how many times
	// each (by lookup slot) has been; and the straight line being stepped through.
	uint64_t deferred;
	uint8_t seenCount[LOOKUP_SIZE];
	uint32_t coldPc;
	// Where the CPU comes back to at a point no branch chose: after the exact CPU has stepped up to the
	// run's end (midResume), or from an interrupt (irqReturn, ~0 when none is pending).
	bool midResume;
	uint32_t irqReturn;
	int coldLeft;
	uint8_t* hotMark;
	// Where the code memory's stretches and their parts begin (jit-layout.h), in address order: from each
	// mark's start up to the next mark, code at or past its hotEnd is cold code. freshNext: the code
	// memory no stretch has taken yet.
	struct StretchMark {
		uint8_t* start;
		uint8_t* hotEnd;
	}* marks;
	int markCount;
	int markCap;
	uint8_t* freshNext;
	uint8_t* coldMark;
	uint64_t flushes;
	uint64_t invalidations;
	uint64_t revived;
	uint64_t stepped;
	// Changing writes to words compiled code covers.
	uint64_t codeWrites;
	uint64_t patchWrites;
	uint64_t patchableCompiles;
	uint64_t formMisses;
	uint64_t flushReasons[2];
	uint64_t exits[5];
	uint64_t carefulSteps;
	uint64_t midSteps;
	uint64_t idleSkipped;
	// Where the last run ended: the next starts there unless the board took an interrupt in between.
	uint32_t runEnd;
	// The board's memory map (struct I960Board), copied for compiled code's loads and stores.
	const uint8_t* readPage[BOARD_PAGES];
	uint8_t* writePage[BOARD_PAGES];
	uint8_t burstPage[BOARD_PAGES];
};

// Returned by a helper for compiled code to leave with the state as the exact CPU left it (EXIT_EXACT).
#define JIT_EXACT (~1u)

enum MemKind {
	MEM_LOAD32,
	MEM_LOAD16,
	MEM_LOAD8,
	MEM_LOADS8,
	MEM_LOADS16,
	MEM_STORE32,
	MEM_STORE16,
	MEM_STORE8,
};

// Bytes moved by each kind of memory routine.
static inline int accessSize(int kind) {
	switch (kind) {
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

int codeKindOf(const struct Jit*, uint32_t address);
// The address of a word of code: its host pointer, for compiled code that reads a rewritten word as it
// runs.
const uint8_t* jitCodePointer(const struct Jit*, uint32_t address);

void jitRecordSite(struct Block*, uint32_t offset, uint32_t pc, uint32_t words);
// With ARQMDL_JIT_PERFMAP set, names generated code for perf in /tmp/perf-<pid>.map.
void jitNameCode(const void* start, const void* end, const char* name);
void jitNameBlock(const struct Block*, const void* bodyEnd, const void* cold, const void* end);
// A load or store compiled code couldn't make inline. Returns the value loaded; a stall leaves
// cpu->stalled set, for compiled code to leave by.
uint32_t jitSlowAccess(struct Jit*, int kind, uint32_t address, uint32_t value);

// Backend
bool backendInit(struct Jit*);
bool backendCompile(struct Jit*, struct Block*, struct Inst* insts, int count);
void backendPatchJump(uint8_t* site, const void* target);
// Called when the code memory is empty again (at start and after a flush); codeNext is where blocks
// begin.
void backendReset(struct Jit*);
// Whether the address is in the part of the code memory kept for cold code.
bool backendColdSide(const struct Jit*, const uint8_t* p);
// For jit-layout.h when the code memory is full: empties the slot whose compiled code is least in use
// and returns it, or NULL when none can go (then the caller flushes). Only called while compiling, when
// no compiled code is running.
uint8_t* jitReclaimSlot(struct Jit*);

bool jitStepOnly(const struct Inst*);

// Runtime helpers called from generated code
// Runs one instruction on the exact CPU: ~0 to go on after it, else the key it went to (a branch, an
// interrupt, a stall).
uint32_t jitHelperExecute(struct Jit*, uint32_t opcode, uint32_t address);
uint32_t jitHelperStepOne(struct Jit*, uint32_t pc);
enum {
	CAREFUL_RUN,
	CAREFUL_STEP,
	CAREFUL_LEAVE,
};
int jitHelperCareful(struct Jit*, int32_t cost, int deferrable, const struct Block*);
int jitHelperDeferred(struct Jit*, const struct Block*);
void jitHelperCodeWrite(struct Jit*, uint32_t address);

#endif
