/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// A 68000 of System 21's: before it, CPU is the struct Namco21Cpu, SUB which of the two it is, and RESET, RUN
// and LOADED its functions' names.

#include "namco21.h"

#include <string.h>

#define m68k (CPU.cpu)
#define M68K_SPLIT
#define M68K_IDLE(clocks) (CPU.clock += (clocks))
#define M68K_WAIT(clocks) (CPU.clock += (clocks))
#define M68K_READ(upper, lower, address, data) namco21Read(SUB, (address), (uint16_t) (((upper) ? 0xff00 : 0) | ((lower) ? 0xff : 0)))
#define M68K_WRITE(upper, lower, address, data) namco21Write(SUB, (address), (data), (uint16_t) (((upper) ? 0xff00 : 0) | ((lower) ? 0xff : 0)))
#define M68K_LOCKABLE true
#define M68K_IACK(level) (CPU.clock += 4)
#include "m68k.inc"

void RESET(void) {
	m68kPower();
	m68k.r.a[7] = (uint32_t) namco21Read(SUB, 0, 0xffff) << 16 | namco21Read(SUB, 2, 0xffff);
	m68k.r.pc = (uint32_t) namco21Read(SUB, 4, 0xffff) << 16 | namco21Read(SUB, 6, 0xffff);
	CPU.clock += 16;  // the four words read
	m_prefetch();
	m_prefetch();
}

void RUN(int64_t until) {
	while (CPU.clock < until) {
		if (CPU.reset) {
			CPU.clock = until;
			return;
		}
		unsigned const level = c148Level(&CPU.intc);
		if (level > m68k.r.i) {
			m68kInterrupt(Vector_Level1 - 1 + level, level);
			continue;
		}
		if (m68k.r.stop) {
			CPU.clock = until;  // only something from outside wakes it
			return;
		}
		m68kInstruction();
		CPU.instructions++;
	}
}

void LOADED(void) {
	m68kLoaded();
}
