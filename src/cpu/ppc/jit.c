/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "jit-internal.h"

#include <stdio.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "../../../arqulators/emit/codemem.h"

// The recompiler's machine-independent side, as arqGBA's jit.c: blocks and how they are found and
// linked, code written over, the run loop that switches between compiled code and the exact CPU,
// and the helpers compiled code calls. The backend in x64/ emits the code.
//
// What arqGBA's has that this doesn't yet, each a later step of docs/PPC-RECOMPILER-PLAN.md: careful
// copies (an event inside a block is stepped to by the exact CPU, as arqGBA does before a block has
// earned its copy), patchable words and forms (a store to a word compiled code covers drops the
// blocks over it), idle loops, the code memory's slots (a full code memory is emptied), the warm
// list, and stepping a block the first time it is met.

// Settings from the environment, read at the first jitInit: ARQMDL_PPC_JIT_STATS prints what the
// recompiler did at exit, ARQMDL_PPC_JIT_PERFMAP writes a perf map (arqGBA's ARMGBA_*).
static struct {
	bool read;
	bool stats;
	FILE* perfMap;
	// The instructions the exact CPU ran for compiled code, by primary opcode and extended opcode.
	uint64_t executed[64][1024];
	// Of those, mfspr's and mtspr's by SPR.
	uint64_t sprs[2][1024];
	// Slow accesses: little-endian, through the TLB, to the RAM or ROM (misaligned, or a store over
	// code), and the rest (the board's devices).
	uint64_t slowLe, slowTlb, slowTlbDevice, slowMemory, slowDevice;
	struct { uint32_t pa; uint32_t kind; uint64_t count; } devices[1024];
	uint64_t direct, indirect, misaligned;
	// Why probes failed: a forbidden instruction, an access idlePeek refused, no return in the steps,
	// the run ending or an exception, the two times round differing.
	uint64_t probeFail[5];
	struct { uint32_t pc; uint32_t reason; uint64_t count; } probeHeads[256];
	uint32_t refusedPa[4];
	int refusedSize[4];
	bool refusedStore[4];
	unsigned refusedNext;
} debug;

static void readDebugSettings(void) {
	if (debug.read) {
		return;
	}
	debug.read = true;
	debug.stats = getenv("ARQMDL_PPC_JIT_STATS") != NULL;
	if (getenv("ARQMDL_PPC_JIT_PERFMAP")) {
		char path[64];
		snprintf(path, sizeof(path), "/tmp/perf-%d.map", (int) getpid());
		debug.perfMap = fopen(path, "w");
	}
}

void jitNameCode(const void* start, const void* end, const char* name) {
	if (debug.perfMap) {
		fprintf(debug.perfMap, "%lx %lx %s\n", (unsigned long) (uintptr_t) start,
			(unsigned long) ((const uint8_t*) end - (const uint8_t*) start), name);
		fflush(debug.perfMap);
	}
}

void jitNameBlock(const struct Block* block, const void* end) {
	if (debug.perfMap) {
		char name[32];
		snprintf(name, sizeof(name), "ppc_%08x", block->pc);
		jitNameCode(block->entry, end, name);
	}
}

// ---- Translation, as the exact CPU's (ppc.inc's ppc_translate) BATs make it: the physical address
// of an access the BATs translate, or false (another BAT's fault, or no BAT: the exact CPU's).

static bool batTranslate(const uint32_t* bat, uint32_t ea, uint32_t msr, bool store, bool fetch, uint32_t* pa) {
	bool const pr = (msr & PPC_MSR_PR) != 0;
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
		if (pp == 0 || (store && !fetch && (pp & 1))) {
			return false;
		}
		*pa = (l & 0xfffe0000) | (ea & (bl | 0x1ffff));
		return true;
	}
	return false;
}

// ppc.inc's ppc_translate through the BATs alone: 1 with the physical address, 0 where a BAT matches
// but forbids the access (the exact CPU takes an exception), -1 where none matches.
static int batLookup(const uint32_t* bat, uint32_t ea, uint32_t msr, bool store, uint32_t* pa) {
	bool const pr = (msr & PPC_MSR_PR) != 0;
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
		if (pp == 0 || (store && (pp & 1))) {
			return 0;
		}
		*pa = (l & 0xfffe0000) | (ea & (bl | 0x1ffff));
		return 1;
	}
	return -1;
}

enum { XLATE_LOAD, XLATE_STORE, XLATE_FETCH };

// ppc.inc's ppc_translate through the segment registers and the TLB, where it neither raises an
// exception nor misses: the physical address, and (update) the TLB's order of use set as the exact
// CPU sets it. False, with nothing changed, where the exact CPU would take an exception; it then
// makes the access itself. (A BAT's translation is batTranslate's.)
static bool tlbTranslate(struct PPC* cpu, uint32_t ea, int kind, bool update, uint32_t* pa, unsigned* wayOut) {
	uint32_t const sr = cpu->sr[ea >> 28];
	if ((sr & 0x80000000) || (kind == XLATE_FETCH && (sr & 0x10000000))) {
		return false;
	}
	bool const pr = (cpu->msr & PPC_MSR_PR) != 0;
	uint32_t const key = (sr >> (pr ? 29 : 30)) & 1;
	uint32_t const tag = 0x80000000 | (sr & 0x00ffffff) << 7 | (ea >> 22 & 0x3f);
	unsigned const set = ea >> 12 & 31;
	struct PPCTlb* const tlb = kind == XLATE_FETCH ? cpu->itlb[set] : cpu->dtlb[set];
	uint32_t const page = ea >> 17 & 31;
	unsigned way;
	if (tlb[0].tag == tag && tlb[0].page == page) {
		way = 0;
	} else if (tlb[1].tag == tag && tlb[1].page == page) {
		way = 1;
	} else {
		return false;
	}
	uint32_t const rpa = tlb[way].rpa;
	uint32_t const pp = rpa & 3;
	if (key ? pp == 0 || (kind == XLATE_STORE && pp != 2) : kind == XLATE_STORE && pp == 3) {
		return false;
	}
	if (kind == XLATE_STORE && !(rpa & 0x80)) {
		return false;
	}
	if (update) {
		(kind == XLATE_FETCH ? cpu->itlbLru : cpu->dtlbLru)[set] = (uint8_t) (way ^ 1);
	}
	*pa = (rpa & 0xfffff000) | (ea & 0xfff);
	if (wayOut) {
		*wayOut = way;
	}
	return true;
}

static void clearTlbXlate(struct Jit* jit) {
	memset(jit->loadTlb, 0, sizeof(jit->loadTlb));
	memset(jit->storeTlb, 0, sizeof(jit->storeTlb));
}

// After an instruction the exact CPU ran: what it changed of tlbTranslate's answers is dropped from
// the TLB translations compiled code keeps. tlbld and tlbie change one set of the TLB (the EA's in
// rB), whose pages are two slots of the tables; mtsr and mtsrin, every page.
static void tlbChanged(struct Jit* jit) {
	uint32_t const op = jit->cpu->op;
	if (op >> 26 != 31) {
		return;
	}
	switch (op >> 1 & 0x3ff) {
	case 210: case 242:   // mtsr, mtsrin
		clearTlbXlate(jit);
		return;
	case 306: case 978: {   // tlbie, tlbld
		unsigned const set = jit->cpu->gpr[op >> 11 & 31] >> 12 & 31;
		for (unsigned slot = set; slot < DATA_XLATE_SIZE; slot += 32) {
			jit->loadTlb[slot].tag = 0;
			jit->storeTlb[slot].tag = 0;
		}
		return;
	}
	}
}

