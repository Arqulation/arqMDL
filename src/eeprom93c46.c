/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The 93C46 (MAME 0.289's eeprom_serial_93cxx_device, 16 bits wide, cells read one at a time; BSD-3-Clause,
// Aaron Giles; see LICENSES/BSD-3-Clause-MAME.txt).

#include "eeprom93c46.h"

#include <stdbool.h>
#include <string.h>

// Its states and commands (MAME's eeprom_serial_base_device).
enum { EE_IN_RESET, EE_WAIT_FOR_START_BIT, EE_WAIT_FOR_COMMAND, EE_READING_DATA, EE_WAIT_FOR_DATA, EE_WAIT_FOR_COMPLETION };
enum { EE_INVALID, EE_READ, EE_WRITE, EE_ERASE, EE_LOCK, EE_UNLOCK, EE_WRITEALL, EE_ERASEALL };
// A command is a start bit, two bits of opcode and six of address.
enum { EE_ADDRESS_BITS = 6, EE_DATA_BITS = 16 };
// How long a write or an erase keeps it busy, in microseconds (MAME's times: 1.75 ms to write a cell,
// 1 ms to erase one, 8 ms for all of them).
enum { EE_WRITE_TIME = 1750, EE_ERASE_TIME = 1000, EE_ALL_TIME = 8000 };

static bool eeReady(const struct Eeprom93c46* e, uint64_t now) {
	return now >= e->busyUntil;
}

// A time in microseconds, in the Z80's clocks (rounded up).
static uint64_t eeClocks(uint64_t hz, uint32_t us) {
	return ((uint64_t) us * hz + 999999) / 1000000;
}

static void eeState(struct Eeprom93c46* e, int state) {
	e->state = (uint8_t) state;
}

static void eeCommand(struct Eeprom93c46* e, uint64_t now, uint64_t hz) {
	uint16_t const accum = e->accum;
	e->address = accum & ((1 << EE_ADDRESS_BITS) - 1);
	e->command = EE_INVALID;
	switch (accum >> EE_ADDRESS_BITS) {
	case 0:
		e->command = (const uint8_t[]) { EE_LOCK, EE_WRITEALL, EE_ERASEALL, EE_UNLOCK }[e->address >> (EE_ADDRESS_BITS - 2)];
		e->address = 0;
		break;
	case 1: e->command = EE_WRITE; break;
	case 2: e->command = EE_READ; break;
	case 3: e->command = EE_ERASE; break;
	}
	e->bits = 0;
	switch (e->command) {
	case EE_READ:
		e->shift = 0;
		eeState(e, EE_READING_DATA);
		break;
	case EE_WRITE:
	case EE_WRITEALL:
		e->shift = 0;
		eeState(e, EE_WAIT_FOR_DATA);
		break;
	case EE_ERASE:
		if (e->locked) {
			eeState(e, EE_IN_RESET);
			break;
		}
		e->cell[e->address] = 0xffff;
		e->busyUntil = now + eeClocks(hz, EE_ERASE_TIME);
		eeState(e, EE_WAIT_FOR_COMPLETION);
		break;
	case EE_LOCK:
	case EE_UNLOCK:
		e->locked = e->command == EE_LOCK;
		eeState(e, EE_IN_RESET);
		break;
	case EE_ERASEALL:
		if (e->locked) {
			eeState(e, EE_IN_RESET);
			break;
		}
		memset(e->cell, 0xff, sizeof(e->cell));
		e->busyUntil = now + eeClocks(hz, EE_ALL_TIME);
		eeState(e, EE_WAIT_FOR_COMPLETION);
		break;
	}
}

static void eeWriteCommand(struct Eeprom93c46* e, uint64_t now, uint64_t hz) {
	if (e->locked) {
		eeState(e, EE_IN_RESET);
		return;
	}
	uint16_t const data = (uint16_t) e->shift;
	if (e->command == EE_WRITE) {
		e->cell[e->address] = data;
		e->busyUntil = now + eeClocks(hz, EE_WRITE_TIME);
	} else {
		// WRAL only clears bits, as MAME has it.
		for (int i = 0; i < EE_CELLS; i++) {
			e->cell[i] &= data;
		}
		e->busyUntil = now + eeClocks(hz, EE_ALL_TIME);
	}
	eeState(e, EE_WAIT_FOR_COMPLETION);
}

enum { EE_CS_RISE, EE_CS_FALL, EE_CLK_RISE, EE_CLK_FALL };

static void eeEvent(struct Eeprom93c46* e, uint64_t now, uint64_t hz, int event) {
	switch (e->state) {
	case EE_IN_RESET:
		if (event == EE_CS_RISE) {
			eeState(e, EE_WAIT_FOR_START_BIT);
		}
		break;
	case EE_WAIT_FOR_START_BIT:
		if (event == EE_CLK_RISE && e->di && eeReady(e, now) && now > e->csRise) {
			e->accum = 0;
			e->bits = 0;
			eeState(e, EE_WAIT_FOR_COMMAND);
		} else if (event == EE_CS_FALL) {
			eeState(e, EE_IN_RESET);
		}
		break;
	case EE_WAIT_FOR_COMMAND:
		if (event == EE_CLK_RISE) {
			e->accum = (uint16_t) (e->accum << 1 | e->di);
			if (++e->bits == 2 + EE_ADDRESS_BITS) {
				eeCommand(e, now, hz);
			}
		} else if (event == EE_CS_FALL) {
			eeState(e, EE_IN_RESET);
		}
		break;
	case EE_READING_DATA:
		if (event == EE_CLK_RISE) {
			// The cell is loaded on the first clock; after it, ones are shifted in.
			if (e->bits++ == 0) {
				e->shift = (uint32_t) e->cell[e->address & (EE_CELLS - 1)] << (32 - EE_DATA_BITS);
			} else {
				e->shift = e->shift << 1 | 1;
			}
		} else if (event == EE_CS_FALL) {
			eeState(e, EE_IN_RESET);
		}
		break;
	case EE_WAIT_FOR_DATA:
		if (event == EE_CLK_RISE) {
			e->shift = e->shift << 1 | e->di;
			if (++e->bits == EE_DATA_BITS) {
				eeWriteCommand(e, now, hz);
			}
		} else if (event == EE_CS_FALL) {
			eeState(e, EE_IN_RESET);
		}
		break;
	case EE_WAIT_FOR_COMPLETION:
		if (event == EE_CS_FALL) {
			eeState(e, EE_IN_RESET);
		}
		break;
	}
}

// DO: while it waits for a start bit, whether it is ready; while it reads, the bit it shifts out; else
// high (it floats, pulled up).
int ee93c46DataOut(const struct Eeprom93c46* e, uint64_t now) {
	if (e->state == EE_WAIT_FOR_START_BIT) {
		return eeReady(e, now);
	}
	if (e->state == EE_READING_DATA) {
		return e->shift >> 31;
	}
	return 1;
}

// In MAME's order: CLK, DI, then CS.
void ee93c46Lines(struct Eeprom93c46* e, uint64_t now, uint64_t hz, int clk, int di, int cs) {
	if (clk != e->clk) {
		e->clk = (uint8_t) clk;
		eeEvent(e, now, hz, clk ? EE_CLK_RISE : EE_CLK_FALL);
	}
	e->di = (uint8_t) di;
	if (cs != e->cs) {
		e->cs = (uint8_t) cs;
		if (cs) {
			e->csRise = now;
		}
		eeEvent(e, now, hz, cs ? EE_CS_RISE : EE_CS_FALL);
	}
}

void ee93c46Power(struct Eeprom93c46* e, const uint8_t* data, uint32_t size) {
	// A blank EEPROM is all ones; a set's default is its cells, low byte first.
	memset(e, 0, sizeof(*e));
	memset(e->cell, 0xff, sizeof(e->cell));
	if (data && size >= 2 * EE_CELLS) {
		ee93c46Load(e, data);
	}
	e->locked = 1;
	e->state = EE_IN_RESET;
}

void ee93c46Save(const struct Eeprom93c46* e, uint8_t* data) {
	for (int i = 0; i < EE_CELLS; i++) {
		data[2 * i] = (uint8_t) e->cell[i];
		data[2 * i + 1] = (uint8_t) (e->cell[i] >> 8);
	}
}

void ee93c46Load(struct Eeprom93c46* e, const uint8_t* data) {
	for (int i = 0; i < EE_CELLS; i++) {
		e->cell[i] = (uint16_t) (data[2 * i] | data[2 * i + 1] << 8);
	}
}
