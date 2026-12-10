/* Copyright (c) 2026 Magnominus
 * SPDX-License-Identifier: GPL-2.0-or-later */

// arqMDL's SHARC (src/cpu/sharc/sharc.inc) for tools/sharcfuzz.cpp, in a translation unit of its own:
// the core as the machine builds it (C, -ffp-contract=off), its buses the fuzzer's.

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>

#include "sharc.h"

struct SHARC sharcfuzzArq;

uint32_t sharcfuzzExtRead(uint32_t address);
void sharcfuzzExtWrite(int side, uint32_t address, uint32_t data);
void sharcfuzzFlagOut(int side, int n, int state);
void sharcfuzzArqHook(uint32_t pc);
void sharcfuzzArqLog(const char* format, ...);

#define sharc sharcfuzzArq
#define SHARC_DM_READ(a) sharcfuzzExtRead(a)
#define SHARC_DM_WRITE(a, v) sharcfuzzExtWrite(1, (a), (v))
#define SHARC_FLAG_OUT(n, v) sharcfuzzFlagOut(1, (n), (v))
#define SHARC_HOOK() sharcfuzzArqHook(sharc.pc)
#define SHARC_LOG(...) sharcfuzzArqLog(__VA_ARGS__)

#include "sharc.inc"

void sharcfuzzArqRun(int cycles) {
	sharcRun(cycles);
}

void sharcfuzzArqExternalIopWrite(uint32_t address, uint32_t data) {
	sharcExternalIopWrite(address, data);
}

void sharcfuzzArqExternalDmaWrite(uint32_t address, uint64_t data) {
	sharcExternalDmaWrite(address, data);
}

void sharcfuzzArqSetInput(int line, int state) {
	sharcSetInput(line, state);
}