// Where the instruction at pc is fetched from, when compiled code may run it: untranslated, through
// an instruction BAT, or (*tlb set) through the TLB as it is now; and in the RAM or the ROM. A block
// fetched through the TLB translates its page at its entry as the exact CPU's fetch does (and leaves
// to the exact CPU when that would take an exception or give another page).
static bool fetchable(const struct Jit* jit, uint32_t pc, uint32_t msr, uint32_t* pa, bool* tlb) {
	struct PPC* cpu = jit->cpu;
	uint32_t a = pc;
	*tlb = false;
	if ((msr & PPC_MSR_IR) && !batTranslate(cpu->ibat, pc, msr, false, true, &a)) {
		if (!tlbTranslate(cpu, pc, XLATE_FETCH, false, &a, NULL)) {
			return false;
		}
		*tlb = true;
	}
	*pa = a;
	return a + 4 <= jit->board.ramSize || a >= jit->board.romBase;
}

static uint32_t codeWord(const struct Jit* jit, uint32_t pa) {
	const uint8_t* p = pa < jit->board.romBase ? jit->board.ram + pa : jit->board.rom + (pa - jit->board.romBase);
	return (uint32_t) p[0] << 24 | (uint32_t) p[1] << 16 | (uint32_t) p[2] << 8 | p[3];
}

static void clearXlate(struct Jit* jit) {
	memset(jit->loadXlate, 0, sizeof(jit->loadXlate));
	memset(jit->storeXlate, 0, sizeof(jit->storeXlate));
	memset(jit->loadTlb, 0, sizeof(jit->loadTlb));
	memset(jit->storeTlb, 0, sizeof(jit->storeTlb));
}

// ---- Blocks

static uint32_t hashBlock(uint32_t key) {
	return ((key ^ (key >> 16)) * 0x9E3779B1u >> 16) & (BLOCK_HASH_SIZE - 1);
}

static struct Block* findBlock(struct Jit* jit, uint32_t key) {
	for (struct Block* block = jit->hash[hashBlock(key)]; block; block = block->hashNext) {
		if (block->key == key) {
			return block;
		}
	}
	return NULL;
}

// Blocks from the RAM are listed by the pages they cover, so a store can find the blocks it lands in,
// and their words marked in the code map.
static void addPages(struct Jit* jit, struct Block* block) {
	uint32_t const stop = block->pa + 4 * (uint32_t) block->count;
	for (uint32_t page = block->pa >> PAGE_SHIFT; page <= (stop - 1) >> PAGE_SHIFT; ++page) {
		struct PageNode* node = malloc(sizeof(*node));
		node->block = block;
		node->next = jit->pages[page];
		jit->pages[page] = node;
	}
	for (uint32_t a = block->pa; a < stop; a += 4) {
		jit->codeMap[a >> 2] = CODE_MAP_BAKED;
		jit->codePages[a >> CODE_PAGE_SHIFT] = 1;
	}
}

// Points jumps into a block that is going away back at their stubs, which look the target up.
static void unlinkIncoming(struct Block* block) {
	for (struct Link* link = block->incoming; link; link = link->nextIncoming) {
		backendPatchJump(link->site, link->stub);
		link->to = NULL;
	}
	block->incoming = NULL;
}

static void removeOutgoing(struct Block* block) {
	for (int i = 0; i < block->outCount; ++i) {
		struct Link* link = &block->out[i];
		if (!link->to) {
			continue;
		}
		backendPatchJump(link->site, link->stub);
		struct Link** prev = &link->to->incoming;
		while (*prev && *prev != link) {
			prev = &(*prev)->nextIncoming;
		}
		if (*prev) {
			*prev = link->nextIncoming;
		}
		link->to = NULL;
	}
}

static void emptyLookup(struct Jit* jit, struct LookupEntry* entry) {
	entry->key = ~0u;
	entry->entry = jit->lookupMiss;
}

// Takes a block out of use. Its code stays where it is until the code memory is emptied, so compiled
// code that is running in it (a store over its own block) can still leave.
static void removeBlock(struct Jit* jit, struct Block* block) {
	if (!block->valid) {
		return;
	}
	block->valid = false;
	unlinkIncoming(block);
	removeOutgoing(block);
	struct LookupEntry* entry = &jit->lookup[lookupHash(block->key)];
	if (entry->key == block->key) {
		emptyLookup(jit, entry);
	}
	struct Block** prev = &jit->hash[hashBlock(block->key)];
	while (*prev && *prev != block) {
		prev = &(*prev)->hashNext;
	}
	if (*prev) {
		*prev = block->hashNext;
	}
	++jit->invalidations;
}

static void freeAll(struct Jit* jit) {
	for (struct Block* block = jit->allBlocks; block;) {
		struct Block* next = block->allNext;
		free(block->out);
		free(block);
		block = next;
	}
	jit->allBlocks = NULL;
	memset(jit->hash, 0, sizeof(jit->hash));
	for (uint32_t i = 0; i < jit->pageCount; ++i) {
		for (struct PageNode* node = jit->pages[i]; node;) {
			struct PageNode* next = node->next;
			free(node);
			node = next;
		}
		jit->pages[i] = NULL;
	}
}

void jitFlush(struct Jit* jit) {
	freeAll(jit);
	for (int i = 0; i < LOOKUP_SIZE; ++i) {
		emptyLookup(jit, &jit->lookup[i]);
	}
	memset(jit->codeMap, 0, jit->board.ramSize / 4);
	memset(jit->codePages, 0, sizeof(jit->codePages));
	clearXlate(jit);
	jit->codeNext = jit->codeStart;
	backendReset(jit);
	memset(jit->idleLoops, 0, sizeof(jit->idleLoops));
	jit->idleNewest = NULL;
	memset(jit->idleSpans, 0, sizeof(jit->idleSpans));
	memset(jit->idleHeads, 0, sizeof(jit->idleHeads));
	memset(jit->idleRejected, 0, sizeof(jit->idleRejected));
	++jit->flushes;
}

void jitStateLoaded(struct Jit* jit) {
	jitFlush(jit);
	memcpy(jit->ibat, jit->cpu->ibat, sizeof(jit->ibat));
	memcpy(jit->dbat, jit->cpu->dbat, sizeof(jit->dbat));
	jit->steps = 0;
	jit->stepping = false;
}

// ---- Code written over

const uint8_t* jitCodePages(struct Jit* jit) {
	return jit->codePages;
}

// Makes compiled code leave at its next check (every instruction that calls out is followed by one):
// the run ends where it is.
static void yield(struct Jit* jit) {
	if (jit->jitRunning) {
		jit->runEnd = jit->baseIcount - jit->cpu->icount;
	}
}

static void removeBlocks(struct Jit* jit, uint32_t start, uint32_t stop) {
	for (uint32_t page = start >> PAGE_SHIFT; page <= (stop - 1) >> PAGE_SHIFT && page < jit->pageCount; ++page) {
		for (struct PageNode* node = jit->pages[page]; node; node = node->next) {
			struct Block* block = node->block;
			if (block->valid && block->pa < stop && block->pa + 4 * (uint32_t) block->count > start) {
				removeBlock(jit, block);
			}
		}
	}
}

void jitCodeWritten(struct Jit* jit, uint32_t address, int size) {
	uint32_t const from = address & ~3u, to = (address + (uint32_t) size + 3) & ~3u;
	bool hit = false;
	for (uint32_t a = from; a < to && a < jit->board.ramSize; a += 4) {
		if (jit->codeMap[a >> 2]) {
			jit->codeMap[a >> 2] = 0;
			hit = true;
		}
	}
	if (hit) {
		removeBlocks(jit, from, to);
		yield(jit);
	}
}

void jitInvalidate(struct Jit* jit, uint32_t address, uint32_t size) {
	if (!size || address >= jit->board.ramSize) {
		return;
	}
	uint32_t const stop = address + size > jit->board.ramSize ? jit->board.ramSize : address + size;
	removeBlocks(jit, address & ~3u, (stop + 3) & ~3u);
	yield(jit);
}

// ---- Compiling

