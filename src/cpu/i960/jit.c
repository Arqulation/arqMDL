/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "jit-internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "../../../arqulators/emit/codemem.h"

// Settings from the environment for finding faults, read at the first jitInit: ARQMDL_JIT_SMCLOG logs
// writes to compiled code, ARQMDL_JIT_DUMP=<directory> writes each block's host code there for
// disassembly, ARQMDL_JIT_PERFMAP writes a perf map, and ARQMDL_JIT_STEP=<hex mask of InstKind bits>
// leaves those kinds to the exact CPU too, to find which one compiled code gets wrong (arqGBA's ARMGBA_*).
static struct {
	bool read;
	bool smcLog;
	const char* dumpDir;
	FILE* perfMap;
	int stepMask;
	int codeMb;
	bool noReclaim;
	bool stats;
} debug;

static void readDebugSettings(void) {
	if (debug.read) {
		return;
	}
	debug.read = true;
	debug.smcLog = getenv("ARQMDL_JIT_SMCLOG") != NULL;
	debug.dumpDir = getenv("ARQMDL_JIT_DUMP");
	debug.stepMask = getenv("ARQMDL_JIT_STEP") ? (int) strtol(getenv("ARQMDL_JIT_STEP"), NULL, 16) : 0;
	// ARQMDL_JIT_CODE_MB=n: n MiB of code memory, to make slots be reclaimed often in tests
	debug.codeMb = getenv("ARQMDL_JIT_CODE_MB") ? (int) strtol(getenv("ARQMDL_JIT_CODE_MB"), NULL, 10) : 0;
	debug.noReclaim = getenv("ARQMDL_JIT_NO_RECLAIM") != NULL;
	debug.stats = getenv("ARQMDL_JIT_STATS") != NULL;
	if (getenv("ARQMDL_JIT_PERFMAP")) {
		char path[64];
		snprintf(path, sizeof(path), "/tmp/perf-%d.map", (int) getpid());
		debug.perfMap = fopen(path, "w");
	}
}

// The recompiler's machine-independent side: blocks and how they are found and linked, self-modifying
// code, the run loop that switches between compiled code and the exact CPU, idle loops, and the helpers
// compiled code calls. The backends in x64/ and a64/ emit the code.

enum {
	PAGE_SHIFT = 8,
};

// Which memory an address's code lives in: the board's code memories, kind 1 on. Blocks are indexed by
// this kind and by their offset within it.
int codeKindOf(const struct Jit* jit, uint32_t address) {
	for (int i = 0; i < jit->board.codeCount; ++i) {
		const struct JitCodeMemory* m = &jit->board.code[i];
		if (address - m->address < m->size) {
			return i + 1;
		}
	}
	return CODE_NONE;
}

// Returns an address's offset within the memory of its kind.
static uint32_t canonical(const struct Jit* jit, int kind, uint32_t address) {
	return kind ? address - jit->board.code[kind - 1].address : address;
}

static bool ramKind(const struct Jit* jit, int kind) {
	return kind && jit->board.code[kind - 1].ram;
}

const uint8_t* jitCodePointer(const struct Jit* jit, uint32_t address) {
	int const kind = codeKindOf(jit, address);
	return kind ? jit->board.code[kind - 1].data + canonical(jit, kind, address) : NULL;
}

// An instruction word as the exact CPU fetches it (I960_FETCH: the address's low two bits dropped).
static uint32_t codeFetch32(const struct Jit* jit, uint32_t address) {
	address &= ~3u;
	const uint8_t* page = jit->board.readPage[address >> BOARD_PAGE_SHIFT];
	if (page) {
		uint32_t v;
		memcpy(&v, page + (address & ((1u << BOARD_PAGE_SHIFT) - 1)), 4);
		return v;
	}
	return 0;
}

// Makes compiled code leave at its next check; every instruction that calls out is followed by one.
static void yield(struct Jit* jit) {
	// Between runs of compiled code there is nothing to leave (the run loop clears it on entering).
	if (jit->jitRunning) {
		jit->nextEvent = -jit->cpu->icount;
	}
}

// Blocks are found by key: the address.
static uint32_t hashBlock(uint32_t key) {
	return ((key ^ (key >> 16)) * 0x9E3779B1u >> 16) & (BLOCK_HASH_SIZE - 1);
}

// Returns the block starting at a key, or NULL.
static struct Block* findBlock(struct Jit* jit, uint32_t key) {
	struct Block* block = jit->hash[hashBlock(key)];
	for (; block; block = block->hashNext) {
		if (blockKey(block->pc) == key) {
			return block;
		}
	}
	return NULL;
}

// The address of a block's instruction index, its instructions taking one word or two.
static uint32_t instAddress(const struct Block* block, int index) {
	uint64_t const before = index >= 64 ? block->twoWords : block->twoWords & ((UINT64_C(1) << index) - 1);
	return block->pc + 4 * (uint32_t) index + 4 * (uint32_t) __builtin_popcountll(before);
}

// The index of the instruction at pc in a block, or -1 if none starts there.
static int instIndex(const struct Block* block, uint32_t pc) {
	if (pc < block->pc || pc >= block->end) {
		return -1;
	}
	uint32_t at = block->pc;
	for (int i = 0; i < block->count; ++i) {
		if (at == pc) {
			return i;
		}
		at += (block->twoWords >> i) & 1 ? 8 : 4;
	}
	return -1;
}

// A valid block (not a careful copy) with an instruction at pc, other than one starting there.
static const struct Block* blockWithin(struct Jit* jit, uint32_t pc) {
	for (uint32_t back = 1; back < 2 * MAX_BLOCK_INSTS && back * 4 <= pc; ++back) {
		const struct Block* block = findBlock(jit, blockKey(pc - back * 4));
		if (block && block->valid && !block->careful && block->end > pc && instIndex(block, pc) >= 0) {
			return block;
		}
	}
	return NULL;
}

// A map with one byte per word of a RAM code runs from, saying how compiled code depends on that word.
static uint8_t* codeMapFor(struct Jit* jit, int kind) {
	return jit->codeMap[kind];
}

enum {
	PATCH_THRESHOLD = 2,
	SPLIT_THRESHOLD = 2,
	// Shape changes up to this many frames apart still count together.
	REWRITE_FRAMES = 1200,
	// How many forms a rewritten word can go through before it is compiled as it stands.
	FORM_DROP_LIMIT = 8,
};

// Returns a RAM word's index in the tables that count its rewrites: each RAM's words after the last's.
static int smcIndex(const struct Jit* jit, int kind, uint32_t offset) {
	return (int) (jit->smcBase[kind] + (offset >> 2));
}

// How a block depends on a word it covers: its bits are compiled in, it's a patchable instruction, or
// it's checked when it runs.
static void markWords(struct Jit* jit, uint8_t* map, struct Block* block, uint32_t from, uint32_t to) {
	int const kind = block->codeKind;
	for (uint32_t offset = from; offset < to; offset += 4) {
		jit->codePages[(jit->board.code[kind - 1].address + offset) >> BOARD_PAGE_SHIFT] = (uint8_t) kind;
		// The instruction the word belongs to: its first word, or a MEMB displacement after it.
		int index = instIndex(block, block->pc + (offset - block->start));
		bool second = false;
		if (index < 0) {
			index = instIndex(block, block->pc + (offset - block->start) - 4);
			second = true;
		}
		bool patchable = index >= 0 && index < 64 && (block->patchable >> index) & 1;
		bool polymorphic = index >= 0 && index < 64 && (block->polymorphic >> index) & 1;
		if (polymorphic && !second) {
			if (!map[offset >> 2]) {
				map[offset >> 2] = CODE_MAP_CHECKED;
			}
		} else if (patchable && second) {
			// A patchable instruction reads its displacement word as it runs.
			if (map[offset >> 2] != CODE_MAP_BAKED) {
				map[offset >> 2] = CODE_MAP_PATCHABLE;
			}
		} else {
			map[offset >> 2] = CODE_MAP_BAKED;
		}
	}
}

