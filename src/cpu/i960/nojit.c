/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The board without a recompiler, for hosts that have no backend: jitInit gives none, so the board runs
// the exact CPU, and the rest do nothing.

#include "jit.h"

struct Jit* jitInit(const struct I960Board* board) {
	(void) board;
	return NULL;
}

void jitDeinit(struct Jit* jit) {
	(void) jit;
}

void jitRunLoop(struct Jit* jit) {
	(void) jit;
}

void jitInvalidate(struct Jit* jit, uint32_t address, uint32_t size) {
	(void) jit;
	(void) address;
	(void) size;
}

const uint8_t* jitCodePages(struct Jit* jit) {
	(void) jit;
	return NULL;
}

void jitCodeWritten(struct Jit* jit, uint32_t address, int size) {
	(void) jit;
	(void) address;
	(void) size;
}

bool jitCovers(struct Jit* jit, uint32_t address) {
	(void) jit;
	(void) address;
	return false;
}

void jitSyncPc(struct Jit* jit) {
	(void) jit;
}

void jitFlush(struct Jit* jit) {
	(void) jit;
}

size_t jitCodeUsed(struct Jit* jit, size_t* size) {
	(void) jit;
	if (size) {
		*size = 0;
	}
	return 0;
}

void jitForgetRewrites(struct Jit* jit) {
	(void) jit;
}

void jitStateLoaded(struct Jit* jit, bool codeChanged) {
	(void) jit;
	(void) codeChanged;
}

bool jitIdleProbing(const struct Jit* jit) {
	(void) jit;
	return false;
}

void jitIdleRead(struct Jit* jit, uint32_t address, int size, uint32_t value) {
	(void) jit;
	(void) address;
	(void) size;
	(void) value;
}

void jitIdleWrite(struct Jit* jit, uint32_t address, uint32_t value, int size) {
	(void) jit;
	(void) address;
	(void) value;
	(void) size;
}

size_t jitWarmTake(struct Jit* jit, uint32_t* keys, size_t max) {
	(void) jit;
	(void) keys;
	(void) max;
	return 0;
}

void jitWarmGive(struct Jit* jit, const uint32_t* keys, size_t count) {
	(void) jit;
	(void) keys;
	(void) count;
}

bool jitWarmStep(struct Jit* jit) {
	(void) jit;
	return false;
}

void jitPrintStats(struct Jit* jit) {
	(void) jit;
}
