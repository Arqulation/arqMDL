/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
// A 93C46 serial EEPROM, 64 cells of 16 bits, as on Model 1's I/O boards and Model 2A's main board. Its
// times count in the clocks of the processor that drives it (now, at hz).
#ifndef ARQ_MDL_EEPROM93C46_H
#define ARQ_MDL_EEPROM93C46_H
#include <stdint.h>

enum { EE_CELLS = 64 };

// No pointers, so that a save state is a copy of it.
struct Eeprom93c46 {
	uint16_t cell[EE_CELLS];
	uint8_t state, command, cs, clk, di, locked, bits;
	uint16_t accum, address;
	uint32_t shift;
	uint64_t csRise, busyUntil;  // in the driver's clocks
};

// Blank, or with a set's default (its cells, low byte first, size bytes of them).
void ee93c46Power(struct Eeprom93c46* e, const uint8_t* data, uint32_t size);
// Its lines, in MAME's order: CLK, DI, then CS.
void ee93c46Lines(struct Eeprom93c46* e, uint64_t now, uint64_t hz, int clk, int di, int cs);
// DO: while it waits for a start bit, whether it is ready; while it reads, the bit it shifts out; else
// high (it floats, pulled up).
int ee93c46DataOut(const struct Eeprom93c46* e, uint64_t now);
// Its cells, low byte first (2 * EE_CELLS bytes).
void ee93c46Save(const struct Eeprom93c46* e, uint8_t* data);
void ee93c46Load(struct Eeprom93c46* e, const uint8_t* data);
#endif
