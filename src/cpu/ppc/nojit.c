/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The board without a recompiler, for hosts that have no backend: jitInit gives none, so the board runs
// the exact CPU, and the rest do nothing.

#include "jit.h"

struct Jit* jitInit(const struct PpcBoard* board) {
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

void jitFlush(struct Jit* jit) {
	(void) jit;
}

void jitStateLoaded(struct Jit* jit) {
	(void) jit;
}

void jitPrintStats(struct Jit* jit) {
	(void) jit;
}

void jitIdleAccess(struct Jit* jit, uint32_t pa, int size, uint64_t value, bool store) {
	(void) jit;
	(void) pa;
	(void) size;
	(void) value;
	(void) store;
}
