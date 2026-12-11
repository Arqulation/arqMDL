/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Ported from MAME 0.289's 53c810.cpp (BSD-3-Clause; copyright smf); see
 * LICENSES/BSD-3-Clause-MAME.txt. */

#include "lsi53c810.h"

#include <string.h>

enum { DMA_MAX_ICOUNT = 512 };  // the most SCRIPTS instructions run at once

void lsi53c810Power(struct Lsi53c810* c) {
	memset(c, 0, sizeof(*c));
}

// What MAME stops on: the chip stops (its SCRIPTS end).
static void unknown(struct Lsi53c810* c, uint32_t what) {
	c->unknown++;
	c->unknownAt = what;
	c->dmaIcount = 0;
	c->halted = 1;
}

static uint32_t fetch(struct Lsi53c810* c, const struct Lsi53c810Bus* bus) {
	uint32_t const r = bus->fetch(c->dsp);
	c->dsp += 4;
	return r;
}

static void moveMemory(struct Lsi53c810* c, const struct Lsi53c810Bus* bus) {
	uint32_t const src = fetch(c, bus);
	uint32_t const dst = fetch(c, bus);
	bus->dma(src, dst, (int) (c->dcmd & 0xffffff), 1);
}

static void interrupt(struct Lsi53c810* c, const struct Lsi53c810Bus* bus) {
	if (c->dcmd & 0x100000) {
		unknown(c, c->dcmd);  // INTFLY
		return;
	}
	c->dsps = fetch(c, bus);
	c->istat |= 0x1;  // DMA interrupt pending
	c->dstat |= 0x4;  // SIR (SCRIPTS interrupt instruction received)
	bus->irq(1);
	c->dmaIcount = 0;
	c->halted = 1;
}

static void blockMove(struct Lsi53c810* c, const struct Lsi53c810Bus* bus) {
	uint32_t address = fetch(c, bus);
	if (c->dcmd & 0x20000000) {
		address = bus->fetch(address);  // indirect
	}
	if (c->dcmd & 0x10000000) {
		// table indirect: the count and the address from a table at DSA plus a signed offset
		int32_t dsps = (int32_t) (address & 0xffffff);
		if (dsps & 0x00800000) {
			dsps |= (int32_t) 0xff000000;
		}
		dsps += (int32_t) c->dsa;
		(void) bus->fetch((uint32_t) dsps);
		(void) bus->fetch((uint32_t) dsps + 4);
	}
	if (c->scntl0 & 0x01) {
		unknown(c, c->dcmd);  // target mode
	}
	// initiator mode: MAME moves nothing
}

static void select(struct Lsi53c810* c) {
	if (!(c->scntl0 & 0x01)) {
		// initiator mode: the bus phase cleared, message in with ATN (MAME's select() of a target finds
		// none on Model 3)
		c->sstat1 &= (uint8_t) ~0x07;
		if (c->dcmd & 0x01000000) {
			c->sstat1 |= 0x7;
		}
	}
}

static void setClear(struct Lsi53c810* c, int set) {
	if (c->dcmd & 0x8) {
		c->socl = set ? (uint8_t) (c->socl | 0x08) : (uint8_t) (c->socl & ~0x08);  // ATN
	}
	if (c->dcmd & 0x40) {
		c->socl = set ? (uint8_t) (c->socl | 0x40) : (uint8_t) (c->socl & ~0x40);  // ACK
	}
	if (c->dcmd & 0x200) {
		c->scntl0 = set ? (uint8_t) (c->scntl0 | 0x01) : (uint8_t) (c->scntl0 & ~0x01);  // target mode
	}
	if (c->dcmd & 0x400) {
		c->carry = set;
	}
}

// Whether a jump, call or return is taken: its phase test (its data test MAME doesn't make: passed).
static int computeBranch(struct Lsi53c810* c) {
	if (c->dcmd & 0x00300000) {
		unknown(c, c->dcmd);  // with a carry test, or interrupt on the fly
		return 0;
	}
	int const wanted = (c->dcmd & 0x00080000) ? 1 : 0;
	int const dtest = wanted;
	int ptest = wanted;
	if (c->dcmd & 0x00020000) {
		ptest = ((c->dcmd >> 24) & 7) == (uint32_t) (c->sstat1 & 7);
	}
	return ptest == dtest && dtest == wanted;
}

static uint32_t jumpDest(struct Lsi53c810* c, const struct Lsi53c810Bus* bus) {
	int32_t dsps = (int32_t) fetch(c, bus);
	if (c->dcmd & 0x00800000) {
		// relative: a signed 24-bit offset
		if (dsps & 0x00800000) {
			dsps |= (int32_t) 0xff000000;
		}
		dsps += (int32_t) c->dsp;
	}
	return (uint32_t) dsps;
}