// Blocks are also listed by the guest memory pages they cover, so a write can find the blocks it lands
// in without looking at all of them.
static void addPages(struct Jit* jit, struct Block* block) {
	int kind = block->codeKind;
	if (!jit->pages[kind]) {
		return;
	}
	for (uint32_t page = block->start >> PAGE_SHIFT; page <= (block->stop - 1) >> PAGE_SHIFT; ++page) {
		struct PageNode* node = malloc(sizeof(*node));
		node->block = block;
		node->next = jit->pages[kind][page];
		jit->pages[kind][page] = node;
	}
	uint8_t* map = codeMapFor(jit, kind);
	if (map) {
		markWords(jit, map, block, block->start & ~3u, block->stop);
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

// Also takes a block that is going away off the lists of the blocks it jumps to.
static void removeOutgoing(struct Block* block) {
	for (int i = 0; i < block->outCount; ++i) {
		struct Link* link = &block->out[i];
		if (!link->to) {
			continue;
		}
		// Points the exit back at its stub, so a revived block links afresh.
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

// Counts a block's code in its slot's bytes in use, or no longer.
static void countLive(struct Jit* jit, const struct Block* block, bool live) {
	if (!jit->slotCount || !block->entry || block->entry < jit->codeStart) {
		return;
	}
	struct CodeSlot* slot = &jit->slots[(size_t) (block->entry - jit->codeStart) / JIT_SLOT];
	uint64_t const bytes = live ? block->codeBytes : (slot->live < block->codeBytes ? slot->live : block->codeBytes);
	slot->live = live ? slot->live + bytes : slot->live - bytes;
	jit->liveBytes = live ? jit->liveBytes + bytes : jit->liveBytes - (jit->liveBytes < bytes ? jit->liveBytes : bytes);
	if (jit->liveBytes > jit->peakLiveBytes) {
		jit->peakLiveBytes = jit->liveBytes;
	}
}

// An empty lookup entry: no key a branch makes but ~0u, and that one reaches the miss path.
static void emptyLookup(struct Jit* jit, struct LookupEntry* entry) {
	entry->key = ~0u;
	entry->entry = jit->lookupMiss;
}

// Makes a block unreachable: no jump leads to it and no lookup finds it. Its code stays in place until
// its slot is reclaimed or the code memory flushed, since the CPU may be inside it.
static void removeBlock(struct Jit* jit, struct Block* block) {
	if (!block->valid) {
		return;
	}
	block->valid = false;
	countLive(jit, block, false);
	unlinkIncoming(block);
	removeOutgoing(block);
	if (block->twin) {
		removeBlock(jit, block->twin);
		block->twin->parent = NULL;
		block->twin = NULL;
	}
	uint32_t key = blockKey(block->pc);
	if (block->cached) {
		struct Block** prev = &jit->hash[hashBlock(key)];
		while (*prev && *prev != block) {
			prev = &(*prev)->hashNext;
		}
		if (*prev) {
			*prev = block->hashNext;
		}
		struct LookupEntry* entry = &jit->lookup[lookupHash(key)];
		if (entry->key == key && entry->entry == block->entry) {
			emptyLookup(jit, entry);
		}
		if (block->bytes) {
			uint32_t h = hashBlock(key);
			block->dormantNext = jit->dormant[h];
			jit->dormant[h] = block;
		}
	}
}

// Frees every block and list, for a flush or at shutdown.
static void freeAll(struct Jit* jit) {
	for (int kind = 0; kind < CODE_KINDS; ++kind) {
		if (!jit->pages[kind]) {
			continue;
		}
		for (uint32_t page = 0; page < jit->pageCount[kind]; ++page) {
			struct PageNode* node = jit->pages[kind][page];
			while (node) {
				struct PageNode* next = node->next;
				free(node);
				node = next;
			}
			jit->pages[kind][page] = NULL;
		}
	}
	struct Block* block = jit->allBlocks;
	while (block) {
		struct Block* next = block->allNext;
		free(block->sites);
		free(block->bytes);
		free(block->out);
		free(block->entries);
		free(block);
		block = next;
	}
	jit->allBlocks = NULL;
	memset(jit->hash, 0, sizeof(jit->hash));
	memset(jit->dormant, 0, sizeof(jit->dormant));
}

// A site is a place in a block's code that calls out to C, with the guest instruction that goes with it.
// Compiled code keeps IP out of the CPU state, so a helper that needs it finds its site by its return
// address.
void jitRecordSite(struct Block* block, uint32_t offset, uint32_t pc, uint32_t words) {
	if (block->siteCount == block->siteCap) {
		block->siteCap = block->siteCap ? block->siteCap * 2 : 8;
		block->sites = realloc(block->sites, block->siteCap * sizeof(*block->sites));
	}
	block->sites[block->siteCount++] = (struct Site) { offset, pc, words };
}

// Puts a block in its slot's lists, in the order of its body and of its cold code: always the last so far
// within a stretch, but a stretch laid out in another's room for bodies puts cold code below code
// already there (jit-layout.h). A block whose body is in the cold code (a careful copy, where the
// backend keeps them apart) is found by that alone.
static void insertRange(struct Block*** list, size_t* count, size_t* cap, struct Block* block, bool cold) {
	if (*count == *cap) {
		*cap = *cap ? *cap * 2 : 256;
		*list = realloc(*list, *cap * sizeof(**list));
	}
	size_t at = *count;
	while (at && (cold ? (*list)[at - 1]->cold > block->cold : (*list)[at - 1]->entry > block->entry)) {
		--at;
	}
	memmove(&(*list)[at + 1], &(*list)[at], (*count - at) * sizeof(**list));
	(*list)[at] = block;
	++*count;
}

static void addRanges(struct Jit* jit, struct Block* block) {
	if (!block->cold || !backendColdSide(jit, block->entry)) {
		struct CodeSlot* slot = &jit->slots[(size_t) (block->entry - jit->codeStart) / JIT_SLOT];
		insertRange(&slot->hot, &slot->hotCount, &slot->hotCap, block, false);
	}
	if (block->cold) {
		struct CodeSlot* slot = &jit->slots[(size_t) (block->cold - jit->codeStart) / JIT_SLOT];
		insertRange(&slot->cold, &slot->coldCount, &slot->coldCap, block, true);
	}
}

// Sets IP and PIP to their values at the site the current helper was called from: PIP the instruction,
// IP past its words (as the exact CPU has them while it runs one).
static void syncSite(struct Jit* jit) {
	if (!jit->jitRunning || !jit->siteValid || !jit->allBlocks) {
		return;
	}
	jit->siteValid = false;
	uint8_t* ret = jit->siteReturn;
	struct SiteCacheEntry* cached = &jit->siteCache[((uintptr_t) ret >> 2) & (SITE_CACHE_SIZE - 1)];
	if (cached->ret == ret) {
		jit->cpu->PIP = cached->pc;
		jit->cpu->IP = cached->pc + 4 * cached->words;
		return;
	}
	// (a return into the shared routines, below the slots, is no block's)
	if (ret < jit->codeStart || (size_t) (ret - jit->codeStart) / JIT_SLOT >= (size_t) jit->slotCount) {
		return;
	}
	struct CodeSlot* slot = &jit->slots[(size_t) (ret - jit->codeStart) / JIT_SLOT];
	bool coldSide = slot->coldCount && backendColdSide(jit, ret);
	struct Block** ranges = coldSide ? slot->cold : slot->hot;
	size_t lo = 0;
	size_t hi = coldSide ? slot->coldCount : slot->hotCount;
	if (!hi) {
		return;
	}
	while (hi - lo > 1) {
		size_t mid = (lo + hi) / 2;
		if ((coldSide ? ranges[mid]->cold : ranges[mid]->entry) <= ret) {
			lo = mid;
		} else {
			hi = mid;
		}
	}
	struct Block* block = ranges[lo];
	uint32_t offset = ret - block->entry;
	// Sites are recorded in code order.
	int first = 0;
	int last = block->siteCount - 1;
	while (first <= last) {
		int mid = (first + last) / 2;
		struct Site* site = &block->sites[mid];
		if (site->offset < offset) {
			first = mid + 1;
		} else if (site->offset > offset) {
			last = mid - 1;
		} else {
			jit->cpu->PIP = site->pc;
			jit->cpu->IP = site->pc + 4 * site->words;
			cached->ret = ret;
			cached->pc = site->pc;
			cached->words = site->words;
			return;
		}
	}
}

// For C code reached from compiled code that needs IP to be right, such as a stall.
void jitSyncPc(struct Jit* jit) {
	if (jit) {
		syncSite(jit);
	}
}

// Handles a compiled load or store that left the inline paths, as the exact CPU makes it: the board's
// bus, with IP and PIP worked out only if something asks (a stall). After a stall the destination isn't
// written and compiled code leaves (cpu->stalled), as the exact CPU leaves the instruction to run again.
uint32_t jitSlowAccess(struct Jit* jit, int kind, uint32_t address, uint32_t value) {
	jit->siteValid = true;
	jit->cpu->stalled = false;
	uint32_t result = 0;
	switch (kind) {
	case MEM_LOAD32:
		result = jit->board.read(address, 4);
		break;
	case MEM_LOAD16:
		result = jit->board.read(address, 2);
		break;
	case MEM_LOADS16:
		result = jit->board.read(address, -2);
		break;
	case MEM_LOAD8:
		result = jit->board.read(address, 1);
		break;
	case MEM_LOADS8:
		result = jit->board.read(address, -1);
		break;
	case MEM_STORE32:
		jit->board.write(address, value, 4);
		break;
	case MEM_STORE16:
		jit->board.write(address, value, 2);
		break;
	default:
		jit->board.write(address, value, 1);
		break;
	}
	if (jit->cpu->stalled) {
		// IP back at the instruction, for the run loop.
		syncSite(jit);
		jit->cpu->IP = jit->cpu->PIP;
	}
	jit->siteValid = false;
	return result;
}

// Throws all compiled code away and starts again from the bottom of the code memory.
void jitFlush(struct Jit* jit) {
	freeAll(jit);
	for (int i = 0; i < jit->slotCount; ++i) {
		jit->slots[i].hotCount = 0;
		jit->slots[i].coldCount = 0;
		jit->slots[i].live = 0;
	}
	jit->liveBytes = 0;
	++jit->codeEpoch;
	for (int i = 0; i < LOOKUP_SIZE; ++i) {
		emptyLookup(jit, &jit->lookup[i]);
	}
	for (int kind = 0; kind < CODE_KINDS; ++kind) {
		if (jit->codeMap[kind]) {
			memset(jit->codeMap[kind], 0, jit->board.code[kind - 1].size >> 2);
		}
	}
	memset(jit->codePages, 0, sizeof(jit->codePages));
	jit->codeNext = jit->codeStart;
	backendReset(jit);
	memset(jit->tiny, 0, sizeof(jit->tiny));
	memset(jit->siteCache, 0, sizeof(jit->siteCache));
	memset(jit->idleLoops, 0, sizeof(jit->idleLoops));
	memset(jit->idleSpans, 0, sizeof(jit->idleSpans));
	memset(jit->idleHeads, 0, sizeof(jit->idleHeads));
	memset(jit->idleRejected, 0, sizeof(jit->idleRejected));
	++jit->idleSpanGen;
	jit->midResume = false;
	jit->irqReturn = ~0u;
	jit->carefulAtFlush = jit->carefulBytes;
	++jit->flushes;
}

static int slotOf(const struct Jit* jit, const uint8_t* p) {
	return (int) ((size_t) (p - jit->codeStart) / JIT_SLOT);
}

// Adds a block to those going away with a slot, once.
static void evictBlock(struct Jit* jit, struct Block* block) {
	if (block->evicting) {
		return;
	}
	if (jit->evictedCount == jit->evictedCap) {
		jit->evictedCap = jit->evictedCap ? jit->evictedCap * 2 : 1024;
		jit->evicted = realloc(jit->evicted, (size_t) jit->evictedCap * sizeof(*jit->evicted));
	}
	block->evicting = true;
	jit->evicted[jit->evictedCount++] = block;
}

// Takes a block going away off a slot's list it is on (one in another slot than the one reclaimed, with
// its careful copy or the block it copies).
static void dropRange(struct Block** list, size_t* count, const struct Block* block) {
	for (size_t i = 0; i < *count; ++i) {
		if (list[i] == block) {
			memmove(&list[i], &list[i + 1], (*count - i - 1) * sizeof(*list));
			--*count;
			return;
		}
	}
}

// Takes the blocks going away off the pages they were listed on, a page at a time, and marks the words
// they covered again from the blocks still there.
static void dropPages(struct Jit* jit) {
	jit->evictPageCount = 0;
	for (int i = 0; i < jit->evictedCount; ++i) {
		struct Block* block = jit->evicted[i];
		int kind = block->codeKind;
		if (!jit->pages[kind] || block->stop <= block->start) {
			continue;
		}
		for (uint32_t page = block->start >> PAGE_SHIFT; page <= (block->stop - 1) >> PAGE_SHIFT && page < jit->pageCount[kind]; ++page) {
			if (jit->evictPageCount == jit->evictPageCap) {
				jit->evictPageCap = jit->evictPageCap ? jit->evictPageCap * 2 : 256;
				jit->evictPages = realloc(jit->evictPages, (size_t) jit->evictPageCap * sizeof(*jit->evictPages));
			}
			jit->evictPages[jit->evictPageCount++] = (uint32_t) kind << 24 | page;
		}
	}
	for (int i = 0; i < jit->evictPageCount; ++i) {
		uint32_t const at = jit->evictPages[i];
		bool seen = false;
		for (int j = 0; j < i && !seen; ++j) {
			seen = jit->evictPages[j] == at;
		}
		if (seen) {
			continue;
		}
		int const kind = (int) (at >> 24);
		uint32_t const page = at & 0xFFFFFF;
		uint32_t const base = page << PAGE_SHIFT;
		uint32_t const top = base + (1 << PAGE_SHIFT);
		uint32_t from = top;
		uint32_t to = base;
		struct PageNode** prev = &jit->pages[kind][page];
		while (*prev) {
			struct PageNode* node = *prev;
			struct Block* block = node->block;
			if (block->evicting) {
				uint32_t f = block->start & ~3u;
				from = f < from ? (f < base ? base : f) : from;
				to = block->stop > to ? (block->stop > top ? top : block->stop) : to;
				*prev = node->next;
				free(node);
				continue;
			}
			prev = &node->next;
		}
		uint8_t* map = codeMapFor(jit, kind);
		if (!map || from >= to) {
			continue;
		}
		memset(&map[from >> 2], 0, (to - from + 3) >> 2);
		for (struct PageNode* node = jit->pages[kind][page]; node; node = node->next) {
			uint32_t f = node->block->start & ~3u;
			uint32_t t = node->block->stop;
			f = f < from ? from : f;
			t = t > to ? to : t;
			if (f < t) {
				markWords(jit, map, node->block, f, t);
			}
		}
	}
}

// Throws away every block with code in a slot, with its careful copy or the block it copies, so nothing
// leads into the slot any more and it can be laid out again. Jumps into those blocks from others are
// pointed back at their stubs, as when a block's code changes. The slot's lists hold all its blocks,
// removed ones too, so only those are looked at.
static void evictSlot(struct Jit* jit, int victim) {
	struct CodeSlot* const slot = &jit->slots[victim];
	jit->evictedCount = 0;
	for (size_t i = 0; i < slot->hotCount; ++i) {
		evictBlock(jit, slot->hot[i]);
	}
	for (size_t i = 0; i < slot->coldCount; ++i) {
		evictBlock(jit, slot->cold[i]);
	}
	int const inSlot = jit->evictedCount;
	// A block and its careful copy go together: each points at the other.
	for (int i = 0; i < jit->evictedCount; ++i) {
		struct Block* block = jit->evicted[i];
		if (block->twin) {
			evictBlock(jit, block->twin);
		}
		if (block->parent) {
			evictBlock(jit, block->parent);
		}
	}
	for (int i = 0; i < jit->evictedCount; ++i) {
		struct Block* block = jit->evicted[i];
		removeBlock(jit, block);
		// Off the dormant list it may wait on
		struct Block** prev = &jit->dormant[hashBlock(blockKey(block->pc))];
		while (*prev && *prev != block) {
			prev = &(*prev)->dormantNext;
		}
		if (*prev) {
			*prev = block->dormantNext;
		}
	}
	// The slot's lists empty, and those of the few blocks from other slots that go with them
	slot->hotCount = 0;
	slot->coldCount = 0;
	slot->live = 0;
	for (int i = inSlot; i < jit->evictedCount; ++i) {
		struct Block* block = jit->evicted[i];
		struct CodeSlot* other = &jit->slots[slotOf(jit, block->entry)];
		dropRange(other->hot, &other->hotCount, block);
		if (block->cold) {
			other = &jit->slots[slotOf(jit, block->cold)];
			dropRange(other->cold, &other->coldCount, block);
		}
	}
	dropPages(jit);
	for (int i = 0; i < jit->evictedCount; ++i) {
		struct Block* block = jit->evicted[i];
		if (block->allPrev) {
			block->allPrev->allNext = block->allNext;
		} else {
			jit->allBlocks = block->allNext;
		}
		if (block->allNext) {
			block->allNext->allPrev = block->allPrev;
		}
		free(block->sites);
		free(block->bytes);
		free(block->out);
		free(block->entries);
		free(block);
	}
	// Whatever else still points into the slot's code
	uint8_t* const lo = jit->codeStart + (size_t) victim * JIT_SLOT;
	uint8_t* const hi = lo + JIT_SLOT;
	for (int i = 0; i < LOOKUP_SIZE; ++i) {
		uint8_t* entry = jit->lookup[i].entry;
		if (entry >= lo && entry < hi) {
			emptyLookup(jit, &jit->lookup[i]);
		}
	}
	memset(jit->siteCache, 0, sizeof(jit->siteCache));
	for (int i = 0; i < TINY_ROUTINES; ++i) {
		if (jit->tiny[i].code >= lo && jit->tiny[i].code < hi) {
			jit->tiny[i].code = NULL;
		}
	}
	++jit->reclaims;
	++jit->codeEpoch;
	jit->evictedCount = 0;
}

// The code memory is full: the slot whose blocks still in use take the fewest bytes is emptied. Neither
// the slot being filled nor that of a block whose careful copy is being compiled can go.
uint8_t* jitReclaimSlot(struct Jit* jit) {
	int const used = (int) ((size_t) (jit->freshNext - jit->codeStart) / JIT_SLOT);
	// ARQMDL_JIT_NO_RECLAIM: a full code memory is flushed, to compare
	if (debug.noReclaim || used < 2 || used > jit->slotCount) {
		return NULL;
	}
	int pinned = -1;
	int pinnedCold = -1;
	if (jit->pinned) {
		pinned = slotOf(jit, jit->pinned->entry);
		pinnedCold = jit->pinned->cold ? slotOf(jit, jit->pinned->cold) : -1;
	}
	int victim = -1;
	for (int i = 0; i < used; ++i) {
		if (i == jit->currentSlot || i == pinned || i == pinnedCold) {
			continue;
		}
		if (victim < 0 || jit->slots[i].live < jit->slots[victim].live) {
			victim = i;
		}
	}
	if (victim < 0) {
		return NULL;
	}
	evictSlot(jit, victim);
	return jit->codeStart + (size_t) victim * JIT_SLOT;
}

size_t jitCodeUsed(struct Jit* jit, size_t* size) {
	if (size) {
		*size = jit ? jit->codeSize : 0;
	}
	// (past every stretch laid out: the bodies' cursor can be below cold code already there)
	return jit ? (size_t) ((jit->freshNext ? jit->freshNext : jit->codeNext) - jit->codeStart) : 0;
}

// Called after a save state is loaded: compiled code carries on unless what it was compiled from
// changed, and the run loop starts afresh.
void jitStateLoaded(struct Jit* jit, bool codeChanged) {
	if (!jit) {
		return;
	}
	if (codeChanged) {
		jitFlush(jit);
	}
	jit->stepping = false;
	jit->steps = 0;
	jit->midResume = false;
	jit->irqReturn = ~0u;
	jit->runEnd = ~0u;
	jit->nextEvent = 0;
}

// Forgets what has been learned about which code rewrites itself, as after a reset.
void jitForgetRewrites(struct Jit* jit) {
	memset(jit->smcCount, 0, jit->smcWords);
	memset(jit->smcShapes, 0, jit->smcWords);
	memset(jit->formSets, 0, sizeof(jit->formSets));
}

// Whether any block covers the page an address is in.
bool jitCovers(struct Jit* jit, uint32_t address) {
	int kind = jit ? codeKindOf(jit, address) : CODE_NONE;
	if (!jit || !jit->pages[kind]) {
		return false;
	}
	return jit->pages[kind][canonical(jit, kind, address) >> PAGE_SHIFT] != NULL;
}

const uint8_t* jitCodePages(struct Jit* jit) {
	return jit ? jit->codePages : NULL;
}

// The board's frame, for what is counted per frame.
static uint32_t frameNow(const struct Jit* jit) {
	return jit->board.frame ? (uint32_t) *jit->board.frame : 0;
}

// Removes the blocks whose instructions overlap [start, stop). Returns true if one of them holds
// currentOffset.
static bool removeBlocks(struct Jit* jit, int kind, uint32_t start, uint32_t stop, uint32_t currentOffset) {
	bool current = false;
	uint8_t* map = codeMapFor(jit, kind);
	for (uint32_t page = start >> PAGE_SHIFT; page <= (stop - 1) >> PAGE_SHIFT && page < jit->pageCount[kind]; ++page) {
		uint32_t base = page << PAGE_SHIFT;
		uint32_t top = base + (1 << PAGE_SHIFT);
		// The part of the page the dropped blocks covered.
		uint32_t dirtyFrom = top;
		uint32_t dirtyTo = base;
		struct PageNode** prev = &jit->pages[kind][page];
		while (*prev) {
			struct PageNode* node = *prev;
			struct Block* block = node->block;
			if (block->valid && block->start < stop && block->stop > start) {
				if (currentOffset >= block->start && currentOffset < block->stop) {
					current = true;
				}
				removeBlock(jit, block);
			}
			if (!block->valid) {
				uint32_t from = block->start & ~3u;
				if (from < dirtyFrom) {
					dirtyFrom = from < base ? base : from;
				}
				if (block->stop > dirtyTo) {
					dirtyTo = block->stop > top ? top : block->stop;
				}
				*prev = node->next;
				free(node);
				continue;
			}
			prev = &node->next;
		}
		// Words there stay marked while a remaining block still covers them. Marks combine by priority,
		// so marking just this part again gives the same result as marking the whole page.
		if (map && dirtyFrom < dirtyTo) {
			memset(&map[dirtyFrom >> 2], 0, (dirtyTo - dirtyFrom + 3) >> 2);
			for (struct PageNode* node = jit->pages[kind][page]; node; node = node->next) {
				uint32_t from = node->block->start & ~3u;
				uint32_t to = node->block->stop;
				from = from < dirtyFrom ? dirtyFrom : from;
				to = to > dirtyTo ? dirtyTo : to;
				if (from < to) {
					markWords(jit, map, node->block, from, to);
				}
			}
		}
	}
	return current;
}

// The instruction running now: PIP, as the exact CPU keeps it and syncSite sets it for compiled code.
static uint32_t currentInstruction(struct Jit* jit) {
	return jit->cpu->PIP;
}

// Called when guest memory in [address, address + size) changes other than through the CPU's stores:
// the blocks compiled from it are removed. If the running block is one of them, compiled code is made to
// leave at its next check. ROM never changes; a change there (none on Model 2) throws all code away.
void jitInvalidate(struct Jit* jit, uint32_t address, uint32_t size) {
	if (!jit) {
		return;
	}
	int kind = codeKindOf(jit, address);
	if (kind && !ramKind(jit, kind)) {
		jit->flushRequested = true;
		yield(jit);
		return;
	}
	if (!jit->pages[kind]) {
		return;
	}
	uint32_t start = canonical(jit, kind, address);
	++jit->codeWrites;
	syncSite(jit);
	uint32_t current = jit->jitRunning ? canonical(jit, kind, currentInstruction(jit)) : ~0u;
	if (removeBlocks(jit, kind, start, start + size, current) && jit->jitRunning) {
		// The running block changed under itself, so leave at the next instruction boundary.
		yield(jit);
	}
}

// The bits of a word that compiled code can read from it when it runs: all of a MEMB instruction's
// displacement word (the word before it is the instruction, in an address mode that has one). Returns 0
// for none.
static uint32_t patchField(const struct Jit* jit, uint32_t word, uint32_t before) {
	(void) jit;
	(void) word;
	if ((before >> 24) < 0x80 || !(before & 0x1000)) {
		return 0;
	}
	unsigned const mode = (before >> 10) & 0xf;
	return mode == 0x5 || mode >= 0xc ? ~0u : 0;
}

// Called when a store changes a RAM word the map marks. Rewrites are counted, and later compiles decide
// by that count. A displacement word compiled to be read as it runs needs nothing done; neither does a
// checked word. Anything else removes the blocks compiled from the word.
static void wordWritten(struct Jit* jit, int kind, uint32_t address) {
	uint8_t* map = codeMapFor(jit, kind);
	uint32_t word = address & ~3u;
	uint32_t offset = canonical(jit, kind, word);
	uint8_t mark = map[offset >> 2];
	if (!mark) {
		return;
	}
	int index = smcIndex(jit, kind, offset);
	uint32_t old = jit->smcWord[index];
	uint32_t now = codeFetch32(jit, word);
	if (now == old) {
		return;
	}
	++jit->codeWrites;
	syncSite(jit);
	// Every rewrite counts, so a word the game keeps changing is still compiled to be read as it runs.
	uint32_t field = offset >= 4 ? patchField(jit, now, codeFetch32(jit, word - 4)) : 0;
	bool sameShape = field && !((now ^ old) & ~field);
	if (jit->smcCount[index] < 255) {
		++jit->smcCount[index];
	}
	if (!sameShape) {
		// A game loading code here now and then isn't rewriting it as it runs.
		uint16_t frame = (uint16_t) frameNow(jit);
		if ((uint16_t) (frame - jit->smcShapeFrame[index]) > REWRITE_FRAMES) {
			jit->smcShapes[index] = 0;
		}
		jit->smcShapeFrame[index] = frame;
		if (jit->smcShapes[index] < 255) {
			++jit->smcShapes[index];
		}
	}
	jit->smcWord[index] = now;
	if (mark == CODE_MAP_CHECKED || (mark == CODE_MAP_PATCHABLE && sameShape)) {
		++jit->patchWrites;
		return;
	}
	++jit->invalidations;
	if (debug.smcLog) {
		static int logged;
		if (logged++ < 30) {
			fprintf(stderr, "write %08X: %08X -> %08X mark %d\n", address, old, now, mark);
		}
	}
	uint32_t current = jit->jitRunning ? canonical(jit, kind, currentInstruction(jit)) : ~0u;
	if (removeBlocks(jit, kind, offset, offset + 4, current) && jit->jitRunning) {
		yield(jit);
	}
}

// Called by the board's store path, and by compiled stores, for every store that could have landed on
// code.
void jitCodeWritten(struct Jit* jit, uint32_t address, int size) {
	if (!jit) {
		return;
	}
	int kind = codeKindOf(jit, address);
	if (!ramKind(jit, kind)) {
		return;
	}
	for (uint32_t word = address & ~3u; word < address + (uint32_t) size; word += 4) {
		wordWritten(jit, kind, word);
	}
}

// Called from compiled stores, after the store, when the code maps flag the word.
void jitHelperCodeWrite(struct Jit* jit, uint32_t address) {
	jit->siteValid = true;
	syncSite(jit);
	wordWritten(jit, codeKindOf(jit, address), address);
	jit->siteValid = false;
}

// All compiled code goes before any more of it runs.
static void flushSoon(struct Jit* jit) {
	if (jit->jitRunning) {
		jit->flushRequested = true;
		yield(jit);
	} else {
		jitFlush(jit);
	}
}

// Enters a block in the hash table, and in the small direct-mapped table the dispatcher tries first.
static void registerBlock(struct Jit* jit, struct Block* block) {
	uint32_t key = blockKey(block->pc);
	uint32_t h = hashBlock(key);
	block->hashNext = jit->hash[h];
	jit->hash[h] = block;
	struct LookupEntry* entry = &jit->lookup[lookupHash(key)];
	entry->key = key;
	entry->entry = block->entry;
	addPages(jit, block);
}

// Instructions compiled to read their displacement at run time may come back with a different one.
static bool sameCode(struct Jit* jit, const struct Block* block, const uint8_t* code) {
	uint32_t size = block->stop - block->start;
	if (!block->patchable) {
		return !memcmp(code, block->bytes, size);
	}
	for (uint32_t i = 0; i < size / 4; ++i) {
		uint32_t now;
		uint32_t then;
		memcpy(&now, code + i * 4, 4);
		memcpy(&then, block->bytes + i * 4, 4);
		uint32_t ignored = 0;
		if (i > 0) {
			// The word after a patchable instruction's first.
			int index = instIndex(block, block->pc + (i - 1) * 4);
			uint32_t before;
			memcpy(&before, block->bytes + (i - 1) * 4, 4);
			if (index >= 0 && index < 64 && ((block->patchable >> index) & 1)) {
				ignored = patchField(jit, then, before);
			}
		}
		if ((now ^ then) & ~ignored) {
			return false;
		}
	}
	return true;
}

// Whether the game keeps changing a word into other instructions as it runs.
static bool reshaped(struct Jit* jit, int kind, uint32_t address) {
	if (!ramKind(jit, kind)) {
		return false;
	}
	return jit->smcShapes[smcIndex(jit, kind, canonical(jit, kind, address))] >= SPLIT_THRESHOLD;
}

// A rewritten word's known forms are kept in a small hash table.
static struct FormSet* formSet(struct Jit* jit, int kind, uint32_t address) {
	uint32_t index = (uint32_t) smcIndex(jit, kind, canonical(jit, kind, address));
	return &jit->formSets[(index * 0x9E3779B1u) >> (32 - FORM_SET_BITS)];
}

// Whether a word has gone through more forms than the table keeps, so keeping them doesn't pay.
static bool formsKeepChanging(struct Jit* jit, int kind, uint32_t address) {
	struct FormSet* set = formSet(jit, kind, address);
	return set->word == (uint32_t) smcIndex(jit, kind, canonical(jit, kind, address)) + 1 && set->dropped >= FORM_DROP_LIMIT;
}

// A rewritten word is compiled to check which form it holds when it runs. One whose forms keep changing
// too gets a block of its own, so a new form only costs that block.
static bool alone(struct Jit* jit, int kind, uint32_t address) {
	return reshaped(jit, kind, address) && formsKeepChanging(jit, kind, address);
}

// Whether an instruction is compiled to read its displacement word when it runs, so one form covers
// them all: a load, store, lda or bx with one (not the IP-relative mode, whose address is the word plus
// the instruction's own).
static bool patchableInst(const struct Inst* in) {
	return (in->kind == I_MEM || in->kind == I_BX) && in->words == 2 && in->mode != ADDR_IP_DISP;
}

// Whether a block dates from before a word in it became one the game keeps rewriting or patching.
static bool outdated(struct Jit* jit, const struct Block* block) {
	int kind = block->codeKind;
	uint32_t address = block->pc;
	for (int i = 0; i < block->count; ++i) {
		if (reshaped(jit, kind, address)) {
			return true;
		}
		bool const two = (block->twoWords >> i) & 1;
		if (two && i < 64 && !((block->patchable >> i) & 1) &&
		    jit->smcCount[smcIndex(jit, kind, canonical(jit, kind, address + 4))] >= PATCH_THRESHOLD) {
			struct Inst in;
			decodeInst(&in, address, codeFetch32(jit, address), codeFetch32(jit, address + 4));
			if (patchableInst(&in)) {
				return true;
			}
		}
		address += two ? 8 : 4;
	}
	return false;
}

// The mask of a form's bits that tell it apart: a patchable form's displacement is in its next word, so
// all of its first word counts.
static uint32_t formMask(const struct Inst* form) {
	(void) form;
	return ~0u;
}

// Moves the form the word holds now to the front of those seen there, then decodes them all.
static void learnForms(struct Jit* jit, int kind, uint32_t address, uint32_t opcode, uint32_t next, struct Poly* poly) {
	struct FormSet* set = formSet(jit, kind, address);
	uint32_t word = (uint32_t) smcIndex(jit, kind, canonical(jit, kind, address)) + 1;
	if (set->word != word) {
		set->word = word;
		set->count = 0;
		set->dropped = 0;
	}
	int at = 0;
	while (at < set->count && set->ops[at] != opcode) {
		++at;
	}
	if (at == set->count) {
		if (set->count < MAX_FORMS) {
			++set->count;
		} else {
			--at;
			if (set->dropped < 255) {
				++set->dropped;
			}
		}
	}
	memmove(&set->ops[1], &set->ops[0], at * sizeof(*set->ops));
	set->ops[0] = opcode;
	poly->count = set->count;
	for (int i = 0; i < set->count; ++i) {
		struct Inst* form = &poly->forms[i];
		decodeInst(form, address, set->ops[i], next);
		poly->masks[i] = formMask(form);
	}
}

// A block whose code was copied away and back again doesn't need recompiling.
static struct Block* revive(struct Jit* jit, uint32_t key) {
	struct Block** prev = &jit->dormant[hashBlock(key)];
	for (; *prev; prev = &(*prev)->dormantNext) {
		struct Block* block = *prev;
		if (blockKey(block->pc) != key) {
			continue;
		}
		// A head's check left in a block that is no longer one would leave at its start forever.
		if (block->idleHead != jitIsIdleHead(jit, key)) {
			continue;
		}
		const uint8_t* code = jitCodePointer(jit, block->pc);
		if (!code || !sameCode(jit, block, code) || outdated(jit, block)) {
			continue;
		}
		*prev = block->dormantNext;
		block->valid = true;
		countLive(jit, block, true);
		int kind = block->codeKind;
		if (ramKind(jit, kind)) {
			for (uint32_t offset = block->start & ~3u; offset < block->stop; offset += 4) {
				jit->smcWord[smcIndex(jit, kind, offset)] = codeFetch32(jit, jit->board.code[kind - 1].address + offset);
			}
		}
		registerBlock(jit, block);
		++jit->revived;
		return block;
	}
	return NULL;
}

static void idleSpan(struct Jit* jit, const struct Block* block, const struct Inst* last);

enum {
	// The most blocks a warm list holds.
	WARM_MOST = 1 << 16,
};

// parent: for a block's careful copy, the block itself, whose instructions it compiles the same way.
static struct Block* compileBlock(struct Jit* jit, uint32_t pc, const struct Block* parent) {
	bool careful = parent != NULL;
	uint32_t limit = careful ? parent->end : 0;
	struct Inst insts[MAX_BLOCK_INSTS];
	struct Poly polys[MAX_BLOCK_INSTS];
	int polyCount = 0;
	uint64_t polymorphic = 0;
	uint64_t twoWords = 0;
	int kind = codeKindOf(jit, pc);
	const struct JitCodeMemory* memory = &jit->board.code[kind - 1];
	int count = 0;
	// Each form of a rewritten word is compiled, so all of them count against the block's size.
	int units = 0;
	uint32_t address = pc;
	while (count < MAX_BLOCK_INSTS) {
		uint32_t opcode = codeFetch32(jit, address);
		uint32_t next = codeFetch32(jit, address + 4);
		struct Inst* in = &insts[count];
		decodeInst(in, address, opcode, next);
		// An instruction whose displacement word lies past its memory is left to the exact CPU.
		if (in->words == 2 && address + 4 - memory->address >= memory->size) {
			break;
		}
		bool ends = instEndsBlock(in) || jitStepOnly(in);
		if (careful ? (parent->polymorphic >> count) & 1 : reshaped(jit, kind, address)) {
			// The block continues past a form that ends it, unless all the forms do.
			struct Poly* poly = &polys[polyCount];
			learnForms(jit, kind, address, opcode, next, poly);
			if (count && units + poly->count + 1 > MAX_BLOCK_INSTS) {
				break;
			}
			++polyCount;
			units += poly->count;
			in->poly = poly;
			polymorphic |= 1ull << count;
			for (int i = 0; i < poly->count; ++i) {
				ends = ends && (instEndsBlock(&poly->forms[i]) || jitStepOnly(&poly->forms[i]));
			}
		}
		if (in->words == 2) {
			twoWords |= 1ull << count;
		}
		++count;
		++units;
		address += 4 * in->words;
		if (ends || units >= MAX_BLOCK_INSTS) {
			break;
		}
		if (codeKindOf(jit, address) != kind || address == limit) {
			break;
		}
		if (!careful && (alone(jit, kind, address) || alone(jit, kind, address - 4))) {
			break;
		}
	}
	if (!count) {
		return NULL;
	}
	uint32_t end = address;
	uint64_t patchable = 0;
	if (ramKind(jit, kind)) {
		for (int i = 0; i < count; ++i) {
			bool patch = false;
			if (careful) {
				patch = (parent->patchable >> i) & 1;
			} else if (patchableInst(&insts[i])) {
				uint32_t offset = canonical(jit, kind, insts[i].address + 4);
				patch = jit->smcCount[smcIndex(jit, kind, offset)] >= PATCH_THRESHOLD;
			}
			if (!insts[i].poly && patch) {
				insts[i].patchable = true;
				patchable |= 1ull << i;
				++jit->patchableCompiles;
			}
		}
	}

	struct Block* block = calloc(1, sizeof(*block));
	if (!block) {
		return NULL;
	}
	block->pc = pc;
	block->end = end;
	block->careful = careful;
	block->patchable = patchable;
	block->polymorphic = polymorphic;
	block->count = count;
	block->twoWords = twoWords;
	block->codeKind = kind;
	block->start = canonical(jit, kind, pc);
	block->stop = block->start + (end - pc);
	if (ramKind(jit, kind)) {
		for (uint32_t offset = block->start & ~3u; offset < block->stop; offset += 4) {
			jit->smcWord[smcIndex(jit, kind, offset)] = codeFetch32(jit, memory->address + offset);
		}
	}
	block->valid = true;
	block->idleHead = jitIsIdleHead(jit, blockKey(pc));
	if (careful) {
		block->entries = calloc(count, sizeof(*block->entries));
	}

	// A full code memory reclaims a slot to make room, but not the one the block this copies is in.
	jit->pinned = parent;
	bool const compiled = backendCompile(jit, block, insts, count);
	jit->pinned = NULL;
	if (!compiled) {
		free(block->sites);
		free(block->out);
		free(block->entries);
		free(block);
		return NULL;
	}
	idleSpan(jit, block, &insts[count - 1]);
	addRanges(jit, block);
	countLive(jit, block, true);
	block->allNext = jit->allBlocks;
	block->allPrev = NULL;
	if (jit->allBlocks) {
		jit->allBlocks->allPrev = block;
	}
	jit->allBlocks = block;
	if (!ramKind(jit, kind) && !careful && jit->madeCount < WARM_MOST) {
		if (!jit->made) {
			jit->made = malloc(WARM_MOST * sizeof(*jit->made));
		}
		if (jit->made) {
			jit->made[jit->madeCount++] = blockKey(pc);
		}
	}
	if (careful) {
		// A careful copy is reached only from its block's checks, but is thrown away with the code like
		// any block.
		addPages(jit, block);
	} else {
		block->cached = true;
		// Once copied back, rewritten words could hold forms the block wasn't compiled for.
		if (ramKind(jit, kind) && !polymorphic) {
			block->bytes = malloc(block->stop - block->start);
			memcpy(block->bytes, jitCodePointer(jit, pc), block->stop - block->start);
		}
		registerBlock(jit, block);
	}
	++jit->compiled;
	if (debug.dumpDir) {
		char path[512];
		snprintf(path, sizeof(path), "%s/%08X%s.bin", debug.dumpDir, pc, careful ? "c" : "");
		FILE* f = fopen(path, "wb");
		if (f) {
			const uint8_t* stop = block->cold && backendColdSide(jit, block->entry) ? jit->coldNext : jit->codeNext;
			fwrite(block->entry, 1, stop - block->entry, f);
			fclose(f);
		}
	}
	return block;
}

// With ARQMDL_JIT_PERFMAP set, writes each piece of compiled code's address and name to a perf map file,
// so a profile shows guest blocks by address.
void jitNameCode(const void* start, const void* end, const char* name) {
	FILE* const map = debug.perfMap;
	if (map && end > start) {
		fprintf(map, "%lx %lx %s\n", (unsigned long) (uintptr_t) start, (unsigned long) ((const uint8_t*) end - (const uint8_t*) start), name);
		fflush(map);
	}
}

// A block's two pieces: its body and its cold part.
void jitNameBlock(const struct Block* block, const void* bodyEnd, const void* cold, const void* end) {
	char name[32];
	snprintf(name, sizeof(name), "b%08X%s%s", block->pc, block->careful ? "c" : "", block->polymorphic ? "p" : "");
	jitNameCode(block->entry, bodyEnd, name);
	strcat(name, ".cold");
	jitNameCode(cold, end, name);
}

enum {
	// Times a block's start is stepped through before it's compiled.
	COMPILE_AFTER = 2,
};

// Times a block's start is stepped through before it's compiled.
static int compileAfter(void) {
	return COMPILE_AFTER;
}

// Returns the block for a PC: an existing one, one brought back unchanged from before a rewrite, or a
// new one.
static struct Block* getBlock(struct Jit* jit, uint32_t pc) {
	uint32_t key = blockKey(pc);
	struct Block* block = findBlock(jit, key);
	if (block) {
		return block;
	}
	block = revive(jit, key);
	if (block) {
		return block;
	}
	// Code met for the first times is stepped through, and compiled when it comes round again: much of
	// what a game runs as it starts up runs once. The exact CPU then steps to the end of the block
	// without looking each instruction up.
	uint8_t* seen = &jit->seenCount[lookupHash(key)];
	if (*seen < compileAfter()) {
		++*seen;
		++jit->deferred;
		jit->coldPc = pc;
		jit->coldLeft = MAX_BLOCK_INSTS;
		return NULL;
	}
	block = compileBlock(jit, pc, NULL);
	if (!block) {
		++jit->flushReasons[1];
		jitFlush(jit);
		block = compileBlock(jit, pc, NULL);
	}
	return block;
}

enum {
	// Runs' ends that fall inside a block, within CAREFUL_FRAMES frames, before it gets a careful copy.
	CAREFUL_AFTER = 8,
	CAREFUL_FRAMES = 60,
	// At most this share of the code memory goes to careful copies between flushes; past it, the exact
	// CPU steps to the run's end.
	CAREFUL_SHARE = 3,
};

// Whether careful copies have taken their share of the code memory since it was last emptied.
static bool carefulFull(const struct Jit* jit) {
	return jit->carefulBytes - jit->carefulAtFlush > jit->codeSize / CAREFUL_SHARE;
}

// Returns a block's careful copy, compiled the first time one of its checks fires, or NULL if there's
// no room before the next flush.
static struct Block* twinOf(struct Jit* jit, struct Block* block) {
	if (block->twin && !block->twin->valid) {
		block->twin->parent = NULL;
		block->twin = NULL;
	}
	if (!block->twin) {
		block->twin = compileBlock(jit, block->pc, block);
		if (block->twin) {
			block->twin->parent = block;
		}
	}
	return block->twin;
}

// Patches a block's exit to jump straight to its target, now that the target exists.
static void linkExit(struct Jit* jit, struct Link* link, struct Block* target) {
	(void) jit;
	if (!link->from->valid || link->to || !target->valid || link->formMiss) {
		return;
	}
	if (link->careful && link->index >= target->count) {
		return;
	}
	link->to = target;
	link->nextIncoming = target->incoming;
	target->incoming = link;
	backendPatchJump(link->site, link->careful ? target->entries[link->index] : target->entry);
}

// Whether there is memory at a PC to compile from: a word-aligned address in a memory code runs from.
static bool compilable(struct Jit* jit, uint32_t pc) {
	return !(pc & 3) && codeKindOf(jit, pc) != CODE_NONE;
}

// Compiled code assumes the CPU is as it leaves it: no load or store of several words stalled part way,
// which only the exact CPU takes up again.
static bool compiledMayRun(struct Jit* jit, uint32_t pc) {
	return !jit->cpu->stallState.burstMode && compilable(jit, pc);
}

// The words an instruction takes: two for a MEMB instruction with a displacement, as the exact CPU's
// i960_get_ea fetches it.
static uint32_t instWords(uint32_t opcode) {
	if ((opcode >> 24) < 0x80 || !(opcode & 0x1000)) {
		return 1;
	}
	unsigned const mode = (opcode >> 10) & 0xf;
	return mode == 0x5 || mode >= 0xc ? 2 : 1;
}

// ---- Idle loops learned at run time (as arqGBA's): a loop compiled code goes round, probed with the
// exact CPU twice, then skipped while what it reads stays the same. On Model 2 a run is a microsecond
// (about 25 cycles), less than the room a probe or a skip needs (idleCheck), so these find little there.

// Memory a time round may read: memory, not the board's registers (whose reads may do something).
static bool idleReadable(struct Jit* jit, uint32_t address, int size) {
	(void) size;
	return jit->board.readPage[address >> BOARD_PAGE_SHIFT] != NULL;
}

static uint32_t idlePeek(struct Jit* jit, uint32_t address, int size) {
	const uint8_t* page = jit->board.readPage[address >> BOARD_PAGE_SHIFT];
	uint32_t const at = address & ((1u << BOARD_PAGE_SHIFT) - 1);
	switch (size) {
	case 4: {
		uint32_t v;
		memcpy(&v, page + at, 4);
		return v;
	}
	case 2: {
		uint16_t v;
		memcpy(&v, page + at, 2);
		return v;
	}
	default:
		return page[at];
	}
}

static bool idleOverlaps(const struct IdleRead* a, uint32_t address, int size) {
	return address < a->address + a->size && a->address < address + size;
}

// Each time round's reads and writes, in order; the two times round must match.
static void idleLog(struct Jit* jit, uint32_t address, int size, uint32_t value, bool write) {
	int lap = jit->idleLap - 1;
	if (jit->idleAccesses[lap] == IDLE_ACCESSES) {
		jit->idleBad = true;
		return;
	}
	jit->idleAccess[lap][jit->idleAccesses[lap]++] = (struct IdleAccess) { address, value, size, write };
}

bool jitIdleProbing(const struct Jit* jit) {
	return jit && jit->idleProbing;
}

void jitIdleRead(struct Jit* jit, uint32_t address, int size, uint32_t value) {
	if (!idleReadable(jit, address, size)) {
		jit->idleBad = true;
		return;
	}
	// ROM doesn't change.
	int kind = codeKindOf(jit, address);
	if (!kind || ramKind(jit, kind) || jit->board.writePage[address >> BOARD_PAGE_SHIFT]) {
		idleLog(jit, address, size, value, false);
	}
}

// Writes go to memory.
void jitIdleWrite(struct Jit* jit, uint32_t address, uint32_t value, int size) {
	if (!jit->board.writePage[address >> BOARD_PAGE_SHIFT]) {
		jit->idleBad = true;
		return;
	}
	if (size < 4) {
		value &= (1u << (size * 8)) - 1;
	}
	idleLog(jit, address, size, value, true);
}

// From the second time round: what it reads without having written it first, to check on arrival, and
// what each address it writes is left holding, to write when skipping.
static bool idleSummarize(struct Jit* jit, struct IdleLoop* loop) {
	const struct IdleAccess* log = jit->idleAccess[1];
	int count = jit->idleAccesses[1];
	loop->reads = 0;
	loop->writes = 0;
	for (int i = 0; i < count; ++i) {
		struct IdleRead access = { log[i].address, log[i].value, log[i].size };
		if (log[i].write) {
			int w = 0;
			while (w < loop->writes && !(loop->write[w].address == access.address && loop->write[w].size == access.size)) {
				++w;
			}
			for (int o = 0; o < loop->writes; ++o) {
				// A narrower or wider write over another would need the two merged, which isn't handled.
				if (o != w && idleOverlaps(&loop->write[o], access.address, access.size)) {
					return false;
				}
			}
			if (w == loop->writes) {
				if (loop->writes == IDLE_READS) {
					return false;
				}
				++loop->writes;
			}
			loop->write[w] = access;
			continue;
		}
		bool own = false;
		for (int w = 0; w < loop->writes && !own; ++w) {
			own = idleOverlaps(&loop->write[w], access.address, access.size);
		}
		if (own) {
			continue;
		}
		if (loop->reads == IDLE_READS) {
			return false;
		}
		loop->read[loop->reads++] = access;
	}
	return true;
}

// What a time round depends on.
static void idleCapture(struct Jit* jit, struct IdleState* s) {
	struct I960* cpu = jit->cpu;
	memset(s, 0, sizeof(*s));
	memcpy(s->r, cpu->r, sizeof(s->r));
	s->AC = cpu->AC;
	s->PC = cpu->PC;
	s->IP = cpu->IP;
	s->rcachePos = cpu->rcachePos;
}

static uint32_t idleHash(const struct IdleState* s) {
	const uint32_t* words = (const uint32_t*) s;
	uint32_t h = 2166136261u;
	for (size_t i = 0; i < sizeof(*s) / 4; ++i) {
		h = (h ^ words[i]) * 16777619u;
	}
	return h;
}

// Skips the times round that end before the run does: their writes are made and their cycles counted.
// A time round that would cross the run's end is left to run, so the run ends where it would.
static void idleSkip(struct Jit* jit, const struct IdleLoop* loop) {
	struct I960* cpu = jit->cpu;
	int32_t room = cpu->icount;
	if (room <= loop->period) {
		return;
	}
	for (int i = 0; i < loop->writes; ++i) {
		const struct IdleRead* w = &loop->write[i];
		jit->board.write(w->address, w->value, w->size);
	}
	int32_t add = (room - 1) / loop->period * loop->period;
	cpu->icount -= add;
	++jit->idleSkipped;
}

// Goes round from here twice with the exact CPU, within the run; it's a loop if the two times round match.
static void idleProbe(struct Jit* jit, const struct IdleState* start) {
	struct I960* cpu = jit->cpu;
	int32_t from = cpu->icount;
	int32_t period = 0;
	struct IdleState now;
	jit->idleLap = 1;
	jit->idleAccesses[0] = 0;
	jit->idleAccesses[1] = 0;
	jit->idleBad = false;
	jit->idleProbing = true;
	bool found = false;
	int indirect = 0;
	for (int i = 0; i < IDLE_PROBE_STEPS && !jit->idleBad; ++i) {
		if (jit->idleLap == 2) {
			struct Inst in;
			decodeInst(&in, cpu->IP, codeFetch32(jit, cpu->IP), codeFetch32(jit, cpu->IP + 4));
			// ret, bx and the like: where they go is worked out as they run.
			indirect += in.kind == I_BX || (in.kind == I_EXECUTE && instEndsBlock(&in));
		}
		jit->board.step();
		if (cpu->icount <= 0 || cpu->stallState.burstMode || cpu->stalled) {
			break;
		}
		if (codeKindOf(jit, cpu->IP) == CODE_NONE || ramKind(jit, codeKindOf(jit, cpu->IP))) {
			break;
		}
		if (cpu->IP != start->IP) {
			continue;
		}
		idleCapture(jit, &now);
		if (memcmp(&now, start, sizeof(now))) {
			continue;
		}
		if (jit->idleLap == 1) {
			period = from - cpu->icount;
			from = cpu->icount;
			jit->idleLap = 2;
			continue;
		}
		// A loop with no indirect branch costs compiled code little to go round, less than leaving for
		// the run loop would.
		found = !jit->idleBad && indirect && from - cpu->icount == period && jit->idleAccesses[0] == jit->idleAccesses[1];
		for (int a = 0; a < jit->idleAccesses[0] && found; ++a) {
			const struct IdleAccess* x = &jit->idleAccess[0][a];
			const struct IdleAccess* y = &jit->idleAccess[1][a];
			found = x->address == y->address && x->value == y->value && x->size == y->size && x->write == y->write;
		}
		break;
	}
	jit->idleProbing = false;
	jit->idleLap = 0;
	uint32_t hash = idleHash(start);
	unsigned slot = hash & 255;
	if (!found) {
		if (jit->idleSeen[slot].fails < 6) {
			++jit->idleSeen[slot].fails;
		}
		jit->idleSeen[slot].wait = (uint8_t) ((1 << jit->idleSeen[slot].fails) - 1);
		return;
	}
	struct IdleLoop* loop = &jit->idleLoops[jit->idleNextLoop];
	if (!idleSummarize(jit, loop)) {
		loop->valid = false;
		return;
	}
	jit->idleSeen[slot].fails = 0;
	jit->idleNextLoop = (jit->idleNextLoop + 1) % IDLE_LOOPS;
	loop->valid = true;
	loop->start = *start;
	loop->period = period;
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

// Counts a probe or a skip at a head; one that keeps probing without ever skipping stops being a head.
static void idleHeadCount(struct Jit* jit, uint32_t ip, bool probe) {
	uint32_t key = blockKey(ip);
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

// A block ending in a branch back to an earlier ROM block: a loop that may be idle.
static void idleSpan(struct Jit* jit, const struct Block* block, const struct Inst* last) {
	if (last->kind != I_B || last->link || last->mask != 8 || last->target >= block->pc || ramKind(jit, block->codeKind) ||
	    last->address - last->target > IDLE_SPAN_BYTES) {
		return;
	}
	uint32_t head = blockKey(last->target);
	for (int i = 0; i < IDLE_SPANS; ++i) {
		if (jit->idleSpans[i].head == head) {
			return;
		}
	}
	jit->idleSpans[jit->idleSpanNext].head = head;
	jit->idleSpans[jit->idleSpanNext].end = blockKey(last->address);
	jit->idleSpans[jit->idleSpanNext].hits = 0;
	jit->idleSpans[jit->idleSpanNext].frame = 0;
	jit->idleSpanNext = (jit->idleSpanNext + 1) % IDLE_SPANS;
	++jit->idleSpanGen;
}

// Called when the run ended in compiled code at block. If that happens often enough in a frame within a
// loop's span, its head becomes an idle head, replacing the one that has skipped least.
static void idleNote(struct Jit* jit, const struct Block* constBlock) {
	struct Block* block = (struct Block*) constBlock;
	if (block->idleSpanGen != jit->idleSpanGen) {
		block->idleSpanGen = jit->idleSpanGen;
		block->idleSpan = 0;
		uint32_t key = blockKey(block->pc);
		for (int i = 0; i < IDLE_SPANS; ++i) {
			uint32_t head = jit->idleSpans[i].head;
			if (head && key >= head && key <= jit->idleSpans[i].end) {
				block->idleSpan = (uint8_t) (i + 1);
				break;
			}
		}
	}
	if (!block->idleSpan) {
		return;
	}
	struct { uint32_t head, end, hits, frame; }* span = (void*) &jit->idleSpans[block->idleSpan - 1];
	if (span->frame != jit->frame) {
		span->frame = jit->frame;
		span->hits = 0;
	}
	if (++span->hits != IDLE_NOMINATE || jitIsIdleHead(jit, span->head)) {
		return;
	}
	for (int i = 0; i < IDLE_HEADS; ++i) {
		if (jit->idleRejected[i] == span->head) {
			return;
		}
	}
	int slot = 0;
	for (int i = 1; i < IDLE_HEADS; ++i) {
		if (jit->idleHeads[i].skips < jit->idleHeads[slot].skips) {
			slot = i;
		}
	}
	uint32_t old = jit->idleHeads[slot].key;
	jit->idleHeads[slot].key = span->head;
	jit->idleHeads[slot].probes = 0;
	jit->idleHeads[slot].skips = 0;
	if (old) {
		idleRecompile(jit, old);
	}
	idleRecompile(jit, span->head);
}

// Called at a ROM address compiled code is about to run from. At a known idle loop's start, skips ahead;
// at an unknown place, probes, unless probes there keep failing. Returns whether the CPU moved on.
static bool idleCheck(struct Jit* jit) {
	struct I960* cpu = jit->cpu;
	int kind = codeKindOf(jit, cpu->IP);
	if (kind == CODE_NONE || ramKind(jit, kind) || cpu->icount < 256) {
		return false;
	}
	struct IdleState now;
	bool captured = false;
	for (int i = 0; i < IDLE_LOOPS; ++i) {
		const struct IdleLoop* loop = &jit->idleLoops[i];
		if (!loop->valid || loop->start.IP != cpu->IP) {
			continue;
		}
		if (!captured) {
			idleCapture(jit, &now);
			captured = true;
		}
		if (memcmp(&now, &loop->start, sizeof(now))) {
			continue;
		}
		bool same = true;
		for (int r = 0; r < loop->reads && same; ++r) {
			same = idlePeek(jit, loop->read[r].address, loop->read[r].size) == loop->read[r].value;
		}
		if (same) {
			idleSkip(jit, loop);
			idleHeadCount(jit, cpu->IP, false);
			return false;
		}
	}
	if (!captured) {
		idleCapture(jit, &now);
	}
	uint32_t hash = idleHash(&now);
	unsigned slot = hash & 255;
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
	idleHeadCount(jit, cpu->IP, true);
	idleProbe(jit, &now);
	return true;
}

// ---- The run loop

// Runs compiled code wherever it can, and the exact CPU around what compiled code leaves to it, until
// the run's cycles are used up.
void jitRunLoop(struct Jit* jit) {
	struct I960* cpu = jit->cpu;
	uint32_t const frame = frameNow(jit);
	if (frame != jit->frame) {
		jit->frame = frame;
		jit->runsInFrame = 0;
	}
	++jit->runsInFrame;
	// The board's events ran since the last run.
	++jit->eventRuns;
	// A run starts where the last one ended, as often as not partway through a block: compiled code that
	// covers it carries on from there (jitRunLoop's mid). Unless the board took an interrupt in between,
	// whose return comes back there.
	jit->stepping = false;
	jit->steps = 0;
	jit->coldLeft = 0;
	jit->jitRunning = false;
	if (cpu->IP == jit->runEnd) {
		jit->midResume = true;
	} else {
		jit->midResume = false;
		jit->irqReturn = jit->runEnd;
	}
	jit->nextEvent = 0;
	// A careful copy to continue in straight away, entered where its block's check fired.
	void* resume = NULL;
	uint32_t resumeKey = ~0u;
	while (cpu->icount > 0) {
		void* resumeHere = resume;
		resume = NULL;
		if (jit->flushRequested) {
			resumeHere = NULL;
			jit->flushRequested = false;
			++jit->flushReasons[0];
			jitFlush(jit);
		}
		uint32_t pc = cpu->IP;
		uint32_t key = blockKey(pc);
		// An idle head left for this keeps going until the run ends, whether looked at or not.
		bool head = jitIsIdleHead(jit, key);
		if (head) {
			jit->idleHeadRuns = jit->eventRuns;
		}
		// The rest of a block met for the first time (getBlock), while it runs on in a straight line.
		if (jit->coldLeft && pc == jit->coldPc) {
			--jit->coldLeft;
			jit->coldPc = pc + 4 * instWords(codeFetch32(jit, pc));
			++jit->stepped;
			jit->board.step();
			continue;
		}
		jit->coldLeft = 0;
		if (jit->steps || jit->stepping || !compiledMayRun(jit, pc)) {
			if (jit->steps) {
				--jit->steps;
			}
			++jit->stepped;
			jit->board.step();
			continue;
		}
		if (head) {
			bool stepped = idleCheck(jit);
			jit->idleHeadRuns = jit->eventRuns;
			if (stepped) {
				continue;
			}
		}
		struct LookupEntry* cached = &jit->lookup[lookupHash(key)];
		void* entry = resumeHere && resumeKey == key ? resumeHere : cached->key == key ? cached->entry : NULL;
		// Back from the last run's end or an interrupt at whatever instruction it came in: compiled code
		// that covers it carries on to its end on the exact CPU, or in its careful copy, rather than in a
		// block compiled from there.
		bool const mid = jit->midResume || pc == jit->irqReturn;
		jit->midResume = false;
		if (pc == jit->irqReturn) {
			jit->irqReturn = ~0u;
		}
		if (!entry && mid && !findBlock(jit, key)) {
			const struct Block* within = blockWithin(jit, pc);
			// The block's careful copy, if it has one, goes on from any of its instructions.
			const struct Block* twin = within ? within->twin : NULL;
			int const index = within ? instIndex(within, pc) : 0;
			if (twin && twin->valid && index < twin->count) {
				entry = twin->entries[index];
			} else if (within) {
				jit->coldPc = pc + 4 * instWords(codeFetch32(jit, pc));
				jit->coldLeft = within->count - index - 1;
				++jit->stepped;
				++jit->midSteps;
				jit->board.step();
				continue;
			}
		}
		if (!entry) {
			struct Block* block = getBlock(jit, pc);
			if (!block) {
				if (jit->coldLeft) {
					jit->coldPc = pc + 4 * instWords(codeFetch32(jit, pc));
					--jit->coldLeft;
				}
				++jit->stepped;
				jit->board.step();
				continue;
			}
			entry = block->entry;
		}
		// A waiting loop is skipped only after a time round entirely in compiled code.
		jit->idleMark = 0;
		jit->jitRunning = true;
		int reason = jit->enter(cpu, entry);
		jit->jitRunning = false;
		++jit->exits[reason];
		jit->nextEvent = 0;
		uint32_t next = jit->exitPc;
		if (reason != EXIT_EXACT) {
			cpu->IP = next;
		}
		switch (reason) {
		case EXIT_CHECK:
			// A check stopped before the run's end (or compiled code yielded): the exact CPU runs on to it.
			jit->stepping = true;
			jit->steps = 1;
			break;
		case EXIT_STEP:
			jit->steps = 1;
			break;
		case EXIT_LOOKUP: {
			// Another block took its slot, so it takes the slot back.
			struct Block* target = findBlock(jit, blockKey(next));
			if (target) {
				struct LookupEntry* slot = &jit->lookup[lookupHash(blockKey(next))];
				slot->key = blockKey(next);
				slot->entry = target->entry;
			}
			break;
		}
		case EXIT_LINK: {
			struct Link* link = jit->exitLink;
			if (link->careful) {
				// The run ends inside the instructions after the check, so continue in the careful copy.
				// Until the run's end has fallen in a block a few times, the exact CPU steps to it
				// instead, as when there's no room for one.
				struct Block* twin = NULL;
				bool const earned = link->from->twin || (link->from->checkFires >= CAREFUL_AFTER && !carefulFull(jit));
				if (!earned) {
					struct Block* from = link->from;
					if (jit->frame - from->firesFrom > CAREFUL_FRAMES) {
						from->checkFires = 0;
						from->firesFrom = jit->frame;
					}
					if (from->checkFires < CAREFUL_AFTER) {
						++from->checkFires;
					}
					++jit->carefulPutOff;
				}
				if (earned && !jit->flushRequested && link->from->valid) {
					// Compiling may flush, or reclaim the code link is in.
					uint64_t epoch = jit->codeEpoch;
					twin = twinOf(jit, link->from);
					if (twin && epoch == jit->codeEpoch && link->index < twin->count) {
						linkExit(jit, link, twin);
						if (compiledMayRun(jit, next)) {
							resume = twin->entries[link->index];
							resumeKey = blockKey(next);
						}
						break;
					}
				}
				jit->stepping = true;
				jit->steps = 1;
				break;
			}
			if (link->formMiss) {
				// When compiled again, the block and any others starting at the word learn the form it
				// holds now.
				++jit->formMisses;
				removeBlock(jit, link->from);
				struct Block* at = findBlock(jit, blockKey(next));
				if (at) {
					removeBlock(jit, at);
				}
				break;
			}
			// A block not met yet is left to the run loop, which steps through it the first time.
			if (!jit->flushRequested && compilable(jit, next) &&
			    (findBlock(jit, blockKey(next)) || jit->seenCount[lookupHash(blockKey(next))] >= compileAfter())) {
				uint64_t epoch = jit->codeEpoch;
				struct Block* target = getBlock(jit, next);
				if (target && epoch == jit->codeEpoch) {
					linkExit(jit, link, target);
				}
			}
			break;
		}
		}
	}
	jit->runEnd = cpu->IP;
}

// Instructions compiled code leaves to the exact CPU: with ARQMDL_JIT_STEP, the kinds in its mask.
bool jitStepOnly(const struct Inst* in) {
	return (debug.stepMask & (1 << in->kind)) != 0;
}

// The instructions the helpers run on the exact CPU are decoded each time; the few a game runs over and
// over are kept decoded.
static const struct Inst* decodeCached(struct Jit* jit, uint32_t opcode, uint32_t address) {
	struct DecodedInst* const slot = &jit->decoded[((address >> 2) ^ (address >> 8)) & 63];
	if (!slot->valid || slot->address != address || slot->opcode != opcode) {
		decodeInst(&slot->in, address, opcode, codeFetch32(jit, address + 4));
		slot->opcode = opcode;
		slot->address = address;
		slot->valid = true;
	}
	return &slot->in;
}

// Runs an instruction compiled code leaves to the exact CPU, as the exact CPU's run loop runs it once
// fetched: IP past its first word, PIP at it. Returns ~0 to go on after it, or the key of where it went:
// a branch, an interrupt (ret, modpc), or back to itself after a stall.
uint32_t jitHelperExecute(struct Jit* jit, uint32_t opcode, uint32_t address) {
	struct I960* cpu = jit->cpu;
	const struct Inst* in = decodeCached(jit, opcode, address);
	cpu->PIP = address;
	cpu->IP = address + 4;
	cpu->stalled = false;
	jit->board.execute(opcode);
	if (cpu->stalled || cpu->stallState.burstMode || cpu->IP == ~0u || cpu->IP == JIT_EXACT) {
		return JIT_EXACT;
	}
	if (cpu->IP == address + 4 * in->words) {
		return ~0u;
	}
	return blockKey(cpu->IP);
}

// Whether compiled code can go on at an instruction boundary in block.
static bool boundaryOk(struct Jit* jit, const struct Block* block) {
	return block->valid && !jit->flushRequested && jit->nextEvent == 0;
}

// A careful copy's check before an instruction of block, which fires when the run's cycles are used up
// (an i960 instruction runs whole once begun, so the run can only end between instructions) or compiled
// code was made to leave. Nothing on the board happens inside a run, so nothing is put off and the exact
// CPU never has to run the instruction for it.
int jitHelperCareful(struct Jit* jit, int32_t cost, int deferrable, const struct Block* block) {
	(void) deferrable;
	if (!boundaryOk(jit, block)) {
		return CAREFUL_LEAVE;
	}
	if (jit->cpu->icount - cost > 0) {
		return CAREFUL_RUN;
	}
	idleNote(jit, block);
	return CAREFUL_LEAVE;
}

// Called after an instruction whose events were put off (none are on the i960). Returns 0 to go on.
int jitHelperDeferred(struct Jit* jit, const struct Block* block) {
	return boundaryOk(jit, block) && jit->cpu->icount > 0 ? 0 : 1;
}

// Whether compiled code can go on at pc after the exact CPU ran.
static bool continuable(struct Jit* jit, uint32_t pc) {
	return compiledMayRun(jit, pc);
}

// Called for an instruction compiled code leaves to the exact CPU (ARQMDL_JIT_STEP): the exact CPU runs
// it, and any after it compiled code can't, then returns the block key to go on at, or ~0 to leave the
// state to the run loop.
uint32_t jitHelperStepOne(struct Jit* jit, uint32_t pc) {
	struct I960* cpu = jit->cpu;
	cpu->IP = pc;
	jit->jitRunning = false;
	jit->idleMark = 0;
	for (int i = 0; i < 8; ++i) {
		if (jit->flushRequested || cpu->icount <= 0) {
			return ~0u;
		}
		jit->nextEvent = 0;
		++jit->carefulSteps;
		jit->board.step();
		uint32_t next = cpu->IP;
		if (!jit->flushRequested && cpu->icount > 0 && continuable(jit, next)) {
			jit->jitRunning = true;
			return blockKey(next);
		}
	}
	return ~0u;
}

// ---- The warm list

static int warmOrder(const void* a, const void* b) {
	uint32_t const x = *(const uint32_t*) a;
	uint32_t const y = *(const uint32_t*) b;
	return x < y ? -1 : x > y;
}

size_t jitWarmTake(struct Jit* jit, uint32_t* keys, size_t max) {
	if (!jit) {
		return 0;
	}
	size_t count = 0;
	for (uint32_t i = 0; i < jit->madeCount && count < max; ++i, ++count) {
		keys[count] = jit->made[i];
	}
	// What an earlier run compiled and this one didn't get to stays on the list.
	for (uint32_t i = 0; i < jit->warmCount && count < max; ++i) {
		if (jit->warm[i]) {
			keys[count++] = jit->warm[i];
		}
	}
	// A block compiled again after a flush is on it twice.
	qsort(keys, count, sizeof(*keys), warmOrder);
	size_t kept = 0;
	for (size_t i = 0; i < count; ++i) {
		if (!kept || keys[i] != keys[kept - 1]) {
			keys[kept++] = keys[i];
		}
	}
	return kept;
}

void jitWarmGive(struct Jit* jit, const uint32_t* keys, size_t count) {
	if (!jit) {
		return;
	}
	free(jit->warm);
	jit->warmCount = 0;
	jit->warmNext = 0;
	count = count > WARM_MOST ? WARM_MOST : count;
	jit->warm = count ? malloc(count * sizeof(*jit->warm)) : NULL;
	if (jit->warm) {
		memcpy(jit->warm, keys, count * sizeof(*jit->warm));
		jit->warmCount = (uint32_t) count;
	}
}

bool jitWarmStep(struct Jit* jit) {
	if (!jit || !jit->warmCount || jit->flushRequested) {
		return false;
	}
	// Only into code memory nothing else has asked for: once it is half full the list is dropped, rather
	// than bring on the flush that throws everything away.
	if ((size_t) (jit->codeNext - jit->codeStart) > jit->codeSize / 2) {
		jit->warmCount = 0;
		return false;
	}
	while (jit->warmNext < jit->warmCount) {
		uint32_t* entry = &jit->warm[jit->warmNext++];
		uint32_t key = *entry;
		if (!key) {
			continue;
		}
		*entry = 0;
		uint32_t pc = key;
		if (!compilable(jit, pc) || ramKind(jit, codeKindOf(jit, pc)) || findBlock(jit, key)) {
			continue;
		}
		if (revive(jit, key)) {
			return true;
		}
		if (!compileBlock(jit, pc, NULL)) {
			jit->warmCount = 0;
			return false;
		}
		return true;
	}
	return false;
}

// ---- Setting up

// With ARQMDL_JIT_STATS set, prints the counts when the recompiler is freed.
void jitPrintStats(struct Jit* jit) {
	fprintf(stderr, "jit: flushes %llu requested %llu full; code %llu KiB laid out, %llu KiB at most in use; %llu slots reclaimed, %llu revived\n",
	        (unsigned long long) jit->flushReasons[0], (unsigned long long) jit->flushReasons[1], (unsigned long long) (jitCodeUsed(jit, NULL) >> 10),
	        (unsigned long long) (jit->peakLiveBytes >> 10), (unsigned long long) jit->reclaims, (unsigned long long) jit->revived);
	fprintf(stderr, "jit: %llu compiled (%llu careful), %llu flushes, %llu invalidating code writes, %llu patch writes, %llu patchable compiles, %llu form misses\n",
	        (unsigned long long) jit->compiled, (unsigned long long) jit->carefulCompiles, (unsigned long long) jit->flushes,
	        (unsigned long long) jit->invalidations, (unsigned long long) jit->patchWrites, (unsigned long long) jit->patchableCompiles,
	        (unsigned long long) jit->formMisses);
	fprintf(stderr, "jit: exits %llu check %llu lookup %llu link %llu step %llu exact; %llu instructions stepped (%llu mid-block, %llu careful, %llu put off), %llu idle skips\n",
	        (unsigned long long) jit->exits[0], (unsigned long long) jit->exits[1], (unsigned long long) jit->exits[2], (unsigned long long) jit->exits[3],
	        (unsigned long long) jit->exits[EXIT_EXACT], (unsigned long long) jit->stepped, (unsigned long long) jit->midSteps,
	        (unsigned long long) jit->carefulSteps, (unsigned long long) jit->carefulPutOff, (unsigned long long) jit->idleSkipped);
}

// An eighth of the RAM the system reports, in whole MiB, from CODE_SIZE_MIN to CODE_SIZE. Nothing is in
// memory until the game fills it.
static size_t codeSizeFor(void) {
	long const pages = sysconf(_SC_PHYS_PAGES);
	long const pageSize = sysconf(_SC_PAGESIZE);
	if (pages <= 0 || pageSize <= 0) {
		return CODE_SIZE_MIN;
	}
	uint64_t const eighth = (uint64_t) pages * (uint64_t) pageSize / 8 & ~(uint64_t) ((1 << 20) - 1);
	return eighth < CODE_SIZE_MIN ? CODE_SIZE_MIN : eighth > CODE_SIZE ? CODE_SIZE : (size_t) eighth;
}

// Maps the code memory, writable and executable, and has the backend emit its shared routines.
struct Jit* jitInit(const struct I960Board* board) {
	readDebugSettings();
	struct Jit* jit = calloc(1, sizeof(*jit));
	if (!jit) {
		return NULL;
	}
	jit->board = *board;
	jit->cpu = board->cpu;
	jit->irqReturn = ~0u;
	jit->runEnd = ~0u;
	memcpy(jit->readPage, board->readPage, sizeof(jit->readPage));
	memcpy(jit->writePage, board->writePage, sizeof(jit->writePage));
	if (board->burstPage) {
		memcpy(jit->burstPage, board->burstPage, sizeof(jit->burstPage));
	}
	// Each code memory fills whole pages, so a store to a page with code is to the memory.
	for (int i = 0; i < board->codeCount; ++i) {
		if (i + 1 >= CODE_KINDS || ((board->code[i].address | board->code[i].size) & ((1u << BOARD_PAGE_SHIFT) - 1))) {
			free(jit);
			return NULL;
		}
		jit->codeBase[i + 1] = board->code[i].address;
	}
	jit->codeSize = codeSizeFor();
	if (debug.codeMb >= 4 && (size_t) debug.codeMb << 20 < jit->codeSize) {
		jit->codeSize = (size_t) debug.codeMb << 20;
	}
	jit->code = mmap(NULL, jit->codeSize, PROT_READ | PROT_WRITE | PROT_EXEC, CODEMEM_FLAGS, -1, 0);
	if (jit->code == MAP_FAILED) {
		free(jit);
		return NULL;
	}
	jit->codeEnd = jit->code + jit->codeSize;
	jit->markCap = (int) (jit->codeSize >> 20) * MARKS_PER_MIB;
	jit->marks = calloc((size_t) jit->markCap, sizeof(*jit->marks));
	jit->lookup = calloc(LOOKUP_SIZE, sizeof(*jit->lookup));
	if (!jit->marks || !jit->lookup) {
		jitDeinit(jit);
		return NULL;
	}
	for (int i = 0; i < LOOKUP_SIZE; ++i) {
		jit->lookup[i].key = ~0u;
	}
	for (int kind = 1; kind <= board->codeCount && kind < CODE_KINDS; ++kind) {
		const struct JitCodeMemory* m = &board->code[kind - 1];
		jit->pageCount[kind] = (m->size + (1u << PAGE_SHIFT) - 1) >> PAGE_SHIFT;
		jit->pages[kind] = calloc(jit->pageCount[kind], sizeof(struct PageNode*));
		if (!jit->pages[kind]) {
			jitDeinit(jit);
			return NULL;
		}
		if (m->ram) {
			jit->codeMap[kind] = calloc(m->size >> 2, 1);
			jit->smcBase[kind] = jit->smcWords;
			jit->smcWords += m->size >> 2;
			jit->ramOffset[kind] = (int32_t) (m->data - (const uint8_t*) board->cpu);
			if (!jit->codeMap[kind]) {
				jitDeinit(jit);
				return NULL;
			}
		}
	}
	jit->smcWord = calloc(jit->smcWords ? jit->smcWords : 1, sizeof(*jit->smcWord));
	jit->smcCount = calloc(jit->smcWords ? jit->smcWords : 1, 1);
	jit->smcShapes = calloc(jit->smcWords ? jit->smcWords : 1, 1);
	jit->smcShapeFrame = calloc(jit->smcWords ? jit->smcWords : 1, sizeof(*jit->smcShapeFrame));
	if (!jit->smcWord || !jit->smcCount || !jit->smcShapes || !jit->smcShapeFrame) {
		jitDeinit(jit);
		return NULL;
	}
	jit->codeNext = jit->code;
	if (!backendInit(jit)) {
		jitDeinit(jit);
		return NULL;
	}
	jit->codeStart = jit->codeNext;
	jit->slotCount = (int) ((size_t) (jit->codeEnd - jit->codeStart) / JIT_SLOT);
	jit->slots = calloc((size_t) (jit->slotCount ? jit->slotCount : 1), sizeof(*jit->slots));
	if (!jit->slots) {
		jitDeinit(jit);
		return NULL;
	}
	// The miss path exists now
	for (int i = 0; i < LOOKUP_SIZE; ++i) {
		emptyLookup(jit, &jit->lookup[i]);
	}
	backendReset(jit);
	return jit;
}

// Frees everything jitInit and compiling allocated.
void jitDeinit(struct Jit* jit) {
	if (!jit) {
		return;
	}
	if (debug.stats) {
		jitPrintStats(jit);
	}
	freeAll(jit);
	for (int kind = 0; kind < CODE_KINDS; ++kind) {
		free(jit->pages[kind]);
		free(jit->codeMap[kind]);
	}
	free(jit->lookup);
	free(jit->marks);
	for (int i = 0; i < jit->slotCount; ++i) {
		free(jit->slots[i].hot);
		free(jit->slots[i].cold);
	}
	free(jit->slots);
	free(jit->evicted);
	free(jit->evictPages);
	free(jit->made);
	free(jit->warm);
	free(jit->smcWord);
	free(jit->smcCount);
	free(jit->smcShapes);
	free(jit->smcShapeFrame);
	if (jit->code && jit->code != MAP_FAILED) {
		munmap(jit->code, jit->codeSize);
	}
	free(jit);
}
