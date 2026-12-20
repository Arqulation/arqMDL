/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Follows MAME 0.289's m3comm.cpp (BSD-3-Clause, copyright MetalliC); see
 * LICENSES/BSD-3-Clause-MAME.txt. */

// Model 3's comm board (837-11861): a 68000 with 64 KB of RAM at 0 (no ROM: the main board writes its
// program there), its control registers at 0x40000, the 128 KB comm RAM's bank it picks at 0x80000 and
// its I/O registers at 0xc0000, which the main board shares. Nothing is linked to it: what it would send
// goes nowhere and nothing comes in, as in MAME, whose 68000 runs at 10 MHz (a guess of MAME's).
//
// Its interrupts, as MAME has them: level 5 every 10 ms (taken back at control register 0x40), level 2
// at each of the main board's writes to I/O register 0x88 (control register 0xa0 takes it back), level 6
// once the board starts to receive (0x8c to I/O register 0x16, taken back by anything but 0x80 to 0x14)
// and level 4 while it sends (0x8c to 0x1c). The 68000 comes out of reset when the main board writes
// anything but 0 to register 0xc0, or writes register 0x88 (one set hands the board its program and
// writes 0x88 without touching 0xc0, waiting for it to answer), and goes back into reset with 0 to 0xc0.
//
// The 68000 runs behind the main board, brought up to each of its accesses to the board and to each
// frame's end. In reset nothing of it moves: its clock is the main board's at the write that lets it go,
// and its timer's interrupt, which waits until the 68000 takes it, is worked out then.
//
// A source file of its own, for the 68000's names (m68k.inc's).

#include "m3comm.h"

#include "m68k.h"

#include <string.h>

enum { CLOCK_HZ = 10000000, TIMER_CLOCKS = CLOCK_HZ / 100, RESET_CLOCKS = 26 };

// The board's state: no pointers, so that a save state is a copy of it.
static struct {
	struct M68000 cpu;
	uint16_t ram[0x8000];    // the 68000's, each word as the main board sees it (its bytes swapped)
	uint8_t commRam[0x20000];  // two banks, each byte where the main board's offset ^ 3 puts it
	uint64_t clock;          // the 68000's clocks since power-on (left behind while it's in reset)
	uint64_t timerAt;        // the clock of its timer's next interrupt
	uint64_t instructions;
	uint16_t bank;           // control register 0: bit 0 picks the comm RAM's bank
	uint16_t status0, status1;
	uint16_t recvOffset, recvSize, sendOffset, sendSize;
	uint8_t irq;             // the interrupt levels asserted, a bit each
	bool reset;              // the 68000 is held in reset
} com;

#define m68k (com.cpu)

static uint64_t mainHz;

static uint32_t bankBase(void) {
	return (com.bank & 1) ? 0x10000 : 0;
}

// ---- The I/O registers (MAME's ioregs_r and ioregs_w)

static void resetLine(bool asserted);

static uint16_t ioRead(unsigned reg) {
	switch (reg) {
	case 0x00:
		return 1;  // the main board waits for it to be nonzero (MAME's)
	case 0x10: case 0x18:
		return 5;  // the receive and send results (MAME's)
	case 0x82:
		return 0xa0;
	case 0x88:
		return com.status0;
	case 0x8a:
		return com.status1;
	}
	return 0;
}

static void ioWrite(unsigned reg, uint16_t data, uint16_t mask) {
	switch (reg) {
	case 0x14:
		if ((data & 0xff) != 0x80) {
			com.irq &= (uint8_t) ~(1u << 6);
		}
		break;
	case 0x16:
		if ((data & 0xff) == 0x8c) {
			com.irq |= 1u << 6;
		}
		break;
	case 0x1c:
		if ((data & 0xff) == 0x8c) {
			com.irq |= 1u << 4;
		} else {
			com.irq &= (uint8_t) ~(1u << 4);
		}
		break;
	case 0x40:
		com.recvOffset = (uint16_t) (com.recvOffset >> 8 | data << 8);
		break;
	case 0x42:
		com.recvSize = (uint16_t) (com.recvSize >> 8 | data << 8);
		break;
	case 0x44:
		com.sendOffset = (uint16_t) (com.sendOffset >> 8 | data << 8);
		break;
	case 0x46:
		com.sendSize = (uint16_t) (com.sendSize >> 8 | data << 8);
		break;
	case 0x88:
		com.status0 = (uint16_t) ((com.status0 & ~mask) | (data & mask));
		resetLine(false);
		break;
	case 0x8a:
		com.status1 = (uint16_t) ((com.status1 & ~mask) | (data & mask));
		break;
	case 0xc0:
		resetLine(data == 0);
		break;
	}
}

// ---- The 68000's bus: what isn't there reads 0.

static uint16_t busRead(uint32_t a) {
	a &= 0xffffff;
	if (a < 0x10000) {
		return __builtin_bswap16(com.ram[a >> 1]);
	}
	if (a >= 0x40000 && a < 0x40100) {
		return (a & 0xff) == 0 ? com.bank : 0;
	}
	if (a >= 0x80000 && a < 0x90000) {
		uint32_t const i = bankBase() + (a & 0xfffe);
		return (uint16_t) (com.commRam[i + 1] << 8 | com.commRam[i]);
	}
	if (a >= 0xc0000 && a < 0xc0100) {
		return ioRead(a & 0xfe);
	}
	return 0;
}

