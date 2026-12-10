/* Copyright (c) 2026 Magnominus
 * SPDX-License-Identifier: GPL-2.0-or-later */

// arqMDL's MB86235 (src/cpu/mb86235/mb86235.inc) for tools/mb86235fuzz.cpp, in a translation unit of its
// own: the core as the machine builds it (C, -ffp-contract=off), its buses and FIFOs the fuzzer's.

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>

#include "mb86235.h"

struct MB86235 mb86235fuzzArq;

uint64_t mb86235fuzzProgram(int side, uint32_t address);
uint32_t mb86235fuzzExtRead(int side, uint32_t address);
void mb86235fuzzExtWrite(int side, uint32_t address, uint32_t data);
int mb86235fuzzFifoEmpty(int side, int which);
int mb86235fuzzFifoFull(int side, int which);
uint32_t mb86235fuzzFifoPop(int side);
void mb86235fuzzFifoPush(int side, uint32_t value);
void mb86235fuzzFifoClear(int side, int which);
void mb86235fuzzHook(int side, uint32_t pc);
void mb86235fuzzArqLog(const char* format, ...);

#define mb86235 mb86235fuzzArq
#define MB86235_PROGRAM_READ(a) mb86235fuzzProgram(1, (a))
#define MB86235_EXT_READ(a) mb86235fuzzExtRead(1, (a))
#define MB86235_EXT_WRITE(a, v) mb86235fuzzExtWrite(1, (a), (v))
#define MB86235_FIFOIN_EMPTY() mb86235fuzzFifoEmpty(1, 0)
#define MB86235_FIFOIN_FULL() mb86235fuzzFifoFull(1, 0)
#define MB86235_FIFOIN_POP() mb86235fuzzFifoPop(1)
#define MB86235_FIFOIN_CLEAR() mb86235fuzzFifoClear(1, 0)
#define MB86235_FIFOOUT_EMPTY() mb86235fuzzFifoEmpty(1, 1)
#define MB86235_FIFOOUT_FULL() mb86235fuzzFifoFull(1, 1)
#define MB86235_FIFOOUT_PUSH(v) mb86235fuzzFifoPush(1, (v))
#define MB86235_FIFOOUT_CLEAR() mb86235fuzzFifoClear(1, 1)
#define MB86235_HOOK(pc) mb86235fuzzHook(1, (pc))
#define MB86235_LOG(...) mb86235fuzzArqLog(__VA_ARGS__)

#include "mb86235.inc"

void mb86235fuzzArqRun(int cycles) {
	mb86235Run(cycles);
}

void mb86235fuzzArqStall(void) {
	mb86235Stall();
}
