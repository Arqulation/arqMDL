/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * The register map follows MAME 0.289's namco_c148.cpp (BSD-3-Clause, copyright Angelo Salese); see
 * LICENSES/BSD-3-Clause-MAME.txt. */

// Namco's C148, a 68000's bus manager: five interrupts, each with the level the program gives it and kept
// until the program takes it back, the line that interrupts the other 68000, and three bits in and two sets
// of three out, which the board wires to its resets.

#ifndef ARQ_MDL_C148_H
#define ARQ_MDL_C148_H

#include <stdbool.h>
#include <stdint.h>

enum C148Irq { C148_CPU, C148_EX, C148_POS, C148_SCI, C148_VBLANK, C148_IRQS };  // in its registers' order
enum { C148_OTHER = 1, C148_OUT1, C148_OUT2 };  // what a write asks of the board: the other 68000's interrupt, or an output

struct C148 {
	uint8_t level[C148_IRQS];  // 0: off
	uint8_t asked;             // a bit for each of enum C148Irq
	uint8_t bus;
	uint8_t out[2];
};

void c148Reset(struct C148* c);
// address: within its 256 KB. in: the three input bits.
uint8_t c148Read(struct C148* c, uint32_t address, uint8_t in);
int c148Write(struct C148* c, uint32_t address, uint8_t data);  // one of C148_OTHER..., or 0
void c148Ask(struct C148* c, enum C148Irq irq);
unsigned c148Level(const struct C148* c);  // what the 68000's interrupt pins ask for

#endif