static void busWrite(bool upper, bool lower, uint32_t a, uint16_t data) {
	a &= 0xffffff;
	uint16_t const mask = (uint16_t) ((upper ? 0xff00 : 0) | (lower ? 0x00ff : 0));
	if (a < 0x10000) {
		uint16_t const w = __builtin_bswap16(com.ram[a >> 1]);
		com.ram[a >> 1] = __builtin_bswap16((uint16_t) ((w & ~mask) | (data & mask)));
	} else if (a >= 0x40000 && a < 0x40100) {
		switch (a & 0xff) {
		case 0x00:
			com.bank = data;  // (flipped by its level 2 and 5 handlers)
			break;
		case 0x40:
			com.irq &= (uint8_t) ~(1u << 5);
			break;
		case 0xa0:
			com.irq &= (uint8_t) ~(1u << 2);
			break;
		}
	} else if (a >= 0x80000 && a < 0x90000) {
		uint32_t const i = bankBase() + (a & 0xfffe);
		if (upper) {
			com.commRam[i + 1] = (uint8_t) (data >> 8);
		}
		if (lower) {
			com.commRam[i] = (uint8_t) data;
		}
	} else if (a >= 0xc0000 && a < 0xc0100) {
		ioWrite(a & 0xfe, data, mask);
	}
}

// ---- The 68000

#define M68K_SPLIT
#define M68K_IDLE(clocks) (com.clock += (clocks))
#define M68K_WAIT(clocks) (com.clock += (clocks))
#define M68K_READ(upper, lower, address, data) ((void) (upper), (void) (lower), busRead((address)))
#define M68K_WRITE(upper, lower, address, data) busWrite((upper), (lower), (address), (data))
#define M68K_LOCKABLE true
#define M68K_IACK(level) (com.clock += 4)
#include "m68k.inc"

static uint64_t clockOf(uint64_t at) {
	return at * (CLOCK_HZ / 1000000) / (mainHz / 1000000);
}

// The reset line: let go, the 68000 starts from the vectors in its RAM, its timer's interrupt asserted if
// one has come since power-on (none is taken back while it's in reset).
static void resetLine(bool asserted) {
	if (asserted || !com.reset) {
		com.reset = asserted;
		return;
	}
	com.reset = false;
	if (com.clock >= TIMER_CLOCKS) {
		com.irq |= 1u << 5;
	}
	com.timerAt = (com.clock / TIMER_CLOCKS + 1) * TIMER_CLOCKS;
	m68kPower();
	m68k.r.a[7] = (uint32_t) busRead(0) << 16 | busRead(2);
	m68k.r.pc = (uint32_t) busRead(4) << 16 | busRead(6);
	com.clock += RESET_CLOCKS;
	m_prefetch();
	m_prefetch();
}

void m3commRunTo(uint64_t at) {
	if (com.reset) {
		return;
	}
	uint64_t const target = clockOf(at);
	while (com.clock < target) {
		if (com.clock >= com.timerAt) {
			com.irq |= 1u << 5;
			com.timerAt += TIMER_CLOCKS;
		}
		unsigned const level = com.irq ? 31u - (unsigned) __builtin_clz(com.irq) : 0;
		if (level > m68k.r.i) {
			m68kInterrupt(Vector_Level1 - 1 + level, level);
			continue;
		}
		if (m68k.r.stop) {
			// stopped until an interrupt: on to the next of its timer's, or the target
			com.clock = com.timerAt < target ? com.timerAt : target;
			continue;
		}
		m68kInstruction();
		com.instructions++;
	}
}

bool m3commRunning(void) {
	return !com.reset;
}

void m3commPower(uint64_t hz) {
	mainHz = hz;
	memset(&com, 0, sizeof(com));
	com.reset = true;
	m68kPower();
}

uint8_t m3commRamRead(uint32_t offset, uint64_t at) {
	m3commRunTo(at);
	return com.commRam[bankBase() + ((offset ^ 3) & 0xffff)];
}

void m3commRamWrite(uint32_t offset, uint8_t data, uint64_t at) {
	m3commRunTo(at);
	com.commRam[bankBase() + ((offset ^ 3) & 0xffff)] = data;
}

uint16_t m3commIoRead(unsigned reg, uint64_t at) {
	m3commRunTo(at);
	return ioRead(reg);
}

void m3commIoWrite(unsigned reg, uint16_t data, uint16_t mask, uint64_t at) {
	m3commRunTo(at);
	if (com.reset) {
		com.clock = clockOf(at);  // (where it starts from if this lets it go)
	}
	ioWrite(reg, data, mask);
	if (reg == 0x88) {
		com.irq |= 1u << 2;
	}
}

uint16_t m3comm68kRead(uint32_t word, uint64_t at) {
	m3commRunTo(at);
	return com.ram[word & 0x7fff];
}

void m3comm68kWrite(uint32_t word, uint16_t data, uint64_t at) {
	m3commRunTo(at);
	com.ram[word & 0x7fff] = data;
}

uint64_t m3commInstructions(void) {
	return com.instructions;
}

size_t m3commStateSize(void) {
	return sizeof(com);
}

void m3commStateSave(void* data) {
	memcpy(data, &com, sizeof(com));
}

void m3commStateLoad(const void* data) {
	memcpy(&com, data, sizeof(com));
	m68kLoaded();
}