static void registerBlock(struct Jit* jit, struct Block* block) {
	uint32_t const h = hashBlock(block->key);
	block->hashNext = jit->hash[h];
	jit->hash[h] = block;
	block->allNext = jit->allBlocks;
	jit->allBlocks = block;
	struct LookupEntry* entry = &jit->lookup[lookupHash(block->key)];
	entry->key = block->key;
	entry->entry = block->entry;
	if (block->ram) {
		addPages(jit, block);
	}
}

static void idleSpan(struct Jit* jit, const struct Block* block, const struct Inst* last);

// A block from pc on, at physical address pa: instructions up to a branch, the end of the 4 KB page
// (the exact CPU translates its fetch again in the next), or MAX_BLOCK_INSTS.
static struct Block* compileBlock(struct Jit* jit, uint32_t pc, uint32_t msr, uint32_t pa, bool tlb) {
	struct Inst insts[MAX_BLOCK_INSTS];
	int count = 0;
	bool const ram = pa < jit->board.romBase;
	uint32_t at = pc;
	while (count < MAX_BLOCK_INSTS) {
		if (count && !(at & 0xfff)) {
			break;
		}
		uint32_t const p = pa + (at - pc);
		if (ram && p + 4 > jit->board.ramSize) {
			break;
		}
		decodeInst(&insts[count], at, codeWord(jit, p));
		if ((insts[count].kind == I_FARITH && !jit->board.fpExecute) ||
		    (insts[count].kind == I_TIME && jit->board.trace)) {
			insts[count].kind = I_EXECUTE;
			insts[count].cost = 0;
		}
		++count;
		at += 4;
		if (instEndsBlock(&insts[count - 1])) {
			break;
		}
	}
	if (!count) {
		return NULL;
	}
	struct Block* block = calloc(1, sizeof(*block));
	block->key = blockKey(pc, msr);
	block->pc = pc;
	block->end = at;
	block->pa = pa;
	block->ram = ram;
	block->tlb = tlb;
	block->count = count;
	block->valid = true;
	block->idleHead = jitIsIdleHead(jit, block->key);
	codeMemWrite();
	bool const compiled = backendCompile(jit, block, insts, count);
	codeMemRun();
	if (!compiled) {
		free(block->out);
		free(block);
		jit->flushRequested = true;
		return NULL;
	}
	++jit->compiled;
	registerBlock(jit, block);
	idleSpan(jit, block, &insts[count - 1]);
	return block;
}

// The block for pc, made under the translation the fetch has now: one made under another (a page
// mapped elsewhere since) is taken away.
static struct Block* getBlock(struct Jit* jit, uint32_t pc, uint32_t msr, uint32_t pa, bool tlb) {
	struct Block* block = findBlock(jit, blockKey(pc, msr));
	if (block && block->valid) {
		if (block->pa == pa && block->tlb == tlb) {
			return block;
		}
		removeBlock(jit, block);
	}
	return compileBlock(jit, pc, msr, pa, tlb);
}

static void linkExit(struct Jit* jit, struct Link* link, struct Block* target) {
	(void) jit;
	if (link->to || !link->from->valid || !target->valid) {
		return;
	}
	backendPatchJump(link->site, link->near && target->entryNear ? target->entryNear : target->entry);
	link->to = target;
	link->nextIncoming = target->incoming;
	target->incoming = link;
}

// ---- The run loop

static bool asyncPending(const struct PPC* cpu) {
	return cpu->edges || ((cpu->lines || cpu->decPending) && (cpu->msr & PPC_MSR_EE));
}

// Whether the exact CPU's next instruction must be its own (ppcStep's checks before an instruction,
// and what compiled code doesn't do: tracing, breakpoints, little-endian mode).
static bool exactNext(const struct PPC* cpu) {
	return cpu->cycles >= cpu->decZero || asyncPending(cpu) || ((cpu->msr & PPC_MSR_POW) && (cpu->hid0 & 0x00e00000)) ||
		(cpu->msr & (PPC_MSR_SE | PPC_MSR_BE | PPC_MSR_LE)) || (cpu->iabr & 2);
}

static void stepInstruction(struct Jit* jit) {
	++jit->stepped;
	jit->board.step();
	tlbChanged(jit);
}

// ---- Idle loops that span blocks and calls (struct IdleLoop), as arqGBA's: the exact CPU goes round
// one twice to learn it, and later arrivals at its start in the same state skip the times round
// before the run ends. Within a run nothing but the CPU changes memory or the registers idlePeek
// reads (the board's devices run between runs), so each time round goes as the one before.

static bool idleOverlaps(const struct IdleAccess* a, uint32_t address, int size) {
	return address < a->address + (uint32_t) a->size && a->address < address + (uint32_t) size;
}

// Each time round's loads and stores, in order; the two times round must match. Loads only from what
// idlePeek reads, stores only to the RAM.
void jitIdleAccess(struct Jit* jit, uint32_t pa, int size, uint64_t value, bool store) {
	if (!jit->idleLap || jit->idleBad) {
		return;
	}
	uint64_t peek;
	if (store ? (uint64_t) pa + (uint64_t) size > jit->board.ramSize : !jit->board.idlePeek(pa, size, &peek)) {
		if (debug.stats) {
			unsigned const r = debug.refusedNext++ & 3;
			debug.refusedPa[r] = pa;
			debug.refusedSize[r] = size;
			debug.refusedStore[r] = store;
		}
		jit->idleBad = true;
		return;
	}
	int const lap = jit->idleLap - 1;
	if (jit->idleAccesses[lap] == IDLE_ACCESSES) {
		jit->idleBad = true;
		return;
	}
	if (size < 8) {
		value &= (1ull << (size * 8)) - 1;
	}
	jit->idleAccess[lap][jit->idleAccesses[lap]++] = (struct IdleAccess) { pa, size, value, store };
}

// From the second time round: what it reads without having stored it first, to check on arrival.
static bool idleSummarize(struct Jit* jit, struct IdleLoop* loop) {
	const struct IdleAccess* log = jit->idleAccess[1];
	int const count = jit->idleAccesses[1];
	loop->reads = 0;
	for (int i = 0; i < count; ++i) {
		if (log[i].store) {
			continue;
		}
		bool own = false;
		for (int w = 0; w < i && !own; ++w) {
			own = log[w].store && idleOverlaps(&log[w], log[i].address, log[i].size);
		}
		if (own) {
			continue;
		}
		if (loop->reads == IDLE_READS) {
			return false;
		}
		loop->read[loop->reads++] = log[i];
	}
	loop->accesses = count;
	memcpy(loop->access, log, (size_t) count * sizeof(*log));
	return true;
}

static void idleCapture(const struct Jit* jit, struct IdleState* s) {
	const struct PPC* cpu = jit->cpu;
	memset(s, 0, sizeof(*s));
	s->pc = cpu->pc;
	s->msr = cpu->msr;
	memcpy(s->gpr, cpu->gpr, sizeof(s->gpr));
	memcpy(s->tgpr, cpu->tgpr, sizeof(s->tgpr));
	memcpy(s->fpr, cpu->fpr, sizeof(s->fpr));
	s->cr = cpu->cr;
	s->xer = cpu->xer;
	s->lr = cpu->lr;
	s->ctr = cpu->ctr;
	s->fpscr = cpu->fpscr;
	uint32_t const gap = cpu->insn - cpu->crInsn;
	s->crGap = gap < 2 ? gap : 2;
	s->reserveAddr = cpu->reserved ? cpu->reserveAddr : 0;
	s->reserved = cpu->reserved;
	memcpy(s->itlbLru, cpu->itlbLru, sizeof(s->itlbLru));
	memcpy(s->dtlbLru, cpu->dtlbLru, sizeof(s->dtlbLru));
	// The fetch's page as the fetch at pc leaves it, with (through the TLB) the TLB's order of use
	// for its set as that fetch sets it where it translates: the next instruction run, after a skip
	// too (which leaves at least one to run before the run ends), brings the CPU to that.
	uint32_t pa;
	bool tlb;
	if (fetchable(jit, cpu->pc, cpu->msr, &pa, &tlb)) {
		s->fetchValid = 1;
		s->fetchPageEa = cpu->pc & ~0xfffu;
		s->fetchPagePa = pa & ~0xfffu;
		unsigned way;
		if (tlb && tlbTranslate(jit->cpu, cpu->pc, XLATE_FETCH, false, &pa, &way)) {
			s->itlbLru[cpu->pc >> 12 & 31] = (uint8_t) (way ^ 1);
		}
	} else {
		s->fetchValid = cpu->fetchValid;
		if (cpu->fetchValid) {
			s->fetchPageEa = cpu->fetchPageEa;
			s->fetchPagePa = cpu->fetchPagePa;
		}
	}
	s->lines = cpu->lines;
	s->edges = cpu->edges;
	s->decPending = cpu->decPending;
}

