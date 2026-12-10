/* Copyright (c) Angelo Salese, ElSemi, Ville Linde, Matthew Daniels
 * Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Ported from MAME 0.289's src/devices/cpu/mb86235 (BSD-3-Clause, copyright Angelo Salese, ElSemi,
 * Ville Linde, Matthew Daniels); see LICENSES/BSD-3-Clause-MAME.txt. */

#ifndef ARQ_MDL_MB86235_H
#define ARQ_MDL_MB86235_H

#include <stdint.h>

// The Fujitsu MB86235 "TGPx4": Model 2C-CRX's geometry processor (20 MHz), a DSP with 64-bit
// instructions in a 4K-word program RAM the host fills, two 1K-word internal data RAMs (the A and B
// buses), an external data bus, a 24-entry register file, and the host's FIFOs in and out. Its state is
// this struct, plain data that the machine can save with memcpy; its instructions are in mb86235.inc,
// which the machine includes after defining its buses (mb86235.inc lists the macros).

// ST's bits.
enum {
	MB86235_AD = 0x00000001,   // ALU input error
	MB86235_AU = 0x00000002,   // ALU underflow
	MB86235_AV = 0x00000004,   // ALU overflow
	MB86235_AZ = 0x00000008,   // ALU result zero
	MB86235_AN = 0x00000010,   // ALU result negative
	MB86235_ZC = 0x00000100,   // a ...Z operation clamped its result to zero
	MB86235_IL = 0x00000200,   // FLOG of zero or less
	MB86235_NR = 0x00000400,   // FRSQ of zero or less
	MB86235_ZD = 0x00000800,   // FRCP of zero
	MB86235_RP = 0x00004000,   // repeating (REP)
	MB86235_LP = 0x00008000,   // looping (SETL, DBLP)
	MB86235_MD = 0x00010000,   // multiplier result NaN
	MB86235_MU = 0x00020000,   // multiplier underflow
	MB86235_MV = 0x00040000,   // multiplier overflow
	MB86235_MZ = 0x00080000,   // multiplier result zero
	MB86235_MN = 0x00100000,   // multiplier result negative
	MB86235_OFF = 0x01000000,  // FIFO out full
	MB86235_OFE = 0x02000000,  // FIFO out empty
	MB86235_IFF = 0x04000000,  // FIFO in full
	MB86235_IFE = 0x08000000,  // FIFO in empty
	MB86235_F0 = 0x10000000,
	MB86235_F1 = 0x20000000,
	MB86235_F2 = 0x40000000,
};

enum {
	MB86235_PROGRAM_WORDS = 0x1000,  // the program space: 12-bit addresses, 64-bit words
	MB86235_RAM_WORDS = 0x400,       // each internal data RAM: 10-bit addresses, 32-bit words
	MB86235_PR_COUNT = 24,           // the PR register file
};

// MAME's mb86235_internal_state, the interpreter's part of it (the recompiler's scratch registers,
// arg0-arg64, jmpdest, alutemp, multemp, condtemp, fp0 and the flags copy, aren't here), with its
// fifo_state in has_stalled and fifo_pc, and the two internal RAMs (MAME's internal_abus and
// internal_bbus maps).
struct MB86235 {
	uint32_t pc;
	uint32_t delay_pc;
	uint32_t ppc;
	uint32_t aa[8];
	uint32_t ab[8];
	uint32_t ma[8];
	uint32_t mb[8];
	uint32_t ar[8];

	uint32_t sp;
	uint32_t eb;
	uint32_t eo;
	uint32_t rpc;
	uint32_t lpc;

	uint32_t prp;
	uint32_t pwp;
	uint32_t pr[MB86235_PR_COUNT];

	uint32_t mod;
	uint32_t st;

	int32_t icount;

	uint32_t pcp;
	uint32_t pcs[4];
	uint32_t pdr;
	uint32_t ddr;

	uint8_t delay_slot;
	// MAME's cur_fifo_state: has_stalled is set by mb86235Stall (a pop of an empty FIFO in); fifo_pc is
	// the instruction to run again.
	uint8_t has_stalled;
	uint32_t fifo_pc;

	// How many times the core reached one of MAME's fatalerror calls (see mb86235.inc).
	uint32_t fatal;

	uint32_t ram_a[MB86235_RAM_WORDS];
	uint32_t ram_b[MB86235_RAM_WORDS];
};

#endif
