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
	// Slow accesses: little-endian, through the TLB, to the RAM or ROM (misaligned, or a store over
	// code), and the rest (the board's devices).
	uint64_t slowLe, slowTlb, slowMemory, slowDevice;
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

// Whether an instruction the exact CPU ran may have changed what tlbTranslate gives.
static bool changesTlb(uint32_t op) {
	if (op >> 26 != 31) {
		return false;
	}
	switch (op >> 1 & 0x3ff) {
	case 210: case 242: case 306: case 978: case 1010:   // mtsr, mtsrin, tlbie, tlbld, tlbli
		return true;
	}
	return false;
}

static void clearTlbXlate(struct Jit* jit) {
	memset(jit->loadTlb, 0, sizeof(jit->loadTlb));
	memset(jit->storeTlb, 0, sizeof(jit->storeTlb));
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
	if (!backendCompile(jit, block, insts, count)) {
		free(block->out);
		free(block);
		jit->flushRequested = true;
		return NULL;
	}
	++jit->compiled;
	registerBlock(jit, block);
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
	backendPatchJump(link->site, target->entry);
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
	if (changesTlb(jit->cpu->op)) {
		clearTlbXlate(jit);
	}
}

void jitRunLoop(struct Jit* jit) {
	struct PPC* cpu = jit->cpu;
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
			++debug.slowTlb;
		} else if (a < jit->board.ramSize || a >= jit->board.romBase) {
			++debug.slowMemory;
		} else {
			++debug.slowDevice;
		}
	}
	jit->accessFault = jit->board.access(kind, address, &v);
	if (jit->accessFault) {
		return 0;
	}
	// A data BAT's translation is kept for compiled code to make itself next time.
	uint32_t pa;
	bool const store = kind >= MEM_STORE32;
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

int jitHelperExecute(struct Jit* jit) {
	struct PPC* cpu = jit->cpu;
	uint32_t const pc = cpu->pc, msr = cpu->msr;
	uint64_t const decZero = cpu->decZero, invalidations = jit->invalidations;
	++jit->executes;
	bool const exception = jit->board.step();
	if (changesTlb(cpu->op)) {
		clearTlbXlate(jit);
	}
	if (debug.stats) {
		uint32_t const op = cpu->op, primary = op >> 26;
		++debug.executed[primary][primary == 31 || primary == 19 || primary == 63 ? op >> 1 & 0x3ff :
			primary == 59 ? op >> 1 & 31 : 0];
	}
	if (memcmp(cpu->dbat, jit->dbat, sizeof(jit->dbat))) {
		memcpy(jit->dbat, cpu->dbat, sizeof(jit->dbat));
		clearXlate(jit);
	}
	// icbi drops every block (the plan's question 3).
	if (!exception && cpu->op >> 26 == 31 && (cpu->op >> 1 & 0x3ff) == 982) {
		jit->flushRequested = true;
	}
	if (memcmp(cpu->ibat, jit->ibat, sizeof(jit->ibat))) {
		jit->flushRequested = true;
	}
	return exception || cpu->pc != pc + 4 || cpu->msr != msr || cpu->decZero != decZero || cpu->halted ||
		invalidations != jit->invalidations || jit->flushRequested || asyncPending(cpu);
}

// ---- Setting up

void jitPrintStats(struct Jit* jit) {
	if (!jit || !debug.stats) {
		return;
	}
	fprintf(stderr, "ppc jit: %llu blocks compiled, %llu flushes, %llu invalidations, %llu stepped, %llu executed, "
		"%llu slow accesses, exits check %llu lookup %llu link %llu step %llu exact %llu, code %zu KB\n",
		(unsigned long long) jit->compiled, (unsigned long long) jit->flushes, (unsigned long long) jit->invalidations,
		(unsigned long long) jit->stepped, (unsigned long long) jit->executes, (unsigned long long) jit->slowAccesses,
		(unsigned long long) jit->exits[0], (unsigned long long) jit->exits[1], (unsigned long long) jit->exits[2],
		(unsigned long long) jit->exits[3], (unsigned long long) jit->exits[4],
		(size_t) (jit->codeNext - jit->codeStart) / 1024);
	fprintf(stderr, "  slow accesses: little-endian %llu, TLB %llu, RAM or ROM %llu, devices %llu\n",
		(unsigned long long) debug.slowLe, (unsigned long long) debug.slowTlb,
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
}

struct Jit* jitInit(const struct PpcBoard* board) {
	readDebugSettings();
	struct Jit* jit = calloc(1, sizeof(*jit));
	if (!jit) {
		return NULL;
	}
	jit->board = *board;
	jit->cpu = board->cpu;
	jit->lookup = calloc(LOOKUP_SIZE, sizeof(*jit->lookup));
	jit->codeMap = calloc(board->ramSize / 4, 1);
	jit->pageCount = board->ramSize >> PAGE_SHIFT;
	jit->pages = calloc(jit->pageCount, sizeof(*jit->pages));
	jit->codeSize = CODE_SIZE;
	jit->code = mmap(NULL, jit->codeSize, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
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