static uint32_t idleHash(const struct IdleState* s) {
	const uint8_t* bytes = (const uint8_t*) s;
	uint32_t h = 2166136261u;
	for (size_t i = 0; i < sizeof(*s); i += 4) {
		uint32_t w;
		memcpy(&w, bytes + i, 4);
		h = (h ^ w) * 16777619u;
	}
	return h;
}

// The cycles left in the run: to its end, or to the decrementer's next underflow.
static int64_t idleRoom(const struct PPC* cpu) {
	int64_t room = cpu->icount;
	if ((int64_t) (cpu->decZero - cpu->cycles) < room) {
		room = (int64_t) (cpu->decZero - cpu->cycles);
	}
	return room;
}

// Skips the times round that end before the run does: their accesses are accounted, their stores
// made, and their cycles and instructions counted.
static void idleSkip(struct Jit* jit, const struct IdleLoop* loop) {
	struct PPC* cpu = jit->cpu;
	int64_t const room = idleRoom(cpu);
	if (room <= loop->period) {
		return;
	}
	int64_t const times = (room - 1) / loop->period;
	for (int i = 0; i < loop->accesses; ++i) {
		const struct IdleAccess* a = &loop->access[i];
		jit->board.idleRepeat(a->address, a->size, a->store, a->value, (uint64_t) times);
	}
	int64_t const add = times * loop->period;
	uint32_t const insns = (uint32_t) times * loop->insns;
	cpu->cycles += (uint64_t) add;
	cpu->icount -= (int32_t) add;
	cpu->insn += insns;
	// The last CR write is where it was in the last time round, or still before the loop.
	if (loop->crWritten) {
		cpu->crInsn = cpu->insn - loop->crGap;
	}
	++jit->idleSkips;
	jit->idleSkippedCycles += (uint64_t) add;
}

// Instructions a time round may not have: those that change the translation, the MSR or the caches,
// raise or return from exceptions, reserve or talk to other devices, and those that read the time
// (the time base and the decrementer), which a probe can't see change.
static bool idleForbidden(const struct Inst* in) {
	if (in->kind != I_EXECUTE && in->kind != I_TRAP && in->kind != I_TIME &&
	    !(in->kind == I_SPR && in->op == SPR_MTSPR)) {
		return false;
	}
	uint32_t const op = in->opcode >> 26, xo = (in->opcode >> 1) & 0x3ff;
	uint32_t const spr = ((in->opcode >> 16) & 0x1f) | ((in->opcode >> 6) & 0x3e0);
	if (op == 31 && (xo == 371 || (xo == 339 && (spr == 22 || spr == 268 || spr == 269)))) {
		return true;
	}
	switch (op) {
	case 3:   // twi
	case 17:  // sc
	case 19:  // rfi
		return true;
	case 31:
		switch (xo) {
		case 4: case 20: case 86: case 146: case 150: case 210: case 242: case 306: case 310: case 438: case 467:
		case 470: case 566: case 978: case 982: case 1010: case 1014:
			return true;
		}
		return false;
	}
	return false;
}

// Goes round from here twice with the exact CPU; it's a loop if the two times round match. A loop
// can leave the state it arrived in for good in its first time round (its loads set the TLB's order
// of use as the code before it didn't), so back at the start in another state the first time round
// begins again from there, a few times at most.
static void idleProbe(struct Jit* jit, const struct IdleState* arrival) {
	struct PPC* cpu = jit->cpu;
	struct IdleState base = *arrival;
	const struct IdleState* const start = &base;
	int restarts = 0;
	uint64_t from = cpu->cycles;
	uint32_t insnFrom = cpu->insn;
	int64_t period = 0;
	uint32_t insns = 0, crGap = 0;
	bool crWritten = false;
	struct IdleState now;
	++jit->idleProbes;
	jit->idleLap = 1;
	jit->idleAccesses[0] = 0;
	jit->idleAccesses[1] = 0;
	jit->idleBad = false;
	*jit->board.idleProbing = true;
	bool found = false, forbidden = false, ended = false, returned = false;
	for (int i = 0; i < IDLE_PROBE_STEPS && !jit->idleBad; ++i) {
		uint32_t pa;
		bool tlb;
		if (cpu->icount <= 0 || exactNext(cpu) || !fetchable(jit, cpu->pc, cpu->msr, &pa, &tlb)) {
			ended = true;
			break;
		}
		struct Inst in;
		decodeInst(&in, cpu->pc, codeWord(jit, pa));
		if (idleForbidden(&in)) {
			jit->idleBad = true;
			forbidden = true;
			break;
		}
		stepInstruction(jit);
		if (cpu->msr != start->msr || cpu->halted) {
			ended = true;
			break;
		}
		if (cpu->pc != start->pc) {
			continue;
		}
		idleCapture(jit, &now);
		if (memcmp(&now, start, sizeof(now))) {
			if (jit->idleLap == 1 && restarts < IDLE_RESTARTS && now.msr == start->msr) {
				++restarts;
				base = now;
				from = cpu->cycles;
				insnFrom = cpu->insn;
				jit->idleAccesses[0] = 0;
			}
			continue;
		}
		if (jit->idleLap == 1) {
			period = (int64_t) (cpu->cycles - from);
			insns = cpu->insn - insnFrom;
			from = cpu->cycles;
			insnFrom = cpu->insn;
			jit->idleLap = 2;
			continue;
		}
		crWritten = cpu->crInsn - insnFrom < insns;
		crGap = cpu->insn - cpu->crInsn;
		returned = true;
		found = !jit->idleBad && (int64_t) (cpu->cycles - from) == period && cpu->insn - insnFrom == insns &&
			jit->idleAccesses[0] == jit->idleAccesses[1];
		for (int a = 0; a < jit->idleAccesses[0] && found; ++a) {
			const struct IdleAccess* x = &jit->idleAccess[0][a];
			const struct IdleAccess* y = &jit->idleAccess[1][a];
			found = x->address == y->address && x->value == y->value && x->size == y->size && x->store == y->store;
		}
		break;
	}
	if (debug.stats && !found) {
		int const reason = forbidden ? 0 : jit->idleBad ? 1 : ended ? 3 : jit->idleLap == 2 && returned ? 4 : 2;
		++debug.probeFail[reason];
		unsigned h = (start->pc * 2654435761u) >> 24;
		for (int probe = 0; probe < 8; ++probe, h = (h + 1) & 255) {
			if (!debug.probeHeads[h].count || (debug.probeHeads[h].pc == start->pc && debug.probeHeads[h].reason == (uint32_t) reason)) {
				debug.probeHeads[h].pc = start->pc;
				debug.probeHeads[h].reason = (uint32_t) reason;
				++debug.probeHeads[h].count;
				break;
			}
		}
	}
	*jit->board.idleProbing = false;
	jit->idleLap = 0;
	uint32_t const hash = idleHash(arrival);
	unsigned const slot = hash & 255;
	if (!found || period <= 0) {
		if (jit->idleSeen[slot].fails < 6) {
			++jit->idleSeen[slot].fails;
		}
		jit->idleSeen[slot].wait = (uint8_t) ((1 << jit->idleSeen[slot].fails) - 1);
		return;
	}
	struct IdleLoop* loop = &jit->idleLoops[jit->idleNext];
	if (!idleSummarize(jit, loop)) {
		loop->valid = false;
		return;
	}
	jit->idleNewest = loop;
	++jit->idleFound;
	jit->idleSeen[slot].fails = 0;
	jit->idleNext = (jit->idleNext + 1) % IDLE_LOOPS;
	loop->valid = true;
	loop->start = *start;
	loop->period = (int32_t) period;
	loop->insns = insns;
	loop->crWritten = crWritten;
	loop->crGap = crGap;
}

