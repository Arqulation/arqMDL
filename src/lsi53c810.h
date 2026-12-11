/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// LSI Logic's 53C810 SCSI processor, which Model 3 Step 1.x boards use only for its SCRIPTS engine's
// memory moves (to the Real3D). As MAME 0.289's 53c810.cpp has it (BSD-3-Clause; see
// LICENSES/BSD-3-Clause-MAME.txt): its registers, and the SCRIPTS it runs when its DSP is written,
// at once and up to 512 instructions at a time. What MAME stops on (an instruction or a register it
// doesn't have) stops the chip here, counted in unknown.

#ifndef ARQ_MDL_LSI53C810_H
#define ARQ_MDL_LSI53C810_H

#include <stdint.h>

// What it is wired to: its interrupt line, the memory moves it makes (src to dst, length bytes, with
// the words byte-swapped), and its instruction fetch (a 32-bit word, as the chip reads it).
struct Lsi53c810Bus {
	void (*irq)(int state);
	void (*dma)(uint32_t src, uint32_t dst, int length, int byteswap);
	uint32_t (*fetch)(uint32_t address);
};

// No pointers, so that a save state is a copy of it.
struct Lsi53c810 {
	uint8_t scntl0, scntl1, scntl2, scntl3, scid, sxfer, socl, istat, dstat, sstat0, sstat1, sstat2;
	uint8_t dien, dcntl, dmode, sien0, sien1, stime0, respid, stest1;
	uint32_t temp, dsa, dsp, dsps, dcmd;
	uint8_t scratchA[4], scratchB[4];
	int32_t dmaIcount;
	int32_t halted, carry;
	uint32_t unknown;     // what MAME stops on, met
	uint32_t unknownAt;   // the last of them (an instruction, or a register's offset)
};

void lsi53c810Power(struct Lsi53c810* c);
uint8_t lsi53c810Read(struct Lsi53c810* c, const struct Lsi53c810Bus* bus, int offset);
void lsi53c810Write(struct Lsi53c810* c, const struct Lsi53c810Bus* bus, int offset, uint8_t data);

#endif
