/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * See c148.h. */

#include "c148.h"

#include <string.h>

// Each register fills 8 KB.
enum { BUS = 2, LEVELS = 3, INTERRUPT_OTHER = 8, TAKEN = 11, INPUT = 16, OUTPUT1 = 17, OUTPUT2 = 18 };

void c148Reset(struct C148* c) {
	memset(c, 0, sizeof(*c));
}

uint8_t c148Read(struct C148* c, uint32_t address, uint8_t in) {
	unsigned const reg = address >> 13 & 31;
	if (reg >= LEVELS && reg < LEVELS + C148_IRQS) {
		return c->level[reg - LEVELS];
	}
	if (reg >= TAKEN && reg < TAKEN + C148_IRQS) {
		c->asked &= (uint8_t) ~(1u << (reg - TAKEN));
		return 0;
	}
	return reg == BUS ? c->bus : reg == INPUT ? in & 7 : 0;
}

int c148Write(struct C148* c, uint32_t address, uint8_t data) {
	unsigned const reg = address >> 13 & 31;
	if (reg >= LEVELS && reg < LEVELS + C148_IRQS) {
		// A level written takes the interrupt back too.
		c->asked &= (uint8_t) ~(1u << (reg - LEVELS));
		c->level[reg - LEVELS] = data & 7;
	} else if (reg >= TAKEN && reg < TAKEN + C148_IRQS) {
		c->asked &= (uint8_t) ~(1u << (reg - TAKEN));
	} else if (reg == BUS) {
		c->bus = data & 7;
	} else if (reg == INTERRUPT_OTHER) {
		return C148_OTHER;
	} else if (reg == OUTPUT1 || reg == OUTPUT2) {
		c->out[reg - OUTPUT1] = data & 7;
		return reg == OUTPUT1 ? C148_OUT1 : C148_OUT2;
	}
	return 0;
}

void c148Ask(struct C148* c, enum C148Irq irq) {
	c->asked |= (uint8_t) (1u << irq);
}

unsigned c148Level(const struct C148* c) {
	unsigned level = 0;
	for (unsigned i = 0; i < C148_IRQS; i++) {
		if ((c->asked >> i & 1) && c->level[i] > level) {
			level = c->level[i];
		}
	}
	return level;
}