bool jitIsIdleHead(const struct Jit* jit, uint32_t key) {
	for (int i = 0; i < IDLE_HEADS; ++i) {
		if (jit->idleHeads[i].key == key) {
			return true;
		}
	}
	return false;
}

// When recompiled, a block takes on or drops the start of an idle loop's head.
static void idleRecompile(struct Jit* jit, uint32_t key) {
	struct Block* block = findBlock(jit, key);
	if (block) {
		removeBlock(jit, block);
	}
}

// Counts a probe or a skip at a head; one that keeps probing without ever skipping stops being a
// head.
static void idleHeadCount(struct Jit* jit, uint32_t key, bool probe) {
	for (int i = 0; i < IDLE_HEADS; ++i) {
		if (jit->idleHeads[i].key != key) {
			continue;
		}
		if (!probe) {
			++jit->idleHeads[i].skips;
		} else if (++jit->idleHeads[i].probes >= IDLE_GIVE_UP && !jit->idleHeads[i].skips) {
			jit->idleHeads[i].key = 0;
			jit->idleRejected[jit->idleRejectedNext] = key;
			jit->idleRejectedNext = (jit->idleRejectedNext + 1) % IDLE_HEADS;
			idleRecompile(jit, key);
		}
		return;
	}
}

// A block ending in a branch back to an earlier address: a loop that may be idle. (arqGBA's take an
// unconditional branch only; the PowerPC's loops end in a conditional one.)
static void idleSpan(struct Jit* jit, const struct Block* block, const struct Inst* last) {
	if ((last->kind != I_B && last->kind != I_BC) || last->link || last->target >= last->address ||
		last->address - last->target > IDLE_SPAN_BYTES) {
		return;
	}
	uint32_t const head = last->target | (block->key & 3);
	for (int i = 0; i < IDLE_SPANS; ++i) {
		if (jit->idleSpans[i].head == head) {
			return;
		}
	}
	jit->idleSpans[jit->idleSpanNext].head = head;
	jit->idleSpans[jit->idleSpanNext].end = last->address | (block->key & 3);
	jit->idleSpans[jit->idleSpanNext].hits = 0;
	jit->idleSpans[jit->idleSpanNext].frame = 0;
	jit->idleSpanNext = (jit->idleSpanNext + 1) % IDLE_SPANS;
}

// Called when a run ended in compiled code at key. If that happens often enough in a frame within a
// loop's span, its head becomes an idle head, replacing the one that has skipped least.
static void idleNote(struct Jit* jit, uint32_t key) {
	int found = -1;
	for (int i = 0; i < IDLE_SPANS; ++i) {
		uint32_t const head = jit->idleSpans[i].head;
		if (head && key >= head && key <= jit->idleSpans[i].end && (key & 3) == (head & 3)) {
			found = i;
			break;
		}
	}
	if (found < 0) {
		return;
	}
	uint64_t const frame = *jit->board.frame;
	if (jit->idleSpans[found].frame != frame) {
		jit->idleSpans[found].frame = frame;
		jit->idleSpans[found].hits = 0;
	}
	uint32_t const head = jit->idleSpans[found].head;
	if (++jit->idleSpans[found].hits != IDLE_NOMINATE || jitIsIdleHead(jit, head)) {
		return;
	}
	for (int i = 0; i < IDLE_HEADS; ++i) {
		if (jit->idleRejected[i] == head) {
			return;
		}
	}
	int slot = 0;
	for (int i = 1; i < IDLE_HEADS; ++i) {
		if (jit->idleHeads[i].skips < jit->idleHeads[slot].skips) {
			slot = i;
		}
	}
	uint32_t const old = jit->idleHeads[slot].key;
	jit->idleHeads[slot].key = head;
	jit->idleHeads[slot].probes = 0;
	jit->idleHeads[slot].skips = 0;
	if (old) {
		idleRecompile(jit, old);
	}
	idleRecompile(jit, head);
}

// At a known idle loop's start (only, if given, that loop) with what it reads unchanged, skips ahead.
static bool idleMatch(struct Jit* jit, const struct IdleState* now, const struct IdleLoop* only) {
	for (int i = 0; i < IDLE_LOOPS; ++i) {
		const struct IdleLoop* loop = &jit->idleLoops[i];
		if ((only && loop != only) || !loop->valid || loop->start.pc != now->pc || memcmp(now, &loop->start, sizeof(*now))) {
			continue;
		}
		bool same = true;
		for (int r = 0; r < loop->reads && same; ++r) {
			uint64_t value;
			same = jit->board.idlePeek(loop->read[r].address, loop->read[r].size, &value) &&
				value == loop->read[r].value;
		}
		if (same) {
			idleSkip(jit, loop);
			return true;
		}
	}
	return false;
}

// Called at an idle head compiled code is about to run from. At a known idle loop's start, skips
// ahead; at an unknown place, probes, unless probes there keep failing. Returns whether the CPU
// moved on.
static bool idleCheck(struct Jit* jit) {
	struct PPC* cpu = jit->cpu;
	if (idleRoom(cpu) < IDLE_MIN_ROOM || exactNext(cpu) || !jit->board.idlePeek) {
		return false;
	}
	uint32_t const key = blockKey(cpu->pc, cpu->msr);
	struct IdleState now;
	idleCapture(jit, &now);
	if (idleMatch(jit, &now, NULL)) {
		idleHeadCount(jit, key, false);
		return false;
	}
	uint32_t const hash = idleHash(&now);
	unsigned const slot = hash & 255;
	if (jit->idleSeen[slot].hash != hash) {
		jit->idleSeen[slot].hash = hash;
		jit->idleSeen[slot].wait = 0;
		jit->idleSeen[slot].fails = 0;
		return false;
	}
	if (jit->idleSeen[slot].wait) {
		--jit->idleSeen[slot].wait;
		return false;
	}
	idleHeadCount(jit, key, true);
	jit->idleNewest = NULL;
	idleProbe(jit, &now);
	// A probe that found the loop ends at its start, two times round on: the times round left in the
	// run go as any arrival there would skip them.
	if (jit->idleNewest && idleRoom(cpu) >= IDLE_MIN_ROOM && !exactNext(cpu)) {
		idleCapture(jit, &now);
		if (idleMatch(jit, &now, jit->idleNewest)) {
			idleHeadCount(jit, key, false);
		}
	}
	return true;
}