static void execute(struct Lsi53c810* c, const struct Lsi53c810Bus* bus) {
	c->dcmd = fetch(c, bus);
	unsigned const op = c->dcmd >> 24;
	if ((op & 0xc0) == 0x00) {
		blockMove(c, bus);
	} else if ((op & 0xf8) == 0x40) {
		select(c);
	} else if ((op & 0xf8) == 0x58) {
		setClear(c, 1);
	} else if ((op & 0xf8) == 0x60) {
		setClear(c, 0);
	} else if ((op & 0xf8) == 0x80 || (op & 0xf8) == 0x88) {
		// jump, call
		int const taken = computeBranch(c);
		if (c->halted) {
			return;
		}
		if (taken) {
			if ((op & 0xf8) == 0x88) {
				c->temp = c->dsp;  // the return address
			}
			c->dsp = jumpDest(c, bus);
		} else {
			(void) fetch(c, bus);
		}
	} else if ((op & 0xf8) == 0x90) {
		// return (taken only where its condition holds, as MAME has it)
		int const taken = computeBranch(c);
		if (c->halted) {
			return;
		}
		if (taken) {
			c->dsp = c->temp;
		} else {
			(void) fetch(c, bus);
		}
	} else if ((op & 0xf8) == 0x98) {
		interrupt(c, bus);
	} else if ((op & 0xfe) == 0xc0) {
		moveMemory(c, bus);
	} else {
		// wait disconnect and reselect, the moves to and from SFBR, read-modify-write, load and store,
		// and what isn't an instruction
		unknown(c, c->dcmd);
	}
}

static void dmaExec(struct Lsi53c810* c, const struct Lsi53c810Bus* bus) {
	c->dmaIcount = DMA_MAX_ICOUNT;
	while (c->dmaIcount > 0) {
		execute(c, bus);
		c->dmaIcount--;
	}
}

uint8_t lsi53c810Read(struct Lsi53c810* c, const struct Lsi53c810Bus* bus, int offset) {
	switch (offset) {
	case 0x00: return c->scntl0;
	case 0x01: return c->scntl1;
	case 0x02: return c->scntl2;
	case 0x03: return c->scntl3;
	case 0x04: return c->scid;
	case 0x05: return c->sxfer;
	case 0x09: return c->socl;
	case 0x0c:
		c->istat &= (uint8_t) ~1;
		return c->dstat;
	case 0x0d: return c->sstat0;
	case 0x0e: return c->sstat1;
	case 0x0f: return c->sstat2;
	case 0x10: case 0x11: case 0x12: case 0x13:
		return (uint8_t) (c->dsa >> 8 * (offset - 0x10));
	case 0x14:
		bus->irq(0);  // the interrupt cleared as it is serviced
		return c->istat;
	case 0x2c: case 0x2d: case 0x2e: case 0x2f:
		return (uint8_t) (c->dsp >> 8 * (offset - 0x2c));
	case 0x34: case 0x35: case 0x36: case 0x37:
		return c->scratchA[offset % 4];
	case 0x39: return c->dien;
	case 0x3b: return c->dcntl;
	case 0x40: return c->sien0;
	case 0x41: return c->sien1;
	case 0x48: return c->stime0;
	case 0x4a: return c->respid;
	case 0x4d: return c->stest1;
	case 0x5c: case 0x5d: case 0x5e: case 0x5f:
		return c->scratchB[offset % 4];
	}
	c->unknown++;
	c->unknownAt = (uint32_t) offset;
	return 0;
}

void lsi53c810Write(struct Lsi53c810* c, const struct Lsi53c810Bus* bus, int offset, uint8_t data) {
	switch (offset) {
	case 0x00: c->scntl0 = data; break;
	case 0x01: c->scntl1 = data; break;
	case 0x02: c->scntl2 = data; break;
	case 0x03: c->scntl3 = data; break;
	case 0x04: c->scid = data; break;
	case 0x05: c->sxfer = data; break;
	case 0x09: c->socl = data; break;
	case 0x0d: c->sstat0 = data; break;
	case 0x0e: c->sstat1 = data; break;
	case 0x0f: c->sstat2 = data; break;
	case 0x10: case 0x11: case 0x12: case 0x13: {
		unsigned const s = 8 * (unsigned) (offset - 0x10);
		c->dsa = (c->dsa & ~(0xffu << s)) | (uint32_t) data << s;
		break;
	}
	case 0x14: c->istat = data; break;
	case 0x2c: case 0x2d: case 0x2e: case 0x2f: {
		unsigned const s = 8 * (unsigned) (offset - 0x2c);
		c->dsp = (c->dsp & ~(0xffu << s)) | (uint32_t) data << s;
		if (offset == 0x2f) {
			// the high byte starts the SCRIPTS
			c->halted = 0;
			if (!(c->dmode & 0x1)) {
				dmaExec(c, bus);
			}
		}
		break;
	}
	case 0x34: case 0x35: case 0x36: case 0x37:
		c->scratchA[offset % 4] = data;
		break;
	case 0x38: c->dmode = data; break;
	case 0x39: c->dien = data; break;
	case 0x3b:
		c->dcntl = data;
		if ((c->dcntl & 0x14) && !c->halted) {
			// single-step (with a start): one instruction, then the single-step interrupt
			execute(c, bus);
			c->istat |= 0x3;
			c->dstat |= 0x8;
			bus->irq(1);
		} else if ((c->dcntl & 0x04) && !c->halted) {
			dmaExec(c, bus);  // a manual start
		}
		break;
	case 0x40: c->sien0 = data; break;
	case 0x41: c->sien1 = data; break;
	case 0x48: c->stime0 = data; break;
	case 0x4a: c->respid = data; break;
	case 0x4d: c->stest1 = data; break;
	case 0x5c: case 0x5d: case 0x5e: case 0x5f:
		c->scratchB[offset % 4] = data;
		break;
	default:
		c->unknown++;
		c->unknownAt = (uint32_t) offset;
		break;
	}
}