void jitRunLoop(struct Jit* jit) {
	struct PPC* cpu = jit->cpu;
	++jit->events;
	while (cpu->icount > 0 && !cpu->halted) {
		if (jit->flushRequested) {
			jit->flushRequested = false;
			jitFlush(jit);
		}
		// Blocks and data translations are made under the BATs as they were: a change takes them away.
		if (memcmp(cpu->ibat, jit->ibat, sizeof(jit->ibat))) {
			memcpy(jit->ibat, cpu->ibat, sizeof(jit->ibat));
			jitFlush(jit);
		}
		if (memcmp(cpu->dbat, jit->dbat, sizeof(jit->dbat))) {
			memcpy(jit->dbat, cpu->dbat, sizeof(jit->dbat));
			clearXlate(jit);
		}
		if (jit->stepping && cpu->cycles >= jit->stepUntil) {
			jit->stepping = false;
		}
		uint32_t const pc = cpu->pc, msr = cpu->msr;
		uint32_t pa;
		bool tlb;
		if (jit->steps || jit->stepping || exactNext(cpu) || !fetchable(jit, pc, msr, &pa, &tlb)) {
			if (jit->steps) {
				--jit->steps;
			}
			stepInstruction(jit);
			continue;
		}
		uint32_t const key = blockKey(pc, msr);
		struct LookupEntry* cached = &jit->lookup[lookupHash(key)];
		// (With translation on, the block found is checked against the translation.)
		void* entry = cached->key == key && !(msr & PPC_MSR_IR) ? cached->entry : NULL;
		if (!entry) {
			struct Block* block = getBlock(jit, pc, msr, pa, tlb);
			if (!block) {
				stepInstruction(jit);
				continue;
			}
			entry = block->entry;
		}
		// The run ends at the last cycle left, or before the decrementer's next underflow, which the
		// exact CPU looks for before each instruction.
		int64_t end = cpu->icount;
		if ((int64_t) (cpu->decZero - cpu->cycles) < end) {
			end = (int64_t) (cpu->decZero - cpu->cycles);
		}
		jit->runEnd = (int32_t) end;
		jit->baseIcount = cpu->icount;
		jit->baseCycles = cpu->cycles;
		jit->jitRunning = true;
		int reason = jit->enter(cpu, entry);
		jit->jitRunning = false;
		jitSettleFprf(jit);
		++jit->exits[reason];
		uint32_t const next = jit->exitPc;
		if (reason != EXIT_EXACT) {
			cpu->pc = cpu->npc = next;
		}
		switch (reason) {
		case EXIT_CHECK:
			// A check stops before the event it saw; the exact CPU runs until that event has happened.
			jit->stepUntil = jit->baseCycles + (uint64_t) (int64_t) jit->runEnd;
			jit->stepping = true;
			jit->steps = 1;
			idleNote(jit, blockKey(next, cpu->msr));
			break;
		case EXIT_IDLE:
			jit->idleHeadEvents = jit->events;
			idleCheck(jit);
			break;
		case EXIT_STEP:
			jit->steps = 1;
			break;
		case EXIT_LOOKUP: {
			// Another block took its slot, so it takes the slot back.
			struct Block* target = findBlock(jit, blockKey(next, cpu->msr));
			if (target && target->valid) {
				struct LookupEntry* e = &jit->lookup[lookupHash(target->key)];
				e->key = target->key;
				e->entry = target->entry;
			}
			break;
		}
		case EXIT_LINK: {
			struct Link* link = jit->exitLink;
			uint32_t tpa;
			bool ttlb;
			if (!jit->flushRequested && link->from->valid && fetchable(jit, next, cpu->msr, &tpa, &ttlb)) {
				struct Block* target = getBlock(jit, next, cpu->msr, tpa, ttlb);
				if (target && !jit->flushRequested) {
					linkExit(jit, link, target);
				}
			}
			break;
		}
		}
	}
}

// ---- Helpers called from compiled code

// FPSCR[FPRF] from the last result left for it (struct Jit's fprfOf): ppcfpu.inc's ppc_fastFprf.
void jitSettleFprf(struct Jit* jit) {
	uint64_t const b = jit->fprfOf;
	if (b == FPRF_SETTLED) {
		return;
	}
	uint32_t const negative = (uint32_t) (b >> 63);
	uint32_t const c = b << 1 ? 4u << negative : 2u | negative << 4;
	jit->cpu->fpscr = (jit->cpu->fpscr & ~(uint32_t) FPSCR_FPRF) | c << 12;
	jit->fprfOf = FPRF_SETTLED;
}

void jitFpExecute(struct Jit* jit, uint32_t op) {
	jitSettleFprf(jit);
	jit->board.fpExecute(op);
}

uint64_t jitSlowAccess(struct Jit* jit, int kind, uint32_t address, uint64_t value) {
	struct PPC* cpu = jit->cpu;
	uint64_t const invalidations = jit->invalidations;
	uint64_t v = value;
	++jit->slowAccesses;
	if (debug.stats) {
		uint32_t a = address;
		if (cpu->msr & PPC_MSR_LE) {
			++debug.slowLe;
		} else if ((cpu->msr & PPC_MSR_DR) && !batTranslate(cpu->dbat, address, cpu->msr, kind >= MEM_STORE32, false, &a)) {
			unsigned way;
			if (tlbTranslate(cpu, address, kind >= MEM_STORE32 ? XLATE_STORE : XLATE_LOAD, false, &a, &way) &&
				a >= jit->board.ramSize && a < jit->board.romBase) {
				++debug.slowTlbDevice;
			} else {
				++debug.slowTlb;
			}
		} else if (a < jit->board.ramSize || a >= jit->board.romBase) {
			++debug.slowMemory;
		} else {
			++debug.slowDevice;
		}
	}
	// An aligned access in big-endian mode whose translation takes no exception goes straight to the
	// bus, translated as the exact CPU translates it (the TLB's order of use set as its hit sets it),
	// without the exact CPU's exception handling; anything else is the exact CPU's.
	int const size = accessSize(kind);
	bool const store = kind >= MEM_STORE32;
	uint32_t pa = address;
	bool direct = false;
	if (!(cpu->msr & PPC_MSR_LE) && !(address & (uint32_t) (size - 1))) {
		if (!(cpu->msr & PPC_MSR_DR)) {
			direct = true;
		} else {
			int const bat = batLookup(cpu->dbat, address, cpu->msr, store, &pa);
			direct = bat > 0 || (bat < 0 && tlbTranslate(cpu, address, store ? XLATE_STORE : XLATE_LOAD, true, &pa, NULL));
		}
	}
	if (debug.stats) {
		++*(direct ? &debug.direct : (address & (uint32_t) (size - 1)) ? &debug.misaligned : &debug.indirect);
	}
	if (debug.stats && direct && pa >= jit->board.ramSize && pa < jit->board.romBase) {
		uint32_t const region = pa & 0xffff0000u;
		unsigned h = (region * 2654435761u) >> 22;
		for (int probe = 0; probe < 16; ++probe, h = (h + 1) & 1023) {
			if (!debug.devices[h].count || (debug.devices[h].pa == region && debug.devices[h].kind == (uint32_t) kind)) {
				debug.devices[h].pa = region;
				debug.devices[h].kind = (uint32_t) kind;
				++debug.devices[h].count;
				break;
			}
		}
	}
	if (direct) {
		jit->board.physAccess(kind, pa, &v);
		jit->accessFault = 0;
	} else {
		jit->accessFault = jit->board.access(kind, address, &v);
		if (jit->accessFault) {
			return 0;
		}
	}
	// A data BAT's translation is kept for compiled code to make itself next time.
	if ((cpu->msr & (PPC_MSR_DR | PPC_MSR_LE)) == PPC_MSR_DR && batTranslate(cpu->dbat, address, cpu->msr, store, false, &pa)) {
		struct DataXlate* x = &(store ? jit->storeXlate : jit->loadXlate)[(address >> 17) & (DATA_XLATE_SIZE - 1)];
		x->tag = (address & 0xfffe0000) | (cpu->msr >> 13 & 2) | 1;
		x->delta = pa - address;
	} else if ((cpu->msr & (PPC_MSR_DR | PPC_MSR_LE)) == PPC_MSR_DR) {
		unsigned way;
		if (tlbTranslate(cpu, address, store ? XLATE_STORE : XLATE_LOAD, false, &pa, &way)) {
			struct TlbXlate* x = &(store ? jit->storeTlb : jit->loadTlb)[(address >> 12) & (DATA_XLATE_SIZE - 1)];
			x->tag = (address & 0xfffff000) | (cpu->msr >> 13 & 2) | 1;
			x->delta = (pa & 0xfffff000) - (address & 0xfffff000);
			x->lruOffset = (uint32_t) offsetof(struct PPC, dtlbLru) + (address >> 12 & 31);
			x->lruValue = way ^ 1;
		}
	}
	// An interrupt the access raised is taken before the next instruction, and code it wrote over
	// is compiled again.
	if (asyncPending(cpu) || invalidations != jit->invalidations) {
		yield(jit);
	}
	return v;
}

uint64_t jitDeviceAccess(struct Jit* jit, int kind, uint32_t pa, uint64_t value) {
	uint64_t const invalidations = jit->invalidations;
	uint64_t v = value;
	++jit->deviceAccesses;
	jit->board.physAccess(kind, pa, &v);
	jit->accessFault = 0;
	if (asyncPending(jit->cpu) || invalidations != jit->invalidations) {
		yield(jit);
	}
	return v;
}

// A block fetched through the TLB, entered where the exact CPU's fetch has another page (or none):
// its fetch's translation of pc (ppc_fetch's), nonzero where that would take an exception (the
// exact CPU then fetches it itself).
int jitFetchPage(struct Jit* jit, uint32_t pc) {
	struct PPC* cpu = jit->cpu;
	uint32_t pa;
	if (!tlbTranslate(cpu, pc, XLATE_FETCH, true, &pa, NULL)) {
		return 1;
	}
	cpu->fetchPageEa = pc & ~0xfffu;
	cpu->fetchPagePa = pa & ~0xfffu;
	cpu->fetchValid = true;
	return 0;
}

// A read of the time base or the decrementer (mftb, mfspr of DEC), which waiting loops make over and
// over: what the exact CPU does for it, without its fetch and decode, where its fetch would find its
// page translated and nothing would be done before it (and nothing is tracing).
static bool timeRead(struct Jit* jit, uint32_t op) {
	struct PPC* cpu = jit->cpu;
	if (op >> 26 != 31 || jit->board.trace || exactNext(cpu) || !cpu->fetchValid ||
		cpu->fetchPageEa != (cpu->pc & ~0xfffu)) {
		return false;
	}
	unsigned const xo = op >> 1 & 0x3ff, spr = (op >> 16 & 0x1f) | (op >> 6 & 0x3e0);
	uint32_t value;
	if (xo == 339 && spr == 22 && !(cpu->msr & PPC_MSR_PR)) {
		int64_t const d = (int64_t) (cpu->cycles - cpu->decZero);
		int64_t const div = cpu->tbDivider;
		int64_t const ticks = d >= 0 ? d / div : -((-d + div - 1) / div);
		value = (uint32_t) (-1 - ticks);
	} else if (xo == 371 && (spr == 268 || spr == 269)) {
		uint64_t const tb = cpu->tbBase + (cpu->cycles - cpu->tbCycles) / cpu->tbDivider;
		value = spr == 268 ? (uint32_t) tb : (uint32_t) (tb >> 32);
	} else {
		return false;
	}
	cpu->op = op;
	cpu->gpr[op >> 21 & 31] = value;
	cpu->insn++;
	cpu->cycles += 100;
	cpu->icount -= 100;
	cpu->pc += 4;
	cpu->npc = cpu->pc;
	++jit->timeReads;
	return true;
}

// ---- Countdown loops (jitCountdownForm)

int jitCountdownForm(const struct Inst* insts, int count, uint32_t pc) {
	if (count == 2 && insts[0].address == pc && insts[0].opcode >> 26 == 13 &&
		(insts[0].opcode & 0xffff) == 0xffff && (insts[0].opcode >> 21 & 31) == (insts[0].opcode >> 16 & 31) &&
		(insts[1].opcode == 0x4082fffc || insts[1].opcode == 0x40a2fffc)) {
		// addic. rA,rA,-1; bne (BO 4 or 5: CR0[EQ] clear, the CTR left alone) back to it
		return COUNTDOWN_ADDIC | (int) (insts[0].opcode >> 21 & 31);
	}
	if (count == 1 && insts[0].address == pc && (insts[0].opcode == 0x42000000 || insts[0].opcode == 0x42200000)) {
		// bdnz to itself (BO 16 or 17)
		return COUNTDOWN_BDNZ;
	}
	return -1;
}

// The times round of a countdown loop whose start is sure to come before the run's end are those
// the block's check lets start: it lets one start while the cycles before the end (m, from the
// counter compiled code keeps) are more than the costs before the block's last instruction (1 for
// addic.; 0 for bdnz). A time round is the exact CPU's 2 cycles and instructions for addic. (1) and
// bne (1: folded, but CR0 was written by the instruction before), or 1 for bdnz (1: BO 16). The
// count is left at 1 or more, so the loop's last times round (and its CA, from a count that isn't 0)
// are compiled code's.
void jitCountdown(struct Jit* jit, uint32_t form) {
	struct PPC* cpu = jit->cpu;
	if (jit->board.trace) {
		return;
	}
	int64_t const m = -(int64_t) (jit->baseIcount - cpu->icount - jit->runEnd);
	uint32_t const per = form & COUNTDOWN_ADDIC ? 2 : 1;
	uint32_t* const count = form & COUNTDOWN_ADDIC ? &cpu->gpr[form & 31] : &cpu->ctr;
	if (*count < 3 || m < (int64_t) per + 2) {
		return;
	}
	// rounds j = 0 .. k-1 start at m - per * j left, each more than the cost before the last
	int64_t k = form & COUNTDOWN_ADDIC ? (m - 2) / 2 : m - 1;
	if (k > (int64_t) *count - 1) {
		k = (int64_t) *count - 1;
	}
	if (k <= 0) {
		return;
	}
	uint32_t const left = *count - (uint32_t) k;
	*count = left;
	cpu->insn += (uint32_t) (per * (uint64_t) k);
	cpu->cycles += per * (uint64_t) k;
	cpu->icount -= (int32_t) (per * (uint64_t) k);
	if (form & COUNTDOWN_ADDIC) {
		// the last addic.'s: a carry out (its count wasn't 0), and CR0 from what it left
		cpu->xer |= PPC_XER_CA;
		uint32_t const f = (int32_t) left < 0 ? 8 : 4;
		cpu->cr = (cpu->cr & 0x0fffffff) | (f | cpu->xer >> 31) << 28;
		cpu->crInsn = cpu->insn - 2;
	}
	jit->countdownRounds += (uint64_t) k;
}

int jitHelperExecute(struct Jit* jit, uint32_t op) {
	struct PPC* cpu = jit->cpu;
	if (timeRead(jit, op)) {
		return 0;
	}
	uint32_t const pc = cpu->pc, msr = cpu->msr;
	uint64_t const decZero = cpu->decZero, invalidations = jit->invalidations;
	++jit->executes;
	jitSettleFprf(jit);
	bool const exception = jit->board.step();
	tlbChanged(jit);
	if (debug.stats) {
		uint32_t const op = cpu->op, primary = op >> 26;
		++debug.executed[primary][primary == 31 || primary == 19 || primary == 63 ? op >> 1 & 0x3ff :
			primary == 59 ? op >> 1 & 31 : 0];
		if (primary == 31 && ((op >> 1 & 0x3ff) == 339 || (op >> 1 & 0x3ff) == 467)) {
			++debug.sprs[(op >> 1 & 0x3ff) == 467][(op >> 16 & 0x1f) | (op >> 6 & 0x3e0)];
		}
	}
	// Only mtspr changes the BATs.
	uint32_t const done = cpu->op;
	if (done >> 26 == 31 && (done >> 1 & 0x3ff) == 467) {
		if (memcmp(cpu->dbat, jit->dbat, sizeof(jit->dbat))) {
			memcpy(jit->dbat, cpu->dbat, sizeof(jit->dbat));
			clearXlate(jit);
		}
		if (memcmp(cpu->ibat, jit->ibat, sizeof(jit->ibat))) {
			jit->flushRequested = true;
		}
	}
	// icbi drops every block (the plan's question 3).
	if (!exception && done >> 26 == 31 && (done >> 1 & 0x3ff) == 982) {
		jit->flushRequested = true;
	}
	// An MSR change leaves compiled code where it changes the block's key (IR, PR), the fetch (LE), or
	// what the exact CPU's next instruction must be (SE, BE, POW): compiled code tests DR, LE, FP, FE0
	// and FE1 where it uses them, loads the registers afresh after this (TGPR's swap), and EE matters
	// only with an interrupt waiting (asyncPending).
	uint32_t const leave = PPC_MSR_IR | PPC_MSR_PR | PPC_MSR_LE | PPC_MSR_SE | PPC_MSR_BE | PPC_MSR_POW;
	return exception || cpu->pc != pc + 4 || ((cpu->msr ^ msr) & leave) || cpu->decZero != decZero || cpu->halted ||
		invalidations != jit->invalidations || jit->flushRequested || asyncPending(cpu);
}

// ---- Setting up

void jitPrintStats(struct Jit* jit) {
	if (!jit || !debug.stats) {
		return;
	}
	fprintf(stderr, "ppc jit: %llu blocks compiled, %llu flushes, %llu invalidations, %llu stepped, %llu executed, "
		"%llu slow accesses, %llu device accesses, exits check %llu lookup %llu link %llu step %llu exact %llu, code %zu KB\n",
		(unsigned long long) jit->compiled, (unsigned long long) jit->flushes, (unsigned long long) jit->invalidations,
		(unsigned long long) jit->stepped, (unsigned long long) jit->executes, (unsigned long long) jit->slowAccesses,
		(unsigned long long) jit->deviceAccesses, (unsigned long long) jit->exits[0], (unsigned long long) jit->exits[1], (unsigned long long) jit->exits[2],
		(unsigned long long) jit->exits[3], (unsigned long long) jit->exits[4],
		(size_t) (jit->codeNext - jit->codeStart) / 1024);
	for (int n = 0; n < 10; ++n) {
		int best = -1;
		for (int i = 0; i < 1024; ++i) {
			if (debug.devices[i].count && (best < 0 || debug.devices[i].count > debug.devices[best].count)) {
				best = i;
			}
		}
		if (best < 0) {
			break;
		}
		fprintf(stderr, "  device %08X kind %u: %llu\n", debug.devices[best].pa, debug.devices[best].kind,
			(unsigned long long) debug.devices[best].count);
		debug.devices[best].count = 0;
	}
	fprintf(stderr, "  probes failed: forbidden %llu, refused access %llu, no return %llu, ended %llu, differed %llu\n",
		(unsigned long long) debug.probeFail[0], (unsigned long long) debug.probeFail[1],
		(unsigned long long) debug.probeFail[2], (unsigned long long) debug.probeFail[3],
		(unsigned long long) debug.probeFail[4]);
	for (int n = 0; n < 8; ++n) {
		int best = -1;
		for (int i = 0; i < 256; ++i) {
			if (debug.probeHeads[i].count && (best < 0 || debug.probeHeads[i].count > debug.probeHeads[best].count)) {
				best = i;
			}
		}
		if (best < 0) {
			break;
		}
		fprintf(stderr, "  probe at %08X failed (%u): %llu\n", debug.probeHeads[best].pc, debug.probeHeads[best].reason,
			(unsigned long long) debug.probeHeads[best].count);
		debug.probeHeads[best].count = 0;
	}
	for (int r = 0; r < 4; ++r) {
		fprintf(stderr, "  refused %s %08X size %d\n", debug.refusedStore[r] ? "store" : "load", debug.refusedPa[r],
			debug.refusedSize[r]);
	}
	fprintf(stderr, "  slow accesses direct %llu, misaligned %llu, other %llu\n", (unsigned long long) debug.direct,
		(unsigned long long) debug.misaligned, (unsigned long long) debug.indirect);
	fprintf(stderr, "  time reads made directly: %llu\n", (unsigned long long) jit->timeReads);
	fprintf(stderr, "  countdown loops' times round made at once: %llu\n", (unsigned long long) jit->countdownRounds);
	fprintf(stderr, "  idle loops: %llu head exits, %llu probes, %llu found, %llu skips, %llu cycles skipped\n",
		(unsigned long long) jit->exits[EXIT_IDLE], (unsigned long long) jit->idleProbes,
		(unsigned long long) jit->idleFound, (unsigned long long) jit->idleSkips,
		(unsigned long long) jit->idleSkippedCycles);
	fprintf(stderr, "  slow accesses: little-endian %llu, TLB %llu, TLB to devices %llu, RAM or ROM %llu, devices %llu\n",
		(unsigned long long) debug.slowLe, (unsigned long long) debug.slowTlb, (unsigned long long) debug.slowTlbDevice,
		(unsigned long long) debug.slowMemory, (unsigned long long) debug.slowDevice);
	for (int n = 0; n < 12; ++n) {
		uint64_t best = 0;
		int bp = 0, bx = 0;
		for (int p = 0; p < 64; ++p) {
			for (int x = 0; x < 1024; ++x) {
				if (debug.executed[p][x] > best) {
					best = debug.executed[p][x];
					bp = p;
					bx = x;
				}
			}
		}
		if (!best) {
			break;
		}
		fprintf(stderr, "  executed %d/%d: %llu\n", bp, bx, (unsigned long long) best);
		debug.executed[bp][bx] = 0;
	}
	for (int n = 0; n < 6; ++n) {
		uint64_t best = 0;
		int bm = 0, bs = 0;
		for (int m = 0; m < 2; ++m) {
			for (int spr = 0; spr < 1024; ++spr) {
				if (debug.sprs[m][spr] > best) {
					best = debug.sprs[m][spr];
					bm = m;
					bs = spr;
				}
			}
		}
		if (!best) {
			break;
		}
		fprintf(stderr, "  executed %s %d: %llu\n", bm ? "mtspr" : "mfspr", bs, (unsigned long long) best);
		debug.sprs[bm][bs] = 0;
	}
}

struct Jit* jitInit(const struct PpcBoard* board) {
	readDebugSettings();
	struct Jit* jit = calloc(1, sizeof(*jit));
	if (!jit) {
		return NULL;
	}
	jit->board = *board;
	jit->cpu = board->cpu;
	jit->fprfOf = FPRF_SETTLED;
	jit->lookup = calloc(LOOKUP_SIZE, sizeof(*jit->lookup));
	jit->codeMap = calloc(board->ramSize / 4, 1);
	jit->pageCount = board->ramSize >> PAGE_SHIFT;
	jit->pages = calloc(jit->pageCount, sizeof(*jit->pages));
	jit->codeSize = CODE_SIZE;
	jit->code = mmap(NULL, jit->codeSize, PROT_READ | PROT_WRITE | PROT_EXEC, CODEMEM_FLAGS, -1, 0);
	if (!jit->lookup || !jit->codeMap || !jit->pages || jit->code == MAP_FAILED || board->ramSize > (256u << CODE_PAGE_SHIFT)) {
		if (jit->code != MAP_FAILED && jit->code) {
			munmap(jit->code, jit->codeSize);
		}
		free(jit->lookup);
		free(jit->codeMap);
		free(jit->pages);
		free(jit);
		return NULL;
	}
	jit->codeEnd = jit->code + jit->codeSize;
	jit->codeNext = jit->code;
	if (!backendInit(jit)) {
		munmap(jit->code, jit->codeSize);
		free(jit->lookup);
		free(jit->codeMap);
		free(jit->pages);
		free(jit);
		return NULL;
	}
	jit->codeStart = jit->codeNext;
	memcpy(jit->ibat, jit->cpu->ibat, sizeof(jit->ibat));
	memcpy(jit->dbat, jit->cpu->dbat, sizeof(jit->dbat));
	jitFlush(jit);
	jit->flushes = 0;
	return jit;
}

void jitDeinit(struct Jit* jit) {
	if (!jit) {
		return;
	}
	jitPrintStats(jit);
	freeAll(jit);
	munmap(jit->code, jit->codeSize);
	free(jit->lookup);
	free(jit->codeMap);
	free(jit->pages);
	free(jit);
}
