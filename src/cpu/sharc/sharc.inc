/* Copyright (c) Ville Linde
 * Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Ported from MAME 0.289's src/devices/cpu/sharc (BSD-3-Clause, copyright Ville Linde);
 * see LICENSES/BSD-3-Clause-MAME.txt. */

// The ADSP-21062 SHARC, MAME's interpreter (Ville Linde's, sharc.cpp, sharcops.hxx, compute.hxx and
// sharcdma.hxx) in C, function by function with MAME's names kept, prefixed sharc_ (the sharcop_ ones
// keep theirs), so that each can be compared with its original. MAME's recompiler isn't ported; where
// it and the interpreter differ, this follows the interpreter.
//
// Before including it, the machine defines:
//   sharc                        its struct SHARC (an lvalue)
//   SHARC_DM_READ(a), SHARC_DM_WRITE(a, v)
//                                the data space (32-bit words) outside what the chip decodes itself:
//                                every address but the IOP registers (0x00-0xff), the internal RAM
//                                (0x20000-0x3ffff) and its short-word view (0x40000-0x7ffff). On Model 2B
//                                the board's things are at 0x400000 and up; the host's writes to IOP
//                                addresses 0x100-0x3ff (sharcExternalIopWrite) also land here.
// and may define:
//   SHARC_PM_READ48(a), SHARC_PM_WRITE48(a, v)
//                                the program space (24-bit addresses, 48-bit words) outside the internal
//                                RAM (0x20000-0x24fff and its mirrors); nothing there without them. A
//                                32-bit write through the PM bus writes v = data << 16 (MAME writes bits
//                                16-47 only).
//   SHARC_FLAG_OUT(n, v)         a FLAGn pin set as an output changes (MAME's m_flag_out_cb)
//   SHARC_HOOK()                 called before each instruction, with sharc.pc set (a trace)
//   SHARC_LOG(...)               what MAME logs, or stops on (printf's arguments); nothing without it
// and gets:
//   sharcPower()                 everything zero (MAME's device_start)
//   sharcReset(bootMode)         MAME's device_reset (SHARC_BOOT_HOST on Model 2B); it clears the RAM
//   sharcRun(cycles)             adds cycles to sharc.icount and runs until it's used up (execute_run)
//   sharcSetInput(line, state)   IRQ0-2 (lines 0-2); state nonzero asserts (execute_set_input)
//   sharcSetFlagInput(n, state)  a FLAGn input pin
//   sharcWriteStall(state)       stalls the core (and its DMA) while nonzero
//   sharcExternalIopWrite(a, v)  the host writing an IOP register (external_iop_write)
//   sharcExternalDmaWrite(a, v)  the host writing the external port's DMA buffer (external_dma_write)
//   sharcIopRead(a), sharcIopWrite(a, v)     the IOP registers (MAME's iop_r and iop_w)
//   sharcAdvanceHalted(cycles)   time passing while the machine holds the core in halt (see below)
//   sharcStateLoaded()           after a state is loaded into sharc
// The machine holds the core in reset or halt (MAME's INPUT_LINE_HALT) by not calling sharcRun.
//
// Timing: an instruction takes a cycle. MAME runs the DMA a word a cycle after each instruction (or
// while idle); its DMA timers are only used by its recompiler, so they aren't here. Its one timer here
// is the delayed IOP write (a DMA control register written: the DMA starts 1 or 30 cycles later): it's
// a countdown in cycles (sharc.iop_delay_cycles). Arming it from inside an instruction ends sharcRun's
// slice there, as MAME's abort_timeslice does when the timer goes to the head of the list (assumed: it
// is due in a microsecond), and it fires between instructions once that many cycles have passed, which
// is where MAME's scheduler cuts the run to fire it; each piece is then a fresh execute_run, interrupt
// check first, as in MAME. Armed by the host (outside sharcRun), it counts from where the core is; if
// the machine keeps the core halted, sharcAdvanceHalted lets the time pass.
//
// Flag inputs and write stall take effect at once: MAME defers them (synchronize) when another device
// calls, and applies them at its next timeslice; syncing the core before calling is the machine's
// business.
//
// Floating point is done in the host's single precision, which gives the same results on x86-64 and
// AArch64 as long as the compiler doesn't fuse a multiply and an add (-ffp-contract=off) and the host
// keeps denormals (neither sets flush-to-zero by default). MAME's operations guard their inputs so that
// no host NaN is ever made (each NaN case gives 0xffffffff explicitly). A conversion to an integer of a
// value out of its range (or NaN) gives 0x80000000 on both, as MAME does on x86-64 (AArch64's own
// conversion would saturate). The registers are kept as their bits, so a copy never touches a NaN.
//
// Where MAME stops (fatalerror or a throw: an unknown register, opcode or packing mode, a stack over- or
// underflow...), this core logs it with SHARC_LOG, counts it in sharc.fatal, skips what MAME would
// have done after it, and carries on.

#include "sharc.h"

#include <math.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>

#ifndef SHARC_LOG
#define SHARC_LOG(...) ((void) 0)
#endif
#ifndef SHARC_PM_READ48
#define SHARC_PM_READ48(a) ((void) (a), (uint64_t) 0)
#endif
#ifndef SHARC_PM_WRITE48
#define SHARC_PM_WRITE48(a, v) ((void) (a), (void) (v))
#endif
#ifndef SHARC_FLAG_OUT
#define SHARC_FLAG_OUT(n, v) ((void) (n), (void) (v))
#endif

// constants for IEEE754 single-precision float format
#define SHARC_FLOAT_CANONICAL_NAN 0xffffffffu
#define SHARC_FLOAT_INFINITY 0x7f800000u
#define SHARC_FLOAT_SIGN_MASK 0x80000000u
#define SHARC_FLOAT_EXPONENT_MASK 0x7f800000u
#define SHARC_FLOAT_MANTISSA_MASK 0x007fffffu
enum { SHARC_FLOAT_EXPONENT_SHIFT = 23, SHARC_FLOAT_EXPONENT_BIAS = 127 };

// The universal registers MAME names.
enum {
	SHARC_REG_PC = 0x63, SHARC_REG_PCSTK = 0x64, SHARC_REG_PCSTKP = 0x65, SHARC_REG_LADDR = 0x66,
	SHARC_REG_CURLCNTR = 0x67, SHARC_REG_LCNTR = 0x68, SHARC_REG_USTAT1 = 0x70, SHARC_REG_USTAT2 = 0x71,
	SHARC_REG_IRPTL = 0x79, SHARC_REG_MODE2 = 0x7a, SHARC_REG_MODE1 = 0x7b, SHARC_REG_ASTAT = 0x7c,
	SHARC_REG_IMASK = 0x7d, SHARC_REG_STKY = 0x7e, SHARC_REG_IMASKP = 0x7f,
};

// DMA packing modes.
enum {
	SHARC_DMA_PMODE_NO_PACKING = 0, SHARC_DMA_PMODE_16_32 = 1, SHARC_DMA_PMODE_16_48 = 2,
	SHARC_DMA_PMODE_32_48 = 3, SHARC_DMA_PMODE_8_48 = 4,
};

#define SHARC_PM_REG_I(x) (sharc.dag2.i[x])
#define SHARC_PM_REG_M(x) (sharc.dag2.m[x])
#define SHARC_PM_REG_B(x) (sharc.dag2.b[x])
#define SHARC_PM_REG_L(x) (sharc.dag2.l[x])
#define SHARC_DM_REG_I(x) (sharc.dag1.i[x])
#define SHARC_DM_REG_M(x) (sharc.dag1.m[x])
#define SHARC_DM_REG_B(x) (sharc.dag1.b[x])
#define SHARC_DM_REG_L(x) (sharc.dag1.l[x])

// A register's bits (MAME's REG(x) is its int32_t view: where MAME's arithmetic depends on the sign, the
// code here casts).
#define SHARC_REG(x) (sharc.r[x])

static void sharc_fatal(void) {
	sharc.fatal++;
}

static inline float sharc_u2f(uint32_t v) {
	float f;
	memcpy(&f, &v, sizeof(f));
	return f;
}

static inline uint32_t sharc_f2u(float f) {
	uint32_t v;
	memcpy(&v, &f, sizeof(v));
	return v;
}

// A float to a 32-bit integer the way x86-64's conversion does it: out of range (or NaN) gives 0x80000000.
static inline uint32_t sharc_f2i(float f) {
	if (!(f >= -2147483648.0f && f < 2147483648.0f)) {
		return 0x80000000u;
	}
	return (uint32_t) (int32_t) f;
}

// MAME's util::sext: the low width bits of v, sign-extended (width 1-32).
static inline int32_t sharc_sext(uint32_t v, unsigned width) {
	return (int32_t) (v << (32 - width)) >> (32 - width);
}

// MAME's util::make_bitmask<uint32_t>.
static inline uint32_t sharc_bitmask(int n) {
	return n < 32 ? (1u << n) - 1 : 0xffffffffu;
}

// MAME's BIT(x, start, len) on REG(x), which is signed: the shift is arithmetic.
static inline uint32_t sharc_bit_signed(uint32_t x, int start, int len) {
	return (uint32_t) ((int32_t) x >> start) & sharc_bitmask(len);
}

static inline uint32_t sharc_rotl_32(uint32_t val, int shift) {
	shift &= 31;
	return shift ? (val << shift) | (val >> (32 - shift)) : val;
}

static inline uint32_t sharc_rotr_32(uint32_t val, int shift) {
	shift &= 31;
	return shift ? (val >> shift) | (val << (32 - shift)) : val;
}

static inline int sharc_float_get_unbiased_exponent(uint32_t f) {
	return (int) ((f >> SHARC_FLOAT_EXPONENT_SHIFT) & 0xff) - SHARC_FLOAT_EXPONENT_BIAS;
}

static inline uint32_t sharc_float_make_biased_exponent(int exponent) {
	return (uint32_t) ((exponent + SHARC_FLOAT_EXPONENT_BIAS) & 0xff) << SHARC_FLOAT_EXPONENT_SHIFT;
}

// opcode fields

static inline unsigned sharc_op_get_compute(uint64_t opcode) { return (unsigned) (opcode & 0x7fffff); }
static inline unsigned sharc_op_get_cond(uint64_t opcode) { return (unsigned) ((opcode >> 33) & 0x1f); }
static inline unsigned sharc_op_get_ureg_src(uint64_t opcode) { return (unsigned) ((opcode >> 36) & 0xff); }
static inline unsigned sharc_op_get_cond_ureg(uint64_t opcode) { return (unsigned) ((opcode >> 31) & 0x1f); }
static inline unsigned sharc_op_get_ureg_dst(uint64_t opcode) { return (unsigned) ((opcode >> 23) & 0xff); }
static inline int sharc_op_get_reladdr(uint64_t opcode) { return sharc_sext((uint32_t) (opcode >> 27), 6); }
static inline unsigned sharc_op_get_dmi(uint64_t opcode) { return (unsigned) ((opcode >> 41) & 7); }
static inline unsigned sharc_op_get_dmm(uint64_t opcode) { return (unsigned) ((opcode >> 38) & 7); }
static inline unsigned sharc_op_get_pmi(uint64_t opcode) { return (unsigned) ((opcode >> 30) & 7); }
static inline unsigned sharc_op_get_pmm(uint64_t opcode) { return (unsigned) ((opcode >> 27) & 7); }
static inline unsigned sharc_op_get_jump_la(uint64_t opcode) { return (unsigned) ((opcode >> 38) & 1); }
static inline unsigned sharc_op_get_jump_j(uint64_t opcode) { return (unsigned) ((opcode >> 26) & 1); }
static inline unsigned sharc_op_get_jump_e(uint64_t opcode) { return (unsigned) ((opcode >> 25) & 1); }
static inline unsigned sharc_op_get_jump_ci(uint64_t opcode) { return (unsigned) ((opcode >> 24) & 1); }
static inline unsigned sharc_op_get_rs(uint64_t opcode) { return (unsigned) ((opcode >> 12) & 0xf); }
static inline unsigned sharc_op_get_ra(uint64_t opcode) { return (unsigned) ((opcode >> 8) & 0xf); }

static void sharc_iop_w(uint32_t offset, uint32_t data);
static uint32_t sharc_iop_r(uint32_t offset);
static void sharc_external_dma_write(uint32_t address, uint64_t data);
static void sharc_dma_exec(int channel);
static void sharc_check_interrupts(void);

/*****************************************************************************/
// Memory (MAME's pgm_2m and data_2m maps)

// The program space: 0x20000-0x24fff is block 0, its mirrors at 0x28000, 0x30000 and 0x38000 block 1.
// Each holds 0x5000 48-bit words in its 0x8000 32-bit ones:
// 0 012 0h 0l 1h
// 1 453 2h 2l 1l
// 2 678 3h 3l 4h
// 3 ab9 5h 5l 4l
// 4 cde 6h 6l 7h
static inline uint64_t sharc_pm_r(unsigned n, uint32_t offset) {
	uint32_t const slot = offset >> 12;
	uint32_t const base = (offset & 0xfff) + (slot >> 1) * (3 << 12);
	uint32_t const* const block = sharc.blocks[n];
	if (slot & 1) {
		return ((uint64_t) block[base + 0x2000] << 16) | (block[base + 0x1000] & 0xffff);
	}
	return ((uint64_t) block[base] << 16) | (block[base + 0x1000] >> 16);
}

static inline void sharc_pm_w(unsigned n, uint32_t offset, uint64_t data, uint64_t mem_mask) {
	uint32_t const slot = offset >> 12;
	uint32_t const base = (offset & 0xfff) + (slot >> 1) * (3 << 12);
	uint32_t* const block = sharc.blocks[n];
	int const bits_0_15 = (mem_mask & 0xffff) != 0;  // ACCESSING_BITS_0_15
	if (slot & 1) {
		if (bits_0_15) {
			block[base + 0x1000] = (block[base + 0x1000] & 0xffff0000) | (uint32_t) (data & 0xffff);
		}
		block[base + 0x2000] = (block[base + 0x2000] & ~(uint32_t) (mem_mask >> 16)) | (uint32_t) ((data & mem_mask) >> 16);
	} else {
		block[base] = (block[base] & ~(uint32_t) (mem_mask >> 16)) | (uint32_t) ((data & mem_mask) >> 16);
		if (bits_0_15) {
			block[base + 0x1000] = (block[base + 0x1000] & 0xffff) | (uint32_t) ((data & 0xffff) << 16);
		}
	}
}

// Whether a program address is in the internal RAM: which block, and the offset.
static inline int sharc_pm_internal(uint32_t address, unsigned* n, uint32_t* offset) {
	if ((address & 0xfe0000) == 0x20000 && (address & 0x7fff) < 0x5000) {
		*n = (address & 0x18000) != 0;
		*offset = address & 0x7fff;
		return 1;
	}
	return 0;
}

// Accesses that may change something or read what something else changes: every write, and every
// read but of the internal memory (which, inside a slice, only the core's own writes change). The
// wait-loop skip in sharc_execute_run watches it.
static uint32_t sharc_touched;
// The core is in such a wait loop, proved to repeat (sharc_execute_run): until something outside
// it changes it (sharcRun's other entry points below, and the delayed IOP write), every slice is
// passes of that loop alone, so sharcRun only counts them. (Not kept in states: a state loaded runs
// the loop until it is proved again, with the same results.)
static int sharc_spinning;

static uint64_t sharc_pm_read48(uint32_t address) {
	unsigned n;
	uint32_t offset;
	address &= 0xffffff;
	if (sharc_pm_internal(address, &n, &offset)) {
		return sharc_pm_r(n, offset);
	}
	sharc_touched++;
	return SHARC_PM_READ48(address);
}

static void sharc_pm_write48(uint32_t address, uint64_t data) {
	unsigned n;
	uint32_t offset;
	address &= 0xffffff;
	sharc_touched++;
	if (sharc_pm_internal(address, &n, &offset)) {
		sharc_pm_w(n, offset, data, ~(uint64_t) 0);
		return;
	}
	SHARC_PM_WRITE48(address, data);
}

// When PM bus is used to transfer 32-bit data, it is aligned to the upper 32 bits of the bus
static uint32_t sharc_pm_read32(uint32_t address) {
	return (uint32_t) (sharc_pm_read48(address) >> 16);
}

static void sharc_pm_write32(uint32_t address, uint32_t data) {
	unsigned n;
	uint32_t offset;
	address &= 0xffffff;
	sharc_touched++;
	// TODO: mask should probably be set to all ones
	if (sharc_pm_internal(address, &n, &offset)) {
		sharc_pm_w(n, offset, (uint64_t) data << 16, 0x0000ffffffff0000u);
		return;
	}
	SHARC_PM_WRITE48(address, (uint64_t) data << 16);
}

// The data space: the IOP registers at 0x00-0xff, block 0 at 0x20000-0x27fff and block 1 at 0x28000
// (mirrored at 0x30000 and 0x38000); 0x40000-0x7ffff are their 16-bit halves (block 0 at 0x40000, block
// 1 at 0x50000 and mirrors), zero-extended, or sign-extended while the view MODE1's SSE selects is on.
// (MAME's view maps only reads: writes are taken to fall through to the halves underneath.)
static uint32_t sharc_dm_read32(uint32_t address) {
	if (address < 0x100) {
		sharc_touched++;
		return sharc_iop_r(address);
	}
	if ((address & 0xfffe0000) == 0x20000) {
		return sharc.blocks[(address & 0x18000) != 0][address & 0x7fff];
	}
	if ((address & 0xfffc0000) == 0x40000) {
		uint32_t const index = address & 0xffff;
		uint32_t const word = sharc.blocks[(address & 0x30000) != 0][index >> 1];
		uint16_t const half = (uint16_t) ((index & 1) ? word >> 16 : word);
		return sharc.dm_short_se ? (uint32_t) (int32_t) (int16_t) half : half;
	}
	sharc_touched++;
	return SHARC_DM_READ(address);
}

static void sharc_dm_write32(uint32_t address, uint32_t data) {
	sharc_touched++;
	if (address < 0x100) {
		sharc_iop_w(address, data);
		return;
	}
	if ((address & 0xfffe0000) == 0x20000) {
		sharc.blocks[(address & 0x18000) != 0][address & 0x7fff] = data;
		return;
	}
	if ((address & 0xfffc0000) == 0x40000) {
		uint32_t const index = address & 0xffff;
		uint32_t* const word = &sharc.blocks[(address & 0x30000) != 0][index >> 1];
		if (index & 1) {
			*word = (*word & 0x0000ffff) | (data << 16);
		} else {
			*word = (*word & 0xffff0000) | (data & 0xffff);
		}
		return;
	}
	SHARC_DM_WRITE(address, data);
}

/*****************************************************************************/
// sharc.cpp

static inline void sharc_CHANGE_PC(uint32_t newpc) {
	sharc.pc = newpc;
	sharc.daddr = newpc;
	sharc.faddr = newpc + 1;
	sharc.nfaddr = newpc + 2;
}

static inline void sharc_CHANGE_PC_DELAYED(uint32_t newpc) {
	sharc.nfaddr = newpc;

	sharc.delay_slot1 = sharc.pc;
	sharc.delay_slot2 = sharc.daddr;
}

// MAME's sharc_iop_delayed_write_callback: the delayed IOP write's timer fires.
static void sharc_iop_delayed_write_callback(void) {
	sharc.iop_delay_cycles = 0;
	switch (sharc.iop_delayed_reg) {
	case 0x1c:
		if (sharc.iop_delayed_data & 0x1) {
			sharc_dma_exec(6);
		}
		break;

	case 0x1d:
		if (sharc.iop_delayed_data & 0x1) {
			sharc_dma_exec(7);
		}
		break;

	default:
		SHARC_LOG("SHARC: sharc_iop_delayed_write: unknown IOP register %02X\n", sharc.iop_delayed_reg);
		sharc_fatal();
		break;
	}
}

// MAME arms its timer for cycles_to_attotime(cycles) from now, and ends the running slice (the timer goes
// to the head of the list); now, inside an instruction, is that instruction's start.
static void sharc_iop_delayed_w(uint32_t reg, uint32_t data, int cycles) {
	sharc.iop_delayed_reg = reg;
	sharc.iop_delayed_data = data;

	if (sharc.in_run) {
		sharc.iop_delay_cycles = cycles + (sharc.slice_budget - sharc.icount);
		sharc.slice_abort = 1;
	} else {
		sharc.iop_delay_cycles = cycles;
	}
}

/* IOP registers */
static uint32_t sharc_iop_r(uint32_t offset) {
	switch (offset) {
	case 0x00:
		return 0;  // System configuration

	case 0x37:  // DMA status
		return sharc.dma_status;

	default:
		SHARC_LOG("sharc_iop_r: Unimplemented IOP reg %02X at %08X\n", offset, sharc.pc);
		sharc_fatal();
		return 0;
	}
}

static void sharc_iop_w(uint32_t offset, uint32_t data) {
	switch (offset) {
	case 0x00: sharc.syscon = data; break;
	case 0x02: break;  // External Memory Wait State Configuration
	case 0x04:         // External port DMA buffer 0
		sharc_external_dma_write(sharc.extdma_shift, data);
		sharc.extdma_shift++;
		if (sharc.extdma_shift == 3) {
			sharc.extdma_shift = 0;
		}
		break;

	case 0x08: break;  // Message Register 0
	case 0x09: break;  // Message Register 1
	case 0x0a: break;  // Message Register 2
	case 0x0b: break;  // Message Register 3
	case 0x0c: break;  // Message Register 4
	case 0x0d: break;  // Message Register 5
	case 0x0e: break;  // Message Register 6
	case 0x0f: break;  // Message Register 7

	case 0x14:  // reserved??? written by a game
	case 0x17: break;

	// DMA 6
	case 0x1c:
		sharc.dma[6].control = data;
		if (data & 0x1) {
			sharc_iop_delayed_w(0x1c, data, 1);
		}
		break;

	case 0x20: break;

	case 0x40: sharc.dma[6].int_index = data; return;
	case 0x41: sharc.dma[6].int_modifier = data; return;
	case 0x42: sharc.dma[6].int_count = data; return;
	case 0x43: sharc.dma[6].chain_ptr = data; return;
	case 0x44: sharc.dma[6].gen_purpose = data; return;
	case 0x45: sharc.dma[6].ext_index = data; return;
	case 0x46: sharc.dma[6].ext_modifier = data; return;
	case 0x47: sharc.dma[6].ext_count = data; return;

	// DMA 7
	case 0x1d:
		sharc.dma[7].control = data;
		if (data & 0x1) {
			sharc_iop_delayed_w(0x1d, data, 30);
		}
		break;

	case 0x48: sharc.dma[7].int_index = data; return;
	case 0x49: sharc.dma[7].int_modifier = data; return;
	case 0x4a: sharc.dma[7].int_count = data; return;
	case 0x4b: sharc.dma[7].chain_ptr = data; return;
	case 0x4c: sharc.dma[7].gen_purpose = data; return;
	case 0x4d: sharc.dma[7].ext_index = data; return;
	case 0x4e: sharc.dma[7].ext_modifier = data; return;
	case 0x4f: sharc.dma[7].ext_count = data; return;

	default:
		SHARC_LOG("sharc_iop_w: Unimplemented IOP reg %02X, %08X at %08X\n", offset, data, sharc.pc);
		sharc_fatal();
		break;
	}
}

static void sharc_external_iop_write(uint32_t address, uint32_t data) {
	// host packing mode used to determine width of external host bus width (16/32)
	// if writing to external port DMA buffer, just write the data directly;
	// external_dma_write() handles packed data
	if ((sharc.syscon & 0x10) && address != 0x04) {
		if ((sharc.iop_write_num++ & 1) == 0) {
			sharc.iop_data = data & 0xffff;
			return;
		}
		sharc.iop_data |= (data & 0xffff) << 16;
	} else {
		sharc.iop_data = data;
	}

	if (address == 0x1c) {
		sharc.dma[6].control = sharc.iop_data;
	} else {
		// (MAME logs each of these when built verbose; SHARC_LOG is kept for what it stops on)
		sharc_dm_write32(address, sharc.iop_data);
	}
}

static void sharc_external_dma_write(uint32_t address, uint64_t data) {
	/*
	All addresses in the 17-bit index registers are offset by 0x0002 0000, the
	first internal RAM location, before they are used by the DMA controller.
	*/

	uint32_t const index = (sharc.dma[6].int_index & 0x1ffff) | 0x20000;
	unsigned const mswf = (sharc.dma[6].control >> 8) & 1;
	unsigned const pmode = (sharc.dma[6].control >> 6) & 3;
	unsigned const dtype = (sharc.dma[6].control >> 5) & 1;
	switch (pmode) {
	case 0:  // no packing
		if (dtype) {
			sharc_pm_write32(index, (uint32_t) data);
		} else {
			sharc_dm_write32(index, (uint32_t) data);
		}

		sharc.dma[6].int_index += sharc.dma[6].int_modifier;
		break;

	case 2: {  // 16/48 packing
		// FIXME: honour DTYPE
		unsigned const word = address % 3;
		unsigned const shift = (mswf ? (2 - word) : word) * 16;

		uint64_t r = sharc_pm_read48(index);
		r &= ~((uint64_t) 0xffff << shift);
		r |= (data & 0xffff) << shift;

		sharc_pm_write48(index, r);

		if (word == 2) {
			sharc.dma[6].int_index += sharc.dma[6].int_modifier;
		}
		break;
	}
	default:
		SHARC_LOG("sharc_external_dma_write: unimplemented packing mode %d\n", pmode);
		sharc_fatal();
		break;
	}
}

/*****************************************************************************/
// sharcdma.hxx: SHARC DMA operations

static void sharc_schedule_chained_dma_op(int channel, uint32_t dma_chain_ptr, int chained_direction) {
	uint32_t const op_ptr = 0x20000 + (dma_chain_ptr & 0x1ffff);

	uint32_t const int_index = sharc_dm_read32(op_ptr - 0);
	uint32_t const int_modifier = sharc_dm_read32(op_ptr - 1);
	uint32_t const int_count = sharc_dm_read32(op_ptr - 2);
	uint32_t const chain_ptr = sharc_dm_read32(op_ptr - 3);
	//uint32_t gen_purpose = sharc_dm_read32(op_ptr - 4);
	uint32_t const ext_index = sharc_dm_read32(op_ptr - 5);
	uint32_t const ext_modifier = sharc_dm_read32(op_ptr - 6);
	uint32_t const ext_count = sharc_dm_read32(op_ptr - 7);
	struct SHARC_DMA_OP* const op = &sharc.dma_op[channel];

	if (op->active) {
		SHARC_LOG("schedule_chained_dma_op: DMA operation already scheduled at %08X!\n", sharc.pc);
		sharc_fatal();
		return;
	}

	if (chained_direction) {  // Transmit to external
		op->dst = ext_index;
		op->dst_modifier = (int32_t) ext_modifier;
		op->dst_count = (int32_t) ext_count;
		op->src = int_index;
		op->src_modifier = (int32_t) int_modifier;
		op->src_count = (int32_t) int_count;
	} else {  // Receive from external
		op->src = ext_index;
		op->src_modifier = (int32_t) ext_modifier;
		op->src_count = (int32_t) ext_count;
		op->dst = int_index;
		op->dst_modifier = (int32_t) int_modifier;
		op->dst_count = (int32_t) int_count;
	}

	op->pmode = 0;
	op->chain_ptr = chain_ptr;
	op->chained_direction = chained_direction;

	op->chained = 1;
	op->active = 1;

	// enable busy flag
	sharc.dma_status |= 1u << channel;
}

static void sharc_schedule_dma_op(int channel, uint32_t src, uint32_t dst, int src_modifier, int dst_modifier,
		int src_count, int dst_count, int pmode) {
	struct SHARC_DMA_OP* const op = &sharc.dma_op[channel];

	if (op->active) {
		SHARC_LOG("schedule_dma_op: DMA operation already scheduled at %08X!\n", sharc.pc);
		sharc_fatal();
		return;
	}

	op->src = src;
	op->dst = dst;
	op->src_modifier = src_modifier;
	op->dst_modifier = dst_modifier;
	op->src_count = src_count;
	op->dst_count = dst_count;
	op->pmode = pmode;
	op->chain_ptr = 0;

	op->chained = 0;
	op->active = 1;

	// enable busy flag
	sharc.dma_status |= 1u << channel;
}

static void sharc_dma_run_cycle(int channel) {
	if (!(sharc.dma_status & (1u << channel))) {
		return;
	}
	struct SHARC_DMA_OP* const op = &sharc.dma_op[channel];
	uint32_t src = op->src;
	uint32_t dst = op->dst;
	int const src_modifier = op->src_modifier;
	int const dst_modifier = op->dst_modifier;
	int src_count = op->src_count;
	//int dst_count = op->dst_count;
	int const pmode = op->pmode;

	switch (pmode) {
	case SHARC_DMA_PMODE_NO_PACKING: {
		uint32_t const data = sharc_dm_read32(src);
		sharc_dm_write32(dst, data);
		src += (uint32_t) src_modifier;
		dst += (uint32_t) dst_modifier;
		src_count--;
		break;
	}
	case SHARC_DMA_PMODE_16_32: {
		uint32_t const hi = sharc_dm_read32(src + 0) & 0xffff;
		uint32_t const data = (hi << 16) | (sharc_dm_read32(src + 1) & 0xffff);

		sharc_dm_write32(dst, data);
		src += (uint32_t) src_modifier * 2;
		dst += (uint32_t) dst_modifier;
		src_count -= 2;
		break;
	}
	case SHARC_DMA_PMODE_8_48: {
		uint64_t data = 0;
		for (unsigned i = 0; i < 6; i++) {
			data |= (uint64_t) (sharc_dm_read32(src + i) & 0xff) << (8 * i);
		}

		sharc_pm_write48(dst, data);
		src += (uint32_t) src_modifier * 6;
		dst += (uint32_t) dst_modifier;
		src_count -= 6;
		break;
	}
	default:
		SHARC_LOG("SHARC: dma_op: unimplemented packing mode %d\n", pmode);
		sharc_fatal();
		return;
	}

	op->src_count = src_count;
	op->src = src;
	op->dst = dst;

	if (src_count <= 0) {
		// clear busy flag
		sharc.dma_status &= ~(1u << channel);

		op->active = 0;

		// raise interrupt if
		//  * non-chained DMA
		//  * chained-DMA with PCI set in the next chain pointer
		if (!op->chained || (op->chained && (op->chain_ptr & 0x20000))) {
			sharc.irptl |= 1u << (channel + 10);

			// DMA interrupt
			if (sharc.imask & (1u << (channel + 10))) {
				sharc.irq_pending |= 1 << (channel + 10);
			}
		}

		// schedule chained op if chaining
		if ((op->chain_ptr & 0x1ffff) != 0) {
			sharc_schedule_chained_dma_op(channel, op->chain_ptr, op->chained_direction);
		}
	}
}

static void sharc_dma_op(int channel) {
	struct SHARC_DMA_OP* const op = &sharc.dma_op[channel];
	uint32_t src = op->src;
	uint32_t dst = op->dst;
	int const src_modifier = op->src_modifier;
	int const dst_modifier = op->dst_modifier;
	int const src_count = op->src_count;
	//int dst_count = op->dst_count;
	int const pmode = op->pmode;

	switch (pmode) {
	case SHARC_DMA_PMODE_NO_PACKING:
		for (int i = 0; i < src_count; i++) {
			uint32_t const data = sharc_dm_read32(src);
			sharc_dm_write32(dst, data);
			src += (uint32_t) src_modifier;
			dst += (uint32_t) dst_modifier;
		}
		break;

	case SHARC_DMA_PMODE_16_32: {
		int const length = src_count / 2;
		for (int i = 0; i < length; i++) {
			uint32_t const hi = sharc_dm_read32(src + 0) & 0xffff;
			uint32_t const data = (hi << 16) | (sharc_dm_read32(src + 1) & 0xffff);

			sharc_dm_write32(dst, data);
			src += (uint32_t) src_modifier * 2;
			dst += (uint32_t) dst_modifier;
		}
		break;
	}
	case SHARC_DMA_PMODE_8_48: {
		int const length = src_count / 6;
		for (int i = 0; i < length; i++) {
			uint64_t data = 0;
			for (unsigned b = 0; b < 6; b++) {
				data |= (uint64_t) (sharc_dm_read32(src + b) & 0xff) << (8 * b);
			}

			sharc_pm_write48(dst, data);
			src += (uint32_t) src_modifier * 6;
			dst += (uint32_t) dst_modifier;
		}
		break;
	}
	default:
		SHARC_LOG("SHARC: dma_op: unimplemented packing mode %d\n", pmode);
		sharc_fatal();
		return;
	}

	if (channel == 6) {
		sharc.irptl |= 1u << (channel + 10);

		/* DMA interrupt */
		if (sharc.imask & (1u << (channel + 10))) {
			sharc.irq_pending |= 1 << (channel + 10);
		}
	}

	// clear busy flag
	sharc.dma_status &= ~(1u << channel);

	op->active = 0;
}

static void sharc_dma_exec(int channel) {
	struct SHARC_DMA_REGS const* const dma = &sharc.dma[channel];
	uint32_t src, dst;
	uint32_t src_count, dst_count;
	uint32_t src_modifier, dst_modifier;

	int const chen = (dma->control >> 1) & 0x1;
	int const tran = (dma->control >> 2) & 0x1;
	int const dtype = (dma->control >> 5) & 0x1;
	int pmode = (dma->control >> 6) & 0x3;
	//int const mswf = (dma->control >> 8) & 0x1;
	//int const master = (dma->control >> 9) & 0x1;
	int const ishake = (dma->control >> 10) & 0x1;
	int const intio = (dma->control >> 11) & 0x1;
	//int const ext = (dma->control >> 12) & 0x1;
	//int const flsh = (dma->control >> 13) & 0x1;

	if (ishake) {
		SHARC_LOG("SHARC: dma_exec: handshake not supported\n");
		sharc_fatal();
		return;
	}
	if (intio) {
		SHARC_LOG("SHARC: dma_exec: single-word interrupt enable not supported\n");
		sharc_fatal();
		return;
	}

	if (chen) {  // Chained DMA
		uint32_t const dma_chain_ptr = dma->chain_ptr & 0x1ffff;

		sharc_schedule_chained_dma_op(channel, dma_chain_ptr, tran);
	} else {
		if (tran) {  // Transmit to external
			dst = dma->ext_index;
			dst_modifier = dma->ext_modifier;
			dst_count = dma->ext_count;
			src = (dma->int_index & 0x1ffff) | 0x20000;
			src_modifier = dma->int_modifier;
			src_count = dma->int_count;
		} else {  // Receive from external
			src = dma->ext_index;
			src_modifier = dma->ext_modifier;
			src_count = dma->ext_count;
			dst = (dma->int_index & 0x1ffff) | 0x20000;
			dst_modifier = dma->int_modifier;
			dst_count = dma->int_count;
		}

		if (dtype) {
			//if (src_count != dst_count)
			pmode = SHARC_DMA_PMODE_8_48;
		}

		sharc_schedule_dma_op(channel, src, dst, (int) src_modifier, (int) dst_modifier, (int) src_count,
				(int) dst_count, pmode);
	}
}

/*****************************************************************************/
// sharcops.hxx

#define SHARC_UPDATE_CIRCULAR_BUFFER_PM(x)                          \
	do {                                                            \
		if (SHARC_PM_REG_L(x) != 0) {                               \
			if (SHARC_PM_REG_I(x) > SHARC_PM_REG_B(x) + SHARC_PM_REG_L(x)) { \
				SHARC_PM_REG_I(x) -= SHARC_PM_REG_L(x);             \
			} else if (SHARC_PM_REG_I(x) < SHARC_PM_REG_B(x)) {     \
				SHARC_PM_REG_I(x) += SHARC_PM_REG_L(x);             \
			}                                                       \
		}                                                           \
	} while (0)

#define SHARC_UPDATE_CIRCULAR_BUFFER_DM(x)                          \
	do {                                                            \
		if (SHARC_DM_REG_L(x) != 0) {                               \
			if (SHARC_DM_REG_I(x) > SHARC_DM_REG_B(x) + SHARC_DM_REG_L(x)) { \
				SHARC_DM_REG_I(x) -= SHARC_DM_REG_L(x);             \
			} else if (SHARC_DM_REG_I(x) < SHARC_DM_REG_B(x)) {     \
				SHARC_DM_REG_I(x) += SHARC_DM_REG_L(x);             \
			}                                                       \
		}                                                           \
	} while (0)

static inline int sharc_COND_LT(void) {
	uint32_t const astat = sharc.astat;
	if (astat & SHARC_AF) {
		return (astat & SHARC_AN) && !(astat & SHARC_AZ);
	}
	return ((astat & SHARC_AN) != 0) != ((astat & SHARC_AV) && !(sharc.mode1 & SHARC_MODE1_ALUSAT));
}

static inline int sharc_COND_LE(void) {
	uint32_t const astat = sharc.astat;
	if (astat & SHARC_AZ) {
		return 1;
	}
	if (astat & SHARC_AF) {
		return (astat & SHARC_AN) != 0;
	}
	return ((astat & SHARC_AN) != 0) != ((astat & SHARC_AV) && !(sharc.mode1 & SHARC_MODE1_ALUSAT));
}

static void sharc_systemreg_write_latency_effect(void);

static void sharc_add_systemreg_write_latency_effect(int sysreg, uint32_t data, uint32_t prev_data) {
	if (sharc.systemreg_latency_cycles > 0) {
		sharc_systemreg_write_latency_effect();
	}

	sharc.systemreg_latency_cycles = 2;
	sharc.systemreg_latency_reg = sysreg;
	sharc.systemreg_latency_data = data;
	sharc.systemreg_previous_data = prev_data;
}

static inline void sharc_swap(uint32_t* a, uint32_t* b) {
	uint32_t const t = *a;
	*a = *b;
	*b = t;
}

// Swaps four of a DAG's registers (first, first + 3) with their alternates.
static void sharc_swap_dag(struct SHARC_DAG* dag, struct SHARC_DAG* alt, int first) {
	for (int k = first; k < first + 4; k++) {
		sharc_swap(&dag->i[k], &alt->i[k]);
		sharc_swap(&dag->m[k], &alt->m[k]);
		sharc_swap(&dag->l[k], &alt->l[k]);
		sharc_swap(&dag->b[k], &alt->b[k]);
	}
}

static void sharc_systemreg_write_latency_effect(void) {
	uint32_t const data = sharc.systemreg_latency_data;
	uint32_t const old_data = sharc.systemreg_previous_data;

	switch (sharc.systemreg_latency_reg) {
	case 0xb: { /* MODE1 */
		uint32_t const diff = data ^ old_data;
		sharc.mode1 = data;

		if (diff & SHARC_MODE1_BR8) {
			SHARC_LOG("SHARC: systemreg_latency_op: enable I8 bit-reversing\n");
			sharc_fatal();
			return;
		}
		if (diff & SHARC_MODE1_BR0) {
			SHARC_LOG("SHARC: systemreg_latency_op: enable I0 bit-reversing\n");
			sharc_fatal();
			return;
		}
		if (diff & SHARC_MODE1_SRCU) {
			SHARC_LOG("SHARC: systemreg_latency_op: enable MR alternate\n");
			sharc_fatal();
			return;
		}

		if (diff & SHARC_MODE1_SRD1H) {  // Switch DAG1 7-4
			sharc_swap_dag(&sharc.dag1, &sharc.dag1_alt, 4);
		}
		if (diff & SHARC_MODE1_SRD1L) {  // Switch DAG1 3-0
			sharc_swap_dag(&sharc.dag1, &sharc.dag1_alt, 0);
		}
		if (diff & SHARC_MODE1_SRD2H) {  // Switch DAG2 15-12
			sharc_swap_dag(&sharc.dag2, &sharc.dag2_alt, 4);
		}
		if (diff & SHARC_MODE1_SRD2L) {  // Switch DAG2 11-8
			sharc_swap_dag(&sharc.dag2, &sharc.dag2_alt, 0);
		}
		if (diff & SHARC_MODE1_SRRFH) {
			for (int i = 8; i < 16; i++) {
				sharc_swap(&sharc.r[i], &sharc.reg_alt[i]);
			}
		}
		if (diff & SHARC_MODE1_SRRFL) {
			for (int i = 0; i < 8; i++) {
				sharc_swap(&sharc.r[i], &sharc.reg_alt[i]);
			}
		}
		if (diff & SHARC_MODE1_SSE) {  // Short word sign extension
			sharc.dm_short_se = (data & SHARC_MODE1_SSE) != 0;
		}
		break;
	}
	default:
		SHARC_LOG("SHARC: systemreg_latency_op: unknown register %02X at %08X\n", sharc.systemreg_latency_reg, sharc.pc);
		sharc_fatal();
		return;
	}

	sharc.systemreg_latency_reg = -1;
}

static uint32_t sharc_GET_UREG(int ureg) {
	int const reg = ureg & 0xf;
	switch ((ureg >> 4) & 0xf) {
	case 0x0: /* R0 - R15 */
		return sharc.r[reg];

	case 0x1:
		if (reg & 0x8) { /* I8 - I15 */
			return sharc.dag2.i[reg & 0x7];
		}
		return sharc.dag1.i[reg & 0x7]; /* I0 - I7 */

	case 0x2:
		if (reg & 0x8) { /* M8 - M15 */
			uint32_t r = sharc.dag2.m[reg & 0x7];
			if (r & 0x800000) {
				r |= 0xff000000;
			}
			return r;
		}
		return sharc.dag1.m[reg & 0x7]; /* M0 - M7 */

	case 0x3:
		if (reg & 0x8) { /* L8 - L15 */
			return sharc.dag2.l[reg & 0x7];
		}
		return sharc.dag1.l[reg & 0x7]; /* L0 - L7 */

	case 0x4:
		if (reg & 0x8) { /* B8 - B15 */
			return sharc.dag2.b[reg & 0x7];
		}
		return sharc.dag1.b[reg & 0x7]; /* B0 - B7 */

	case 0x6:
		switch (reg) {
		case 0x4: return sharc.pcstk;    /* PCSTK */
		case 0x5: return sharc.pcstkp;   /* PCSTKP */
		case 0x7: return sharc.curlcntr; /* CURLCNTR */
		case 0x8: return sharc.lcntr;    /* LCNTR */
		default: break;
		}
		break;

	case 0x7:
		switch (reg) {
		case 0x0: return sharc.ustat1; /* USTAT1 */
		case 0x1: return sharc.ustat2; /* USTAT2 */
		case 0x9: return sharc.irptl;  /* IRPTL */
		case 0xa: return sharc.mode2;  /* MODE2 */
		case 0xb: return sharc.mode1;  /* MODE1 */
		case 0xc: {                    /* ASTAT */
			uint32_t r = sharc.astat;
			r &= (((sharc.mode2 >> 15) & 0xf) << SHARC_FLG0_SHIFT) |
					~(uint32_t) (SHARC_FLG0 | SHARC_FLG1 | SHARC_FLG2 | SHARC_FLG3);
			for (unsigned i = 0; i < 4; i++) {
				if (!((sharc.mode2 >> (i + 15)) & 1)) {
					r |= sharc.flag[i] << (SHARC_FLG0_SHIFT + i);
				}
			}
			return r;
		}
		case 0xd: return sharc.imask; /* IMASK */
		case 0xe: return sharc.stky;  /* STKY */
		default: break;
		}
		break;

	case 0xd:
		switch (reg) {
		/* PX needs to be handled separately if the whole 48 bits are needed */
		case 0xb: return (uint32_t) sharc.px;          /* PX */
		case 0xc: return (uint16_t) sharc.px;          /* PX1 */
		case 0xd: return (uint32_t) (sharc.px >> 16);  /* PX2 */
		default: break;
		}
		break;

	default:
		break;
	}
	SHARC_LOG("SHARC: GET_UREG: unknown register %08X at %08X\n", ureg, sharc.pc);
	sharc_fatal();
	return 0;
}

static void sharc_SET_UREG(int ureg, uint32_t data) {
	int const reg = ureg & 0xf;
	switch ((ureg >> 4) & 0xf) {
	case 0x0: /* R0 - R15 */
		sharc.r[reg] = data;
		return;

	case 0x1:
		if (reg & 0x8) { /* I8 - I15 */
			sharc.dag2.i[reg & 0x7] = data;
		} else { /* I0 - I7 */
			sharc.dag1.i[reg & 0x7] = data;
		}
		return;

	case 0x2:
		if (reg & 0x8) { /* M8 - M15 */
			sharc.dag2.m[reg & 0x7] = data;
		} else { /* M0 - M7 */
			sharc.dag1.m[reg & 0x7] = data;
		}
		return;

	case 0x3:
		if (reg & 0x8) { /* L8 - L15 */
			sharc.dag2.l[reg & 0x7] = data;
		} else { /* L0 - L7 */
			sharc.dag1.l[reg & 0x7] = data;
		}
		return;

	case 0x4:
		// Note: loading B also loads the same value in I
		if (reg & 0x8) { /* B8 - B15 */
			sharc.dag2.b[reg & 0x7] = data;
			sharc.dag2.i[reg & 0x7] = data;
		} else { /* B0 - B7 */
			sharc.dag1.b[reg & 0x7] = data;
			sharc.dag1.i[reg & 0x7] = data;
		}
		return;

	case 0x6:
		switch (reg) {
		case 0x4: /* PCSTK */
			if (sharc.pcstkp > 0 && sharc.pcstkp < 31) {
				sharc.pcstk = data & 0x00ffffff;
			}
			return;

		case 0x5: /* PCSTKP */
			if (sharc.pcstkp < 31) {
				// TODO: this should take effect with a one-cycle delay
				uint32_t const prev = sharc.pcstkp;
				sharc.pcstkp = data & 0x1f;

				if (prev > 0) {
					sharc.pcstack[prev - 1] = sharc.pcstk;
				}

				if (prev < sharc.pcstkp) {
					if (sharc.pcstkp >= 31) {
						SHARC_LOG("SHARC: PC Stack overflow!\n");
						sharc_fatal();
						return;
					}

					sharc.pcstk = sharc.pcstack[sharc.pcstkp - 1];

					sharc.stky &= ~(uint32_t) SHARC_PCEM;
					if (sharc.pcstkp >= 30) {
						sharc.stky |= SHARC_PCFL;
					}
				} else if (prev > sharc.pcstkp) {
					if (sharc.pcstkp > 0) {
						sharc.pcstk = sharc.pcstack[sharc.pcstkp - 1];
					} else {
						sharc.pcstk = 0x00ffffff;
						sharc.stky |= SHARC_PCEM;
					}
					sharc.stky &= ~(uint32_t) SHARC_PCFL;
				}
			}
			return;

		case 0x7: /* CURLCNTR */
			if (sharc.lstkp > 0 && sharc.lstkp < 7) {
				sharc.curlcntr = data;
			}
			return;

		case 0x8: /* LCNTR */
			if (sharc.lstkp < 6) {
				sharc.lcntr = data;
			}
			return;

		default:
			break;
		}
		break;

	case 0x7: /* system regs */
		switch (reg) {
		case 0x0: sharc.ustat1 = data; return; /* USTAT1 */
		case 0x1: sharc.ustat2 = data; return; /* USTAT2 */

		case 0x9: sharc.irptl = data; return;  /* IRPTL */
		case 0xa: {                            /* MODE2 */
			uint32_t const set = ~sharc.mode2 & data;
			sharc.mode2 = data;
			for (unsigned i = 0; i < 4; i++) {
				if ((set >> (15 + i)) & 1) {
					SHARC_FLAG_OUT(i, (sharc.astat >> (SHARC_FLG0_SHIFT + i)) & 1);
				}
			}
			return;
		}

		case 0xb: /* MODE1 */
			sharc_add_systemreg_write_latency_effect(reg, data, sharc.mode1);
			sharc.mode1 = data;
			return;

		case 0xc: { /* ASTAT */
			uint32_t const flags = (sharc.astat ^ data) & (((sharc.mode2 >> 15) & 0xf) << SHARC_FLG0_SHIFT);
			sharc.astat = data;
			for (unsigned i = 0; i < 4; i++) {
				if ((flags >> (SHARC_FLG0_SHIFT + i)) & 1) {
					SHARC_FLAG_OUT(i, (data >> (SHARC_FLG0_SHIFT + i)) & 1);
				}
			}
			return;
		}

		case 0xd: /* IMASK */
			sharc_check_interrupts();
			sharc.imask = data;
			return;

		case 0xe: { /* STKY */
			uint32_t const keep = SHARC_LSEM | SHARC_LSOV | SHARC_SSEM | SHARC_SSOV | SHARC_PCEM | SHARC_PCFL;
			sharc.stky = (sharc.stky & keep) | (data & ~keep);
			return;
		}

		default:
			break;
		}
		break;

	case 0xd:
		switch (reg) {
		case 0xc: /* PX1 */
			sharc.px &= 0xffffffffffff0000u;
			sharc.px |= data & 0xffff;
			return;
		case 0xd: /* PX2 */
			sharc.px &= 0x000000000000ffffu;
			sharc.px |= (uint64_t) data << 16;
			return;
		default:
			break;
		}
		break;

	default:
		break;
	}
	SHARC_LOG("SHARC: SET_UREG: unknown register %08X at %08X\n", ureg, sharc.pc);
	sharc_fatal();
}

/*****************************************************************************/
#define SHARC_SET_FLAG_SZ(x) \
	do { \
		if ((x) == 0) { \
			sharc.astat |= SHARC_SZ; \
		} \
	} while (0)

static void sharc_SHIFT_OPERATION_IMM(int shiftop, int data, int rn, int rx) {
	int8_t const shift = (int8_t) (data & 0xff);
	int const bit = data & 0x3f;
	int const len = (data >> 6) & 0x3f;

	sharc.astat &= ~(uint32_t) (SHARC_SZ | SHARC_SV | SHARC_SS);

	switch (shiftop) {
	case 0x00: /* LSHIFT Rx BY <data8>*/
		if (shift < 0) {
			SHARC_REG(rn) = (shift > -32) ? (SHARC_REG(rx) >> -shift) : 0;
		} else {
			SHARC_REG(rn) = (shift < 32) ? (SHARC_REG(rx) << shift) : 0;
			if (shift > 0) {
				sharc.astat |= SHARC_SV;
			}
		}
		SHARC_SET_FLAG_SZ(SHARC_REG(rn));
		break;

	case 0x01: /* ASHIFT Rx BY <data8> */
		if (shift < 0) {
			SHARC_REG(rn) = (uint32_t) ((int32_t) SHARC_REG(rx) >> ((shift > -32) ? -shift : 31));
		} else {
			SHARC_REG(rn) = (shift < 32) ? (SHARC_REG(rx) << shift) : 0;
			if (shift > 0) {
				sharc.astat |= SHARC_SV;
			}
		}
		SHARC_SET_FLAG_SZ(SHARC_REG(rn));
		break;

	case 0x02: /* ROT Rx BY <data8> */
		SHARC_REG(rn) = sharc_rotl_32(SHARC_REG(rx), shift);
		SHARC_SET_FLAG_SZ(SHARC_REG(rn));
		break;

	case 0x08: { /* Rn = Rn OR LSHIFT Rx BY <data8> */
		uint32_t r = 0;
		if (shift < 0) {
			r = (shift > -32) ? (SHARC_REG(rx) >> -shift) : 0;
		} else {
			r = (shift < 32) ? (SHARC_REG(rx) << shift) : 0;
			if (shift > 0) {
				sharc.astat |= SHARC_SV;
			}
		}

		SHARC_SET_FLAG_SZ(r);

		SHARC_REG(rn) = SHARC_REG(rn) | r;
		break;
	}

	case 0x10: /* FEXT Rx BY <bit6>:<len6> */
		if (len == 0 || bit >= 32) {
			SHARC_REG(rn) = 0;
		} else {
			SHARC_REG(rn) = sharc_bit_signed(SHARC_REG(rx), bit, len < 32 ? len : 32);
		}

		SHARC_SET_FLAG_SZ(SHARC_REG(rn));
		if (bit + len > 32) {
			sharc.astat |= SHARC_SV;
		}
		break;

	case 0x11: /* Rn = Rn FDEP Rx BY <bit6>:<len6> */
		if (len == 0 || bit >= 32) {
			SHARC_REG(rn) = 0;
		} else {
			SHARC_REG(rn) = (SHARC_REG(rx) & sharc_bitmask(len < 32 ? len : 32)) << bit;
		}

		SHARC_SET_FLAG_SZ(SHARC_REG(rn));
		if (bit + len > 32) {
			sharc.astat |= SHARC_SV;
		}
		break;

	case 0x12: /* FEXT Rx BY <bit6>:<len6> (Sign Extended) */
		if (len == 0 || bit >= 32) {
			SHARC_REG(rn) = 0;
		} else if (bit + len > 32) {
			SHARC_REG(rn) = SHARC_REG(rx) >> bit;
		} else {
			SHARC_REG(rn) = (uint32_t) sharc_sext((uint32_t) ((int32_t) SHARC_REG(rx) >> bit), (unsigned) (len < 32 ? len : 32));
		}

		SHARC_SET_FLAG_SZ(SHARC_REG(rn));
		if (bit + len > 32) {
			sharc.astat |= SHARC_SV;
		}
		break;

	case 0x13: /* FDEP Rx BY Ry <bit6>:<len6> (Sign Extended) */
		if (len == 0 || bit >= 32) {
			SHARC_REG(rn) = 0;
		} else {
			SHARC_REG(rn) = (uint32_t) sharc_sext(SHARC_REG(rx), (unsigned) (len < 32 ? len : 32)) << bit;
		}

		SHARC_SET_FLAG_SZ(SHARC_REG(rn));
		if (bit + len > 32) {
			sharc.astat |= SHARC_SV;
		}
		break;

	case 0x19: /* Rn = Rn OR FDEP Rx BY <bit6>:<len6> */
		if (len != 0 && bit < 32) {
			SHARC_REG(rn) |= (SHARC_REG(rx) & sharc_bitmask(len < 32 ? len : 32)) << bit;
		}

		SHARC_SET_FLAG_SZ(SHARC_REG(rn));
		if (bit + len > 32) {
			sharc.astat |= SHARC_SV;
		}
		break;

	case 0x30: /* BSET Rx BY <data8> */
		SHARC_REG(rn) = SHARC_REG(rx);
		if (data >= 0 && data < 32) {
			SHARC_REG(rn) |= 1u << data;
		} else {
			sharc.astat |= SHARC_SV;
		}
		SHARC_SET_FLAG_SZ(SHARC_REG(rn));
		break;

	case 0x31: /* BCLR Rx BY <data8> */
		SHARC_REG(rn) = SHARC_REG(rx);
		if (data >= 0 && data < 32) {
			SHARC_REG(rn) &= ~(1u << data);
		} else {
			sharc.astat |= SHARC_SV;
		}
		SHARC_SET_FLAG_SZ(SHARC_REG(rn));
		break;

	case 0x32: /* BTGL Rx BY <data8> */
		SHARC_REG(rn) = SHARC_REG(rx);
		if (data >= 0 && data < 32) {
			SHARC_REG(rn) ^= 1u << data;
		} else {
			sharc.astat |= SHARC_SV;
		}
		SHARC_SET_FLAG_SZ(SHARC_REG(rn));
		break;

	case 0x33: /* BTST Rx BY <data8> */
		if (data < 32) {
			uint32_t const r = SHARC_REG(rx) & (1u << data);

			SHARC_SET_FLAG_SZ(r);
		} else {
			sharc.astat |= SHARC_SZ | SHARC_SV;
		}
		break;

	default:
		SHARC_LOG("SHARC: unimplemented shift operation %02X at %08X\n", shiftop, sharc.pc);
		sharc_fatal();
		break;
	}
}

/*****************************************************************************/
// compute.hxx: compute operations

#define SHARC_CLEAR_ALU_FLAGS() \
	(sharc.astat &= ~(uint32_t) (SHARC_AZ | SHARC_AN | SHARC_AV | SHARC_AC | SHARC_AS | SHARC_AI))

#define SHARC_SET_FLAG_AZ(r) (sharc.astat |= ((r) == 0) ? SHARC_AZ : 0)
#define SHARC_SET_FLAG_AN(r) (sharc.astat |= ((uint32_t) (r) & 0x80000000u) ? SHARC_AN : 0)
#define SHARC_SET_FLAG_AC_ADD(r, a, b) (sharc.astat |= ((uint32_t) (r) < (uint32_t) (a)) ? SHARC_AC : 0)
#define SHARC_SET_FLAG_AC_SUB(r, a, b) (sharc.astat |= ((uint32_t) (r) <= (uint32_t) (a)) ? SHARC_AC : 0)
#define SHARC_SET_FLAG_AV_ADD(r, a, b) \
	do { \
		if (~((uint32_t) (a) ^ (uint32_t) (b)) & ((uint32_t) (a) ^ (uint32_t) (r)) & 0x80000000u) { \
			sharc.astat |= SHARC_AV; \
			sharc.stky |= SHARC_AOS; \
		} \
	} while (0)
#define SHARC_SET_FLAG_AV_SUB(r, a, b) \
	do { \
		if (((uint32_t) (a) ^ (uint32_t) (b)) & ((uint32_t) (a) ^ (uint32_t) (r)) & 0x80000000u) { \
			sharc.astat |= SHARC_AV; \
			sharc.stky |= SHARC_AOS; \
		} \
	} while (0)

#define SHARC_CLEAR_MULTIPLIER_FLAGS() (sharc.astat &= ~(uint32_t) (SHARC_MN | SHARC_MV | SHARC_MU | SHARC_MI))

#define SHARC_SET_FLAG_MN(r) (sharc.astat |= ((uint32_t) (r) & 0x80000000u) ? SHARC_MN : 0)
#define SHARC_SET_FLAG_MV(r) \
	(sharc.astat |= (((uint32_t) ((uint64_t) (r) >> 32) != 0) && ((uint32_t) ((uint64_t) (r) >> 32) != 0xffffffffu)) ? SHARC_MV : 0)

/* TODO: MU needs 80-bit result */
#define SHARC_SET_FLAG_MU(r) \
	(sharc.astat |= (((uint32_t) ((uint64_t) (r) >> 32) == 0) && ((uint32_t) (r)) != 0) ? SHARC_MU : 0)

// saturate overflowed result
static inline uint32_t sharc_SATURATE(uint32_t r) {
	return (uint32_t) ((int32_t) r >> 31) ^ 0x80000000u;
}

static inline int sharc_IS_FLOAT_ZERO(uint32_t r) {
	return (r & (SHARC_FLOAT_EXPONENT_MASK | SHARC_FLOAT_MANTISSA_MASK)) == 0;
}
static inline int sharc_IS_FLOAT_DENORMAL(uint32_t r) {
	return ((r & SHARC_FLOAT_EXPONENT_MASK) == 0) && ((r & SHARC_FLOAT_MANTISSA_MASK) != 0);
}
static inline int sharc_IS_FLOAT_DENORMAL_OR_ZERO(uint32_t r) {
	return (r & SHARC_FLOAT_EXPONENT_MASK) == 0;
}
static inline int sharc_IS_FLOAT_NAN(uint32_t r) {
	return ((r & SHARC_FLOAT_EXPONENT_MASK) == SHARC_FLOAT_EXPONENT_MASK) && ((r & SHARC_FLOAT_MANTISSA_MASK) != 0);
}
static inline int sharc_IS_FLOAT_INFINITY(uint32_t r) {
	return (r & (SHARC_FLOAT_EXPONENT_MASK | SHARC_FLOAT_MANTISSA_MASK)) == SHARC_FLOAT_INFINITY;
}

static inline int sharc_IS_FLOAT_NAN_ADD(uint32_t a, uint32_t b) {
	int const aemax = (a & SHARC_FLOAT_EXPONENT_MASK) == SHARC_FLOAT_EXPONENT_MASK;
	int const bemax = (b & SHARC_FLOAT_EXPONENT_MASK) == SHARC_FLOAT_EXPONENT_MASK;
	return (aemax && ((a & SHARC_FLOAT_MANTISSA_MASK) != 0)) || (bemax && ((b & SHARC_FLOAT_MANTISSA_MASK) != 0)) ||
			(aemax && bemax && ((a ^ b) & SHARC_FLOAT_SIGN_MASK));
}

static inline int sharc_IS_FLOAT_NAN_SUB(uint32_t a, uint32_t b) {
	int const aemax = (a & SHARC_FLOAT_EXPONENT_MASK) == SHARC_FLOAT_EXPONENT_MASK;
	int const bemax = (b & SHARC_FLOAT_EXPONENT_MASK) == SHARC_FLOAT_EXPONENT_MASK;
	return (aemax && ((a & SHARC_FLOAT_MANTISSA_MASK) != 0)) || (bemax && ((b & SHARC_FLOAT_MANTISSA_MASK) != 0)) ||
			(aemax && bemax && !((a ^ b) & SHARC_FLOAT_SIGN_MASK));
}

static inline int sharc_IS_FLOAT_NAN_MUL(uint32_t a, uint32_t b) {
	int const aemax = (a & SHARC_FLOAT_EXPONENT_MASK) == SHARC_FLOAT_EXPONENT_MASK;
	int const bemax = (b & SHARC_FLOAT_EXPONENT_MASK) == SHARC_FLOAT_EXPONENT_MASK;
	return (aemax && (((a & SHARC_FLOAT_MANTISSA_MASK) != 0) || sharc_IS_FLOAT_ZERO(b))) ||
			(bemax && (((b & SHARC_FLOAT_MANTISSA_MASK) != 0) || sharc_IS_FLOAT_ZERO(a)));
}

static inline uint32_t sharc_FLOAT_FLUSH_DENORMAL(uint32_t r) {
	return sharc_IS_FLOAT_DENORMAL_OR_ZERO(r) ? (r & SHARC_FLOAT_SIGN_MASK) : r;
}

/*****************************************************************************/

// Mantissa lookup-table for RECIPS opcode
static const uint32_t sharc_recips_mantissa_lookup[128] = {
	0x007f8000, 0x007e0000, 0x007c0000, 0x007a0000,
	0x00780000, 0x00760000, 0x00740000, 0x00720000,
	0x00700000, 0x006f0000, 0x006d0000, 0x006b0000,
	0x006a0000, 0x00680000, 0x00660000, 0x00650000,
	0x00630000, 0x00610000, 0x00600000, 0x005e0000,
	0x005d0000, 0x005b0000, 0x005a0000, 0x00590000,
	0x00570000, 0x00560000, 0x00540000, 0x00530000,
	0x00520000, 0x00500000, 0x004f0000, 0x004e0000,
	0x004c0000, 0x004b0000, 0x004a0000, 0x00490000,
	0x00470000, 0x00460000, 0x00450000, 0x00440000,
	0x00430000, 0x00410000, 0x00400000, 0x003f0000,
	0x003e0000, 0x003d0000, 0x003c0000, 0x003b0000,
	0x003a0000, 0x00390000, 0x00380000, 0x00370000,
	0x00360000, 0x00350000, 0x00340000, 0x00330000,
	0x00320000, 0x00310000, 0x00300000, 0x002f0000,
	0x002e0000, 0x002d0000, 0x002c0000, 0x002b0000,
	0x002a0000, 0x00290000, 0x00280000, 0x00280000,
	0x00270000, 0x00260000, 0x00250000, 0x00240000,
	0x00230000, 0x00230000, 0x00220000, 0x00210000,
	0x00200000, 0x001f0000, 0x001f0000, 0x001e0000,
	0x001d0000, 0x001c0000, 0x001c0000, 0x001b0000,
	0x001a0000, 0x00190000, 0x00190000, 0x00180000,
	0x00170000, 0x00170000, 0x00160000, 0x00150000,
	0x00140000, 0x00140000, 0x00130000, 0x00120000,
	0x00120000, 0x00110000, 0x00100000, 0x00100000,
	0x000f0000, 0x000f0000, 0x000e0000, 0x000d0000,
	0x000d0000, 0x000c0000, 0x000c0000, 0x000b0000,
	0x000a0000, 0x000a0000, 0x00090000, 0x00090000,
	0x00080000, 0x00070000, 0x00070000, 0x00060000,
	0x00060000, 0x00050000, 0x00050000, 0x00040000,
	0x00040000, 0x00030000, 0x00030000, 0x00020000,
	0x00020000, 0x00010000, 0x00010000, 0x00000000,
};

// Mantissa lookup-table for RSQRTS opcode
static const uint32_t sharc_rsqrts_mantissa_lookup[128] = {
	0x00350000, 0x00330000, 0x00320000, 0x00300000,
	0x002f0000, 0x002e0000, 0x002d0000, 0x002b0000,
	0x002a0000, 0x00290000, 0x00280000, 0x00270000,
	0x00260000, 0x00250000, 0x00230000, 0x00220000,
	0x00210000, 0x00200000, 0x001f0000, 0x001e0000,
	0x001e0000, 0x001d0000, 0x001c0000, 0x001b0000,
	0x001a0000, 0x00190000, 0x00180000, 0x00170000,
	0x00160000, 0x00160000, 0x00150000, 0x00140000,
	0x00130000, 0x00130000, 0x00120000, 0x00110000,
	0x00100000, 0x00100000, 0x000f0000, 0x000e0000,
	0x000e0000, 0x000d0000, 0x000c0000, 0x000b0000,
	0x000b0000, 0x000a0000, 0x000a0000, 0x00090000,
	0x00080000, 0x00080000, 0x00070000, 0x00070000,
	0x00060000, 0x00050000, 0x00050000, 0x00040000,
	0x00040000, 0x00030000, 0x00030000, 0x00020000,
	0x00020000, 0x00010000, 0x00010000, 0x00000000,
	0x007f8000, 0x007e0000, 0x007c0000, 0x007a0000,
	0x00780000, 0x00760000, 0x00740000, 0x00730000,
	0x00710000, 0x006f0000, 0x006e0000, 0x006c0000,
	0x006a0000, 0x00690000, 0x00670000, 0x00660000,
	0x00640000, 0x00630000, 0x00620000, 0x00600000,
	0x005f0000, 0x005e0000, 0x005c0000, 0x005b0000,
	0x005a0000, 0x00590000, 0x00570000, 0x00560000,
	0x00550000, 0x00540000, 0x00530000, 0x00520000,
	0x00510000, 0x004f0000, 0x004e0000, 0x004d0000,
	0x004c0000, 0x004b0000, 0x004a0000, 0x00490000,
	0x00480000, 0x00470000, 0x00460000, 0x00450000,
	0x00450000, 0x00440000, 0x00430000, 0x00420000,
	0x00410000, 0x00400000, 0x003f0000, 0x003e0000,
	0x003e0000, 0x003d0000, 0x003c0000, 0x003b0000,
	0x003a0000, 0x003a0000, 0x00390000, 0x00380000,
	0x00370000, 0x00370000, 0x00360000, 0x00350000,
};

/*****************************************************************************/
/* ALU helpers */

// The result of a floating-point add or subtract: overflow, underflow and sign (MAME repeats this in
// each of FADD, FSUB, FAVG).
static inline uint32_t sharc_float_alu_result(uint32_t r) {
	if (sharc_IS_FLOAT_INFINITY(r)) {
		sharc.astat |= SHARC_AV;
		sharc.stky |= SHARC_AVS;
		if (sharc.mode1 & SHARC_MODE1_TRUNCATE) {
			r = (r & SHARC_FLOAT_SIGN_MASK) | 0x7f7fffff;
		}
	} else if (sharc_IS_FLOAT_DENORMAL_OR_ZERO(r)) {
		sharc.astat |= SHARC_AZ;
		sharc.stky |= ((r & SHARC_FLOAT_MANTISSA_MASK) != 0) ? SHARC_AUS : 0;
		r &= SHARC_FLOAT_SIGN_MASK;
	}
	sharc.astat |= (r & SHARC_FLOAT_SIGN_MASK) ? SHARC_AN : 0;
	return r;
}

/* Fx + Fy */
static uint32_t sharc_FADD(int fx, int fy) {
	uint32_t r;
	if (sharc_IS_FLOAT_NAN_ADD(SHARC_REG(fx), SHARC_REG(fy))) {
		r = SHARC_FLOAT_CANONICAL_NAN;
		sharc.astat |= SHARC_AI;
		sharc.stky |= SHARC_AIS;
	} else {
		float const x = sharc_u2f(sharc_FLOAT_FLUSH_DENORMAL(SHARC_REG(fx)));
		float const y = sharc_u2f(sharc_FLOAT_FLUSH_DENORMAL(SHARC_REG(fy)));
		r = sharc_float_alu_result(sharc_f2u(x + y));
	}

	sharc.astat |= SHARC_AF;
	return r;
}

/* Fx - Fy */
static uint32_t sharc_FSUB(int fx, int fy) {
	uint32_t r;
	if (sharc_IS_FLOAT_NAN_SUB(SHARC_REG(fx), SHARC_REG(fy))) {
		r = SHARC_FLOAT_CANONICAL_NAN;
		sharc.astat |= SHARC_AI;
		sharc.stky |= SHARC_AIS;
	} else {
		float const x = sharc_u2f(sharc_FLOAT_FLUSH_DENORMAL(SHARC_REG(fx)));
		float const y = sharc_u2f(sharc_FLOAT_FLUSH_DENORMAL(SHARC_REG(fy)));
		r = sharc_float_alu_result(sharc_f2u(x - y));
	}

	sharc.astat |= SHARC_AF;
	return r;
}

/* (Fx + Fy) / 2 */
static uint32_t sharc_FAVG(int fx, int fy) {
	uint32_t r;
	if (sharc_IS_FLOAT_NAN_ADD(SHARC_REG(fx), SHARC_REG(fy))) {
		r = SHARC_FLOAT_CANONICAL_NAN;
		sharc.astat |= SHARC_AI;
		sharc.stky |= SHARC_AIS;
	} else {
		// TODO: this loses one bit of range due to the intermediate sub being constrained to single precision
		float const x = sharc_u2f(sharc_FLOAT_FLUSH_DENORMAL(SHARC_REG(fx)));
		float const y = sharc_u2f(sharc_FLOAT_FLUSH_DENORMAL(SHARC_REG(fy)));
		float const sum = x + y;
		r = sharc_float_alu_result(sharc_f2u(sum * 0.5f));
	}

	sharc.astat |= SHARC_AF;
	return r;
}

/* ABS Fx */
static uint32_t sharc_FABS(int fx) {
	uint32_t r;
	if (sharc_IS_FLOAT_NAN(SHARC_REG(fx))) {
		r = SHARC_FLOAT_CANONICAL_NAN;
		sharc.astat |= SHARC_AI;
		sharc.stky |= SHARC_AIS;
	} else {
		if (sharc_IS_FLOAT_DENORMAL_OR_ZERO(SHARC_REG(fx))) {
			r = 0;
			sharc.astat |= SHARC_AZ;
		} else {
			r = SHARC_REG(fx) & ~SHARC_FLOAT_SIGN_MASK;
		}
		sharc.astat |= (SHARC_REG(fx) & SHARC_FLOAT_SIGN_MASK) ? SHARC_AS : 0;
	}

	sharc.astat |= SHARC_AF;
	return r;
}

/* MIN(Fx, Fy) */
static uint32_t sharc_FMIN(int fx, int fy) {
	uint32_t r;
	if (sharc_IS_FLOAT_NAN(SHARC_REG(fx)) || sharc_IS_FLOAT_NAN(SHARC_REG(fy))) {
		r = SHARC_FLOAT_CANONICAL_NAN;
		sharc.astat |= SHARC_AI;
		sharc.stky |= SHARC_AIS;
	} else {
		// TODO: flush denormals to zero, handle negative versus positive zero
		// (std::min: the second only if it's less, so MIN(+0, -0) is +0)
		float const x = sharc_u2f(SHARC_REG(fx)), y = sharc_u2f(SHARC_REG(fy));
		r = (y < x) ? SHARC_REG(fy) : SHARC_REG(fx);

		sharc.astat |= (sharc_u2f(r) < 0.0f) ? SHARC_AN : 0;
		sharc.astat |= sharc_IS_FLOAT_ZERO(r) ? SHARC_AZ : 0;
	}

	sharc.astat |= SHARC_AF;
	return r;
}

/* MAX(Fx, Fy) */
static uint32_t sharc_FMAX(int fx, int fy) {
	uint32_t r;
	if (sharc_IS_FLOAT_NAN(SHARC_REG(fx)) || sharc_IS_FLOAT_NAN(SHARC_REG(fy))) {
		r = SHARC_FLOAT_CANONICAL_NAN;
		sharc.astat |= SHARC_AI;
		sharc.stky |= SHARC_AIS;
	} else {
		// TODO: flush denormals to zero, handle negative versus positive zero
		// (std::max: the second only if the first is less, so MAX(+0, -0) is +0)
		float const x = sharc_u2f(SHARC_REG(fx)), y = sharc_u2f(SHARC_REG(fy));
		r = (x < y) ? SHARC_REG(fy) : SHARC_REG(fx);

		sharc.astat |= (sharc_u2f(r) < 0.0f) ? SHARC_AN : 0;
		sharc.astat |= sharc_IS_FLOAT_ZERO(r) ? SHARC_AZ : 0;
	}

	sharc.astat |= SHARC_AF;
	return r;
}

/* Fx + Fy,   Fx - Fy */
static void sharc_FADD_FSUB(int fx, int fy, uint32_t* r_first, uint32_t* r_second) {
	uint32_t first, second;
	uint32_t const rx = SHARC_REG(fx), ry = SHARC_REG(fy);
	int const xemax = (rx & SHARC_FLOAT_EXPONENT_MASK) == SHARC_FLOAT_EXPONENT_MASK;
	int const yemax = (ry & SHARC_FLOAT_EXPONENT_MASK) == SHARC_FLOAT_EXPONENT_MASK;

	if ((xemax && ((rx & SHARC_FLOAT_MANTISSA_MASK) != 0)) || (yemax && (ry & SHARC_FLOAT_MANTISSA_MASK) != 0)) {
		// at least one NaN
		first = SHARC_FLOAT_CANONICAL_NAN;
		second = SHARC_FLOAT_CANONICAL_NAN;
		sharc.astat |= SHARC_AI;
		sharc.stky |= SHARC_AIS;
	} else if (!xemax || !yemax) {
		// neither NaN, at least one not infinity
		float const x = sharc_u2f(sharc_FLOAT_FLUSH_DENORMAL(rx));
		float const y = sharc_u2f(sharc_FLOAT_FLUSH_DENORMAL(ry));
		first = sharc_f2u(x + y);
		second = sharc_f2u(x - y);

		if (sharc_IS_FLOAT_INFINITY(first)) {
			sharc.astat |= SHARC_AV;
			sharc.stky |= SHARC_AVS;
			if (sharc.mode1 & SHARC_MODE1_TRUNCATE) {
				first = (first & SHARC_FLOAT_SIGN_MASK) | 0x7f7fffff;
			}
		} else if (sharc_IS_FLOAT_DENORMAL_OR_ZERO(first)) {
			sharc.astat |= SHARC_AZ;
			sharc.stky |= ((first & SHARC_FLOAT_MANTISSA_MASK) != 0) ? SHARC_AUS : 0;
			first &= SHARC_FLOAT_SIGN_MASK;
		}

		if (sharc_IS_FLOAT_INFINITY(second)) {
			sharc.astat |= SHARC_AV;
			sharc.stky |= SHARC_AVS;
			if (sharc.mode1 & SHARC_MODE1_TRUNCATE) {
				second = (second & SHARC_FLOAT_SIGN_MASK) | 0x7f7fffff;
			}
		} else if (sharc_IS_FLOAT_DENORMAL_OR_ZERO(second)) {
			sharc.astat |= SHARC_AZ;
			sharc.stky |= ((second & SHARC_FLOAT_MANTISSA_MASK) != 0) ? SHARC_AUS : 0;
			second &= SHARC_FLOAT_SIGN_MASK;
		}

		sharc.astat |= ((first | second) & SHARC_FLOAT_SIGN_MASK) ? SHARC_AN : 0;
	} else {
		// both infinity
		// (MAME assigns the bit pattern meant for the non-NaN result to the union's float, so it's
		// converted as a number: kept here as MAME does it.)
		uint32_t const bits = (rx & SHARC_FLOAT_SIGN_MASK) |
				((sharc.mode1 & SHARC_MODE1_TRUNCATE) ? 0x7f7fffffu : SHARC_FLOAT_INFINITY);
		if ((rx ^ ry) & SHARC_FLOAT_SIGN_MASK) {
			// opposite signs - sum is NaN
			first = SHARC_FLOAT_CANONICAL_NAN;
			second = sharc_f2u((float) bits);
		} else {
			// same sign - difference is NaN
			first = sharc_f2u((float) bits);
			second = SHARC_FLOAT_CANONICAL_NAN;
		}

		sharc.astat |= (rx & SHARC_FLOAT_SIGN_MASK) ? SHARC_AN : 0;
		sharc.astat |= SHARC_AV | SHARC_AI;
		sharc.stky |= SHARC_AVS | SHARC_AIS;
	}

	sharc.astat |= SHARC_AF;
	*r_first = first;
	*r_second = second;
}

static uint32_t sharc_SCALB(uint32_t fx, int ry) {
	uint32_t const mantissa = fx & SHARC_FLOAT_MANTISSA_MASK;
	uint32_t const sign = fx & SHARC_FLOAT_SIGN_MASK;

	// MAME adds Ry to the exponent in an int, which can overflow (undefined in C++); as built, it wraps
	// (sharcfuzz: a 64-bit sum gives other results), so this wraps it explicitly.
	int32_t const exponent = (int32_t) ((uint32_t) sharc_float_get_unbiased_exponent(fx) + SHARC_REG(ry));

	if (exponent > 127) {
		// overflow
		sharc.astat |= SHARC_AV;
		return sign | SHARC_FLOAT_INFINITY;
	} else if (exponent < -126) {
		// denormal
		sharc.astat |= SHARC_AZ;
		return sign;
	}
	return sign | sharc_float_make_biased_exponent(exponent) | mantissa;
}

/*****************************************************************************/
/* Multiplier helpers */

/* Fn = Fx * Fy */
static uint32_t sharc_FMUL(int fx, int fy) {
	uint32_t r;
	if (sharc_IS_FLOAT_NAN_MUL(SHARC_REG(fx), SHARC_REG(fy))) {
		r = SHARC_FLOAT_CANONICAL_NAN;
		sharc.astat |= SHARC_MI;
		sharc.stky |= SHARC_MIS;
	} else {
		r = sharc_f2u(sharc_u2f(SHARC_REG(fx)) * sharc_u2f(SHARC_REG(fy)));

		sharc.astat |= (r & SHARC_FLOAT_SIGN_MASK) ? SHARC_MN : 0;
		sharc.astat |= sharc_IS_FLOAT_INFINITY(r) ? SHARC_MV : 0;
		sharc.astat |= sharc_IS_FLOAT_DENORMAL(r) ? SHARC_MU : 0;
		sharc.stky |= sharc_IS_FLOAT_INFINITY(r) ? SHARC_MVS : 0;
		sharc.stky |= sharc_IS_FLOAT_DENORMAL(r) ? SHARC_MUS : 0;
	}
	return r;
}

/*****************************************************************************/
/* Integer ALU operations */

/* Rn = Rx + Ry */
static void sharc_compute_add(int rn, int rx, int ry) {
	uint32_t r = SHARC_REG(rx) + SHARC_REG(ry);

	SHARC_CLEAR_ALU_FLAGS();
	SHARC_SET_FLAG_AV_ADD(r, SHARC_REG(rx), SHARC_REG(ry));
	SHARC_SET_FLAG_AC_ADD(r, SHARC_REG(rx), SHARC_REG(ry));

	if ((sharc.mode1 & SHARC_MODE1_ALUSAT) && (sharc.astat & SHARC_AV)) {
		r = sharc_SATURATE(r);
	}

	SHARC_SET_FLAG_AN(r);
	SHARC_SET_FLAG_AZ(r);

	SHARC_REG(rn) = r;
	sharc.astat &= ~(uint32_t) SHARC_AF;
}

/* Rn = Rx - Ry */
static void sharc_compute_sub(int rn, int rx, int ry) {
	uint32_t r = SHARC_REG(rx) - SHARC_REG(ry);

	SHARC_CLEAR_ALU_FLAGS();
	SHARC_SET_FLAG_AV_SUB(r, SHARC_REG(rx), SHARC_REG(ry));
	SHARC_SET_FLAG_AC_SUB(r, SHARC_REG(rx), SHARC_REG(ry));

	if ((sharc.mode1 & SHARC_MODE1_ALUSAT) && (sharc.astat & SHARC_AV)) {
		r = sharc_SATURATE(r);
	}

	SHARC_SET_FLAG_AN(r);
	SHARC_SET_FLAG_AZ(r);

	SHARC_REG(rn) = r;
	sharc.astat &= ~(uint32_t) SHARC_AF;
}

/* Rn = Rx + Ry + CI */
static void sharc_compute_add_ci(int rn, int rx, int ry) {
	uint32_t const c = (sharc.astat & SHARC_AC) ? 1 : 0;
	uint32_t r = SHARC_REG(rx) + SHARC_REG(ry) + c;

	SHARC_CLEAR_ALU_FLAGS();
	SHARC_SET_FLAG_AV_ADD(r, SHARC_REG(rx), SHARC_REG(ry));
	SHARC_SET_FLAG_AC_ADD(r, SHARC_REG(rx), SHARC_REG(ry));
	if ((c == 1) && (SHARC_REG(ry) == 0xffffffff)) {
		sharc.astat |= SHARC_AC;
	}

	if ((sharc.mode1 & SHARC_MODE1_ALUSAT) && (sharc.astat & SHARC_AV)) {
		r = sharc_SATURATE(r);
	}

	SHARC_SET_FLAG_AN(r);
	SHARC_SET_FLAG_AZ(r);

	SHARC_REG(rn) = r;
	sharc.astat &= ~(uint32_t) SHARC_AF;
}

/* Rn = Rx - Ry + CI - 1 */
static void sharc_compute_sub_ci(int rn, int rx, int ry) {
	uint32_t const c = (sharc.astat & SHARC_AC) ? 1 : 0;
	uint32_t r = SHARC_REG(rx) - SHARC_REG(ry) + c - 1;

	SHARC_CLEAR_ALU_FLAGS();
	SHARC_SET_FLAG_AV_SUB(r, SHARC_REG(rx), SHARC_REG(ry));
	if ((c != 0) || (SHARC_REG(ry) != 0xffffffff)) {
		SHARC_SET_FLAG_AC_SUB(r, SHARC_REG(rx), SHARC_REG(ry));
	}

	if ((sharc.mode1 & SHARC_MODE1_ALUSAT) && (sharc.astat & SHARC_AV)) {
		r = sharc_SATURATE(r);
	}

	SHARC_SET_FLAG_AN(r);
	SHARC_SET_FLAG_AZ(r);

	SHARC_REG(rn) = r;
	sharc.astat &= ~(uint32_t) SHARC_AF;
}

// Update ASTAT compare accumulation register (COMP and FCOMP)
static inline void sharc_compare_accumulate(void) {
	uint32_t comp_accum = (sharc.astat >> 1) & 0x7f000000;
	if ((sharc.astat & (SHARC_AZ | SHARC_AN)) == 0) {
		comp_accum |= 0x80000000u;
	}

	sharc.astat &= 0x00ffffff;
	sharc.astat |= comp_accum;
}

/* COMP(Rx, Ry) */
static void sharc_compute_comp(int rx, int ry) {
	SHARC_CLEAR_ALU_FLAGS();
	if (SHARC_REG(rx) == SHARC_REG(ry)) {
		sharc.astat |= SHARC_AZ;
	} else if ((int32_t) SHARC_REG(rx) < (int32_t) SHARC_REG(ry)) {
		sharc.astat |= SHARC_AN;
	}

	sharc_compare_accumulate();

	sharc.astat &= ~(uint32_t) SHARC_AF;
}

/* Rn = Rx + CI */
static void sharc_compute_add_ci1(int rn, int rx) {
	uint32_t const c = (sharc.astat & SHARC_AC) ? 1 : 0;
	uint32_t r = SHARC_REG(rx) + c;

	SHARC_CLEAR_ALU_FLAGS();
	SHARC_SET_FLAG_AV_ADD(r, SHARC_REG(rx), 0);
	SHARC_SET_FLAG_AC_ADD(r, SHARC_REG(rx), 0);

	if ((sharc.mode1 & SHARC_MODE1_ALUSAT) && (sharc.astat & SHARC_AV)) {
		r = sharc_SATURATE(r);
	}

	SHARC_SET_FLAG_AN(r);
	SHARC_SET_FLAG_AZ(r);

	SHARC_REG(rn) = r;
	sharc.astat &= ~(uint32_t) SHARC_AF;
}

/* Rn = Rx + CI - 1 */
static void sharc_compute_sub_ci1(int rn, int rx) {
	uint32_t const c = (sharc.astat & SHARC_AC) ? 1 : 0;
	uint32_t r = SHARC_REG(rx) + c - 1;

	SHARC_CLEAR_ALU_FLAGS();
	SHARC_SET_FLAG_AV_SUB(r, SHARC_REG(rx), 0);
	SHARC_SET_FLAG_AC_SUB(r, SHARC_REG(rx), 0);

	if ((sharc.mode1 & SHARC_MODE1_ALUSAT) && (sharc.astat & SHARC_AV)) {
		r = sharc_SATURATE(r);
	}

	SHARC_SET_FLAG_AN(r);
	SHARC_SET_FLAG_AZ(r);

	SHARC_REG(rn) = r;
	sharc.astat &= ~(uint32_t) SHARC_AF;
}

/* Rn = Rx + 1 */
static void sharc_compute_inc(int rn, int rx) {
	uint32_t r = SHARC_REG(rx) + 1;

	SHARC_CLEAR_ALU_FLAGS();
	SHARC_SET_FLAG_AV_ADD(r, SHARC_REG(rx), 1);
	SHARC_SET_FLAG_AC_ADD(r, SHARC_REG(rx), 1);

	if ((sharc.mode1 & SHARC_MODE1_ALUSAT) && (sharc.astat & SHARC_AV)) {
		r = sharc_SATURATE(r);
	}

	SHARC_SET_FLAG_AN(r);
	SHARC_SET_FLAG_AZ(r);

	SHARC_REG(rn) = r;
	sharc.astat &= ~(uint32_t) SHARC_AF;
}

/* Rn = Rx - 1 */
static void sharc_compute_dec(int rn, int rx) {
	uint32_t r = SHARC_REG(rx) - 1;

	SHARC_CLEAR_ALU_FLAGS();
	SHARC_SET_FLAG_AV_SUB(r, SHARC_REG(rx), 1);
	SHARC_SET_FLAG_AC_SUB(r, SHARC_REG(rx), 1);

	if ((sharc.mode1 & SHARC_MODE1_ALUSAT) && (sharc.astat & SHARC_AV)) {
		r = sharc_SATURATE(r);
	}

	SHARC_SET_FLAG_AN(r);
	SHARC_SET_FLAG_AZ(r);

	SHARC_REG(rn) = r;
	sharc.astat &= ~(uint32_t) SHARC_AF;
}

/* Rn = -Rx */
static void sharc_compute_neg(int rn, int rx) {
	uint32_t r = 0u - SHARC_REG(rx);

	SHARC_CLEAR_ALU_FLAGS();
	SHARC_SET_FLAG_AV_SUB(r, 0, SHARC_REG(rx));
	SHARC_SET_FLAG_AC_SUB(r, 0, SHARC_REG(rx));

	if ((sharc.mode1 & SHARC_MODE1_ALUSAT) && (sharc.astat & SHARC_AV)) {
		r = sharc_SATURATE(r);
	}

	SHARC_SET_FLAG_AN(r);
	SHARC_SET_FLAG_AZ(r);

	SHARC_REG(rn) = r;
	sharc.astat &= ~(uint32_t) SHARC_AF;
}

/* Rn = ABS Rx */
static void sharc_compute_abs(int rn, int rx) {
	// MAME takes std::abs of the register, then tests the result's sign for the overflow (AV, AOS,
	// saturation) and AN. std::abs(0x80000000) is undefined in C++; it gives 0x80000000, and the
	// compilers MAME is built with (GCC, Clang) take the result to be positive and drop both tests:
	// MAME as built gives 0x80000000 with AV, AN and AZ clear and no saturation (sharcfuzz). So does
	// this, on purpose.
	uint32_t r = ((int32_t) SHARC_REG(rx) < 0) ? 0u - SHARC_REG(rx) : SHARC_REG(rx);

	SHARC_CLEAR_ALU_FLAGS();
	SHARC_SET_FLAG_AZ(r);
	sharc.astat |= ((int32_t) SHARC_REG(rx) < 0) ? SHARC_AS : 0;

	SHARC_REG(rn) = r;
	sharc.astat &= ~(uint32_t) SHARC_AF;
}

/* Rn = PASS Rx */
static void sharc_compute_pass(int rn, int rx) {
	SHARC_CLEAR_ALU_FLAGS();
	/* TODO: floating-point extension field is set to 0 */

	SHARC_REG(rn) = SHARC_REG(rx);
	if (SHARC_REG(rn) == 0) {
		sharc.astat |= SHARC_AZ;
	}
	if (SHARC_REG(rn) & 0x80000000u) {
		sharc.astat |= SHARC_AN;
	}

	sharc.astat &= ~(uint32_t) SHARC_AF;
}

// The logical operations, MIN, MAX and CLIP set AN and AZ alone.
static inline void sharc_compute_logic_result(int rn, uint32_t r) {
	SHARC_CLEAR_ALU_FLAGS();
	SHARC_SET_FLAG_AN(r);
	SHARC_SET_FLAG_AZ(r);

	SHARC_REG(rn) = r;
	sharc.astat &= ~(uint32_t) SHARC_AF;
}

/* Rn = Rx AND Ry */
static void sharc_compute_and(int rn, int rx, int ry) {
	sharc_compute_logic_result(rn, SHARC_REG(rx) & SHARC_REG(ry));
}

/* Rn = Rx OR Ry */
static void sharc_compute_or(int rn, int rx, int ry) {
	sharc_compute_logic_result(rn, SHARC_REG(rx) | SHARC_REG(ry));
}

/* Rn = Rx XOR Ry */
static void sharc_compute_xor(int rn, int rx, int ry) {
	sharc_compute_logic_result(rn, SHARC_REG(rx) ^ SHARC_REG(ry));
}

/* Rn = NOT Rx */
static void sharc_compute_not(int rn, int rx) {
	sharc_compute_logic_result(rn, ~SHARC_REG(rx));
}

/* Rn = MIN(Rx, Ry) */
static void sharc_compute_min(int rn, int rx, int ry) {
	int32_t const x = (int32_t) SHARC_REG(rx), y = (int32_t) SHARC_REG(ry);
	sharc_compute_logic_result(rn, (uint32_t) ((y < x) ? y : x));
}

/* Rn = MAX(Rx, Ry) */
static void sharc_compute_max(int rn, int rx, int ry) {
	int32_t const x = (int32_t) SHARC_REG(rx), y = (int32_t) SHARC_REG(ry);
	sharc_compute_logic_result(rn, (uint32_t) ((x < y) ? y : x));
}

/* Rn = CLIP Rx BY Ry */
static void sharc_compute_clip(int rn, int rx, int ry) {
	// (std::abs of 0x80000000 is itself, and so is its negation: CLIP by it gives 0x80000000)
	uint32_t const ury = SHARC_REG(ry);
	int32_t const absry = (int32_t) (((int32_t) ury < 0) ? 0u - ury : ury);
	int32_t const negabsry = (int32_t) (0u - (uint32_t) absry);
	int32_t const x = (int32_t) SHARC_REG(rx);
	int32_t const r = (x < negabsry) ? negabsry : (absry < x) ? absry : x;  // std::clamp
	sharc_compute_logic_result(rn, (uint32_t) r);
}

/*****************************************************************************/
/* Floating-point ALU operations */

/* Fn = Fx + Fy */
static void sharc_compute_fadd(int fn, int fx, int fy) {
	SHARC_CLEAR_ALU_FLAGS();
	SHARC_REG(fn) = sharc_FADD(fx, fy);
}

/* Fn = Fx - Fy */
static void sharc_compute_fsub(int fn, int fx, int fy) {
	SHARC_CLEAR_ALU_FLAGS();
	SHARC_REG(fn) = sharc_FSUB(fx, fy);
}

// ABS(Fx + Fy) and ABS(Fx - Fy) once the sum or difference is made.
static inline uint32_t sharc_float_abs_result(uint32_t r) {
	r &= ~SHARC_FLOAT_SIGN_MASK;

	if (r == SHARC_FLOAT_EXPONENT_MASK) {  // sign bit won't be set, avoid redundant masking
		sharc.astat |= SHARC_AV;
		sharc.stky |= SHARC_AVS;
		if (sharc.mode1 & SHARC_MODE1_TRUNCATE) {
			r = 0x7f7fffff;
		}
	} else if (sharc_IS_FLOAT_DENORMAL_OR_ZERO(r)) {
		sharc.astat |= SHARC_AZ;
		sharc.stky |= ((r & SHARC_FLOAT_MANTISSA_MASK) != 0) ? SHARC_AUS : 0;
		r = 0;
	}
	return r;
}

/* Fn = ABS(Fx + Fy) */
static void sharc_compute_fadd_abs(int fn, int fx, int fy) {
	SHARC_CLEAR_ALU_FLAGS();

	uint32_t r;
	if (sharc_IS_FLOAT_NAN_ADD(SHARC_REG(fx), SHARC_REG(fy))) {
		r = SHARC_FLOAT_CANONICAL_NAN;
		sharc.astat |= SHARC_AI;
		sharc.stky |= SHARC_AIS;
	} else {
		float const x = sharc_u2f(sharc_FLOAT_FLUSH_DENORMAL(SHARC_REG(fx)));
		float const y = sharc_u2f(sharc_FLOAT_FLUSH_DENORMAL(SHARC_REG(fy)));
		r = sharc_float_abs_result(sharc_f2u(x + y));
	}

	SHARC_REG(fn) = r;
	sharc.astat |= SHARC_AF;
}

/* Fn = ABS(Fx - Fy) */
static void sharc_compute_fsub_abs(int fn, int fx, int fy) {
	SHARC_CLEAR_ALU_FLAGS();

	uint32_t r;
	if (sharc_IS_FLOAT_NAN_SUB(SHARC_REG(fx), SHARC_REG(fy))) {
		r = SHARC_FLOAT_CANONICAL_NAN;
		sharc.astat |= SHARC_AI;
		sharc.stky |= SHARC_AIS;
	} else {
		float const x = sharc_u2f(sharc_FLOAT_FLUSH_DENORMAL(SHARC_REG(fx)));
		float const y = sharc_u2f(sharc_FLOAT_FLUSH_DENORMAL(SHARC_REG(fy)));
		r = sharc_float_abs_result(sharc_f2u(x - y));
	}

	SHARC_REG(fn) = r;
	sharc.astat |= SHARC_AF;
}

/* Fn = (Fx + Fy) / 2 */
static void sharc_compute_favg(int fn, int fx, int fy) {
	SHARC_CLEAR_ALU_FLAGS();
	SHARC_REG(fn) = sharc_FAVG(fx, fy);
}

/* COMP(Fx, Fy) */
static void sharc_compute_fcomp(int fx, int fy) {
	SHARC_CLEAR_ALU_FLAGS();
	if (sharc_IS_FLOAT_NAN(SHARC_REG(fx)) || sharc_IS_FLOAT_NAN(SHARC_REG(fy))) {
		sharc.astat |= SHARC_AI;
		sharc.stky |= SHARC_AIS;
	} else {
		float const x = sharc_u2f(SHARC_REG(fx)), y = sharc_u2f(SHARC_REG(fy));
		if (x == y) {
			sharc.astat |= SHARC_AZ;
		} else if (x < y) {
			sharc.astat |= SHARC_AN;
		}
	}

	// TODO: confirm whether this is set for unordered operands
	sharc_compare_accumulate();

	sharc.astat |= SHARC_AF;
}

/* Fn = -Fx */
static void sharc_compute_fneg(int fn, int fx) {
	SHARC_CLEAR_ALU_FLAGS();

	uint32_t r;
	if (sharc_IS_FLOAT_NAN(SHARC_REG(fx))) {
		r = SHARC_FLOAT_CANONICAL_NAN;
		sharc.astat |= SHARC_AI;
		sharc.stky |= SHARC_AIS;
	} else {
		if (sharc_IS_FLOAT_DENORMAL_OR_ZERO(SHARC_REG(fx))) {
			r = ~SHARC_REG(fx) & SHARC_FLOAT_SIGN_MASK;
			sharc.astat |= SHARC_AZ;
		} else {
			r = SHARC_REG(fx) ^ SHARC_FLOAT_SIGN_MASK;
		}
		sharc.astat |= (r & SHARC_FLOAT_SIGN_MASK) ? SHARC_AN : 0;
	}

	SHARC_REG(fn) = r;
	sharc.astat |= SHARC_AF;
}

/* Fn = ABS Fx */
static void sharc_compute_fabs(int fn, int fx) {
	SHARC_CLEAR_ALU_FLAGS();
	SHARC_REG(fn) = sharc_FABS(fx);
}

/* Fn = PASS Fx */
static void sharc_compute_fpass(int fn, int fx) {
	SHARC_CLEAR_ALU_FLAGS();

	uint32_t r;
	if (sharc_IS_FLOAT_NAN(SHARC_REG(fx))) {
		r = SHARC_FLOAT_CANONICAL_NAN;
		sharc.astat |= SHARC_AI;
		sharc.stky |= SHARC_AIS;
	} else {
		if (sharc_IS_FLOAT_DENORMAL_OR_ZERO(SHARC_REG(fx))) {
			r = SHARC_REG(fx) & SHARC_FLOAT_SIGN_MASK;
			sharc.astat |= SHARC_AZ;
		} else {
			r = SHARC_REG(fx);
		}
		sharc.astat |= (r & SHARC_FLOAT_SIGN_MASK) ? SHARC_AN : 0;
	}

	SHARC_REG(fn) = r;
	sharc.astat |= SHARC_AF;
}

/* Fn = SCALB Fx BY Fy */
static void sharc_compute_scalb(int fn, int fx, int ry) {
	// verified
	SHARC_CLEAR_ALU_FLAGS();

	if (sharc_IS_FLOAT_NAN(SHARC_REG(fx))) {
		sharc.astat |= SHARC_AI;
		sharc.stky |= SHARC_AIS;

		SHARC_REG(fn) = SHARC_FLOAT_CANONICAL_NAN;
	} else {
		uint32_t const r = sharc_SCALB(SHARC_REG(fx), ry);

		// AN
		SHARC_SET_FLAG_AN(r);
		// AZ
		sharc.astat |= sharc_IS_FLOAT_ZERO(r) ? SHARC_AZ : 0;
		// AUS
		sharc.stky |= sharc_IS_FLOAT_DENORMAL(r) ? SHARC_AUS : 0;

		SHARC_REG(fn) = r;
	}
	sharc.astat |= SHARC_AF;
}

/* Rn = LOGB Fx */
static void sharc_compute_logb(int rn, int fx) {
	// verified
	uint32_t const r = SHARC_REG(fx);

	SHARC_CLEAR_ALU_FLAGS();

	if (sharc_IS_FLOAT_INFINITY(SHARC_REG(fx))) {
		SHARC_REG(rn) = SHARC_FLOAT_INFINITY;

		sharc.astat |= SHARC_AV;
	} else if (sharc_IS_FLOAT_ZERO(SHARC_REG(fx))) {
		SHARC_REG(rn) = SHARC_FLOAT_SIGN_MASK | SHARC_FLOAT_INFINITY;

		sharc.astat |= SHARC_AV;
	} else if (sharc_IS_FLOAT_NAN(SHARC_REG(fx))) {
		SHARC_REG(rn) = SHARC_FLOAT_CANONICAL_NAN;

		sharc.astat |= SHARC_AI;
		sharc.stky |= SHARC_AIS;
	} else {
		int const exponent = sharc_float_get_unbiased_exponent(r);

		// AN
		SHARC_SET_FLAG_AN(exponent);
		// AZ
		SHARC_SET_FLAG_AZ(exponent);

		SHARC_REG(rn) = (uint32_t) exponent;
	}
	sharc.astat |= SHARC_AF;
}

// FIX's conversion: floorf (TRUNCATE set) or nearbyintf (the host's round to nearest, as MAME assumes),
// then to an integer the way x86-64 does it (sharc_f2i).
static inline uint32_t sharc_fix_round(float f) {
	return sharc_f2i((sharc.mode1 & SHARC_MODE1_TRUNCATE) ? floorf(f) : nearbyintf(f));
}

/* Rn = FIX Fx BY Ry */
static void sharc_compute_fix_scaled(int rn, int fx, int ry) {
	uint32_t const r_alu = sharc_SCALB(SHARC_REG(fx), ry);
	uint32_t const alu_i = sharc_fix_round(sharc_u2f(r_alu));

	SHARC_CLEAR_ALU_FLAGS();
	SHARC_SET_FLAG_AN(alu_i);
	// AZ
	SHARC_SET_FLAG_AZ(alu_i);
	// AU
	sharc.stky |= sharc_IS_FLOAT_DENORMAL(r_alu) ? SHARC_AUS : 0;
	// AI
	sharc.astat |= sharc_IS_FLOAT_NAN(SHARC_REG(fx)) ? SHARC_AI : 0;
	/* TODO: AV flag */

	SHARC_REG(rn) = alu_i;
	sharc.astat |= SHARC_AF;
}

/* Rn = FIX Fx */
static void sharc_compute_fix(int rn, int fx) {
	uint32_t const r_alu = SHARC_REG(fx);
	uint32_t const alu_i = sharc_fix_round(sharc_u2f(r_alu));

	SHARC_CLEAR_ALU_FLAGS();
	SHARC_SET_FLAG_AN(alu_i);
	// AZ
	SHARC_SET_FLAG_AZ(alu_i);
	// AU
	sharc.stky |= sharc_IS_FLOAT_DENORMAL(r_alu) ? SHARC_AUS : 0;
	// AI
	sharc.astat |= sharc_IS_FLOAT_NAN(SHARC_REG(fx)) ? SHARC_AI : 0;
	/* TODO: AV flag */

	SHARC_REG(rn) = alu_i;
	sharc.astat |= SHARC_AF;
}

/* Fn = FLOAT Rx BY Ry */
static void sharc_compute_float_scaled(int fn, int rx, int ry) {
	uint32_t const x = sharc_f2u((float) (int32_t) SHARC_REG(rx));

	// verified
	SHARC_CLEAR_ALU_FLAGS();

	SHARC_REG(fn) = sharc_SCALB(x, ry);

	// AN
	SHARC_SET_FLAG_AN(SHARC_REG(fn));
	// AZ
	sharc.astat |= sharc_IS_FLOAT_DENORMAL_OR_ZERO(SHARC_REG(fn)) ? SHARC_AZ : 0;
	// AU
	sharc.stky |= sharc_IS_FLOAT_DENORMAL(SHARC_REG(fn)) ? SHARC_AUS : 0;

	sharc.astat |= SHARC_AF;
}

/* Fn = FLOAT Rx */
static void sharc_compute_float(int fn, int rx) {
	// verified
	SHARC_REG(fn) = sharc_f2u((float) (int32_t) SHARC_REG(rx));

	SHARC_CLEAR_ALU_FLAGS();
	// AN
	SHARC_SET_FLAG_AN(SHARC_REG(fn));
	// AZ
	sharc.astat |= sharc_IS_FLOAT_DENORMAL_OR_ZERO(SHARC_REG(fn)) ? SHARC_AZ : 0;
	// AUS
	sharc.stky |= sharc_IS_FLOAT_DENORMAL(SHARC_REG(fn)) ? SHARC_AUS : 0;
	/* TODO: AV flag */

	sharc.astat |= SHARC_AF;
}

/* Fn = RECIPS Fx */
static void sharc_compute_recips(int fn, int fx) {
	// verified
	uint32_t r;

	SHARC_CLEAR_ALU_FLAGS();

	if (sharc_IS_FLOAT_NAN(SHARC_REG(fx))) {
		// NaN
		r = SHARC_FLOAT_CANONICAL_NAN;

		// AI
		sharc.astat |= SHARC_AI;

		// AIS
		sharc.stky |= SHARC_AIS;
	} else if (sharc_IS_FLOAT_ZERO(SHARC_REG(fx))) {
		// +- Zero
		r = (SHARC_REG(fx) & SHARC_FLOAT_SIGN_MASK) | SHARC_FLOAT_INFINITY;

		sharc.astat |= SHARC_AV;
	} else {
		uint32_t const mantissa = SHARC_REG(fx) & SHARC_FLOAT_MANTISSA_MASK;
		uint32_t const sign = SHARC_REG(fx) & SHARC_FLOAT_SIGN_MASK;

		int res_exponent = -sharc_float_get_unbiased_exponent(SHARC_REG(fx)) - 1;

		uint32_t res_mantissa = sharc_recips_mantissa_lookup[mantissa >> 16];

		if (res_exponent > 125 || res_exponent < -126) {
			res_exponent = 0;
			res_mantissa = 0;
		} else {
			res_exponent = (res_exponent + SHARC_FLOAT_EXPONENT_BIAS) & 0xff;
		}

		r = sign | ((uint32_t) res_exponent << SHARC_FLOAT_EXPONENT_SHIFT) | res_mantissa;

		SHARC_SET_FLAG_AN(SHARC_REG(fx));
		// AZ
		sharc.astat |= sharc_IS_FLOAT_ZERO(r) ? SHARC_AZ : 0;
	}

	SHARC_REG(fn) = r;
	sharc.astat |= SHARC_AF;
}

/* Fn = RSQRTS Fx */
static void sharc_compute_rsqrts(int fn, int fx) {
	// verified
	uint32_t r;

	if (SHARC_REG(fx) > 0x80000000u) {
		// non-zero negative
		r = SHARC_FLOAT_CANONICAL_NAN;
	} else if (sharc_IS_FLOAT_NAN(SHARC_REG(fx))) {
		// NaN
		r = SHARC_FLOAT_CANONICAL_NAN;
	} else {
		uint32_t const mantissa = SHARC_REG(fx) & 0xffffff;  // mantissa + LSB of biased exponent
		uint32_t const sign = SHARC_REG(fx) & SHARC_FLOAT_SIGN_MASK;

		// (an arithmetic shift of the signed exponent, as MAME's compilers do it)
		int32_t const res_exponent = -(sharc_float_get_unbiased_exponent(SHARC_REG(fx)) >> 1) - 1;

		uint32_t const res_mantissa = sharc_rsqrts_mantissa_lookup[mantissa >> 17];

		r = sign | sharc_float_make_biased_exponent(res_exponent) | res_mantissa;
	}

	SHARC_CLEAR_ALU_FLAGS();
	// AN
	sharc.astat |= (SHARC_REG(fx) == 0x80000000u) ? SHARC_AN : 0;
	// AZ & AV
	sharc.astat |= sharc_IS_FLOAT_ZERO(r) ? SHARC_AZ : 0;
	sharc.astat |= sharc_IS_FLOAT_ZERO(SHARC_REG(fx)) ? SHARC_AV : 0;
	// AI
	sharc.astat |= (sharc_IS_FLOAT_NAN(SHARC_REG(fx)) || (SHARC_REG(fx) & SHARC_FLOAT_SIGN_MASK)) ? SHARC_AI : 0;
	// AIS
	if (sharc.astat & SHARC_AI) {
		sharc.stky |= SHARC_AIS;
	}

	SHARC_REG(fn) = r;
	sharc.astat |= SHARC_AF;
}

/* Fn = COPYSIGN(Fx, Fy) */
static void sharc_compute_fcopysign(int fn, int fx, int fy) {
	SHARC_CLEAR_ALU_FLAGS();

	uint32_t r;
	if (sharc_IS_FLOAT_NAN(SHARC_REG(fx)) || sharc_IS_FLOAT_NAN(SHARC_REG(fy))) {
		r = SHARC_FLOAT_CANONICAL_NAN;
		sharc.astat |= SHARC_AI;
		sharc.stky |= SHARC_AIS;
	} else {
		r = SHARC_REG(fy) & SHARC_FLOAT_SIGN_MASK;
		sharc.astat |= r ? SHARC_AN : 0;  // only the sign bit is set here so it avoids need to mask
		if (sharc_IS_FLOAT_DENORMAL_OR_ZERO(SHARC_REG(fx))) {
			sharc.astat |= SHARC_AZ;
		} else {
			r |= SHARC_REG(fx) & ~SHARC_FLOAT_SIGN_MASK;
		}
	}

	SHARC_REG(fn) = r;
	sharc.astat |= SHARC_AF;
}

/* Fn = MIN(Fx, Fy) */
static void sharc_compute_fmin(int fn, int fx, int fy) {
	SHARC_CLEAR_ALU_FLAGS();
	SHARC_REG(fn) = sharc_FMIN(fx, fy);
}

/* Fn = MAX(Fx, Fy) */
static void sharc_compute_fmax(int fn, int fx, int fy) {
	SHARC_CLEAR_ALU_FLAGS();
	SHARC_REG(fn) = sharc_FMAX(fx, fy);
}

/* Fn = CLIP Fx BY Fy */
static void sharc_compute_fclip(int fn, int fx, int fy) {
	SHARC_CLEAR_ALU_FLAGS();

	uint32_t r;
	if (sharc_IS_FLOAT_NAN(SHARC_REG(fx)) || sharc_IS_FLOAT_NAN(SHARC_REG(fy))) {
		r = SHARC_FLOAT_CANONICAL_NAN;
		sharc.astat |= SHARC_AI;
		sharc.stky |= SHARC_AIS;
	} else {
		if (sharc_IS_FLOAT_DENORMAL_OR_ZERO(SHARC_REG(fx)) || sharc_IS_FLOAT_DENORMAL_OR_ZERO(SHARC_REG(fy))) {
			r = SHARC_REG(fx) & SHARC_FLOAT_SIGN_MASK;
			sharc.astat |= SHARC_AZ;
		} else {
			uint32_t const absry = SHARC_REG(fy) & ~SHARC_FLOAT_SIGN_MASK;
			uint32_t const negabsry = SHARC_REG(fy) | SHARC_FLOAT_SIGN_MASK;
			float const x = sharc_u2f(SHARC_REG(fx));
			// std::clamp(x, -|y|, |y|)
			r = (x < sharc_u2f(negabsry)) ? negabsry : (sharc_u2f(absry) < x) ? absry : SHARC_REG(fx);
			sharc.astat |= sharc_IS_FLOAT_ZERO(r) ? SHARC_AZ : 0;
		}
		sharc.astat |= (r & SHARC_FLOAT_SIGN_MASK) ? SHARC_AN : 0;
	}

	SHARC_REG(fn) = r;
	sharc.astat |= SHARC_AF;
}

/*****************************************************************************/
/* Multiplier opcodes */

/* Rn = (unsigned)Rx * (unsigned)Ry, integer, no rounding */
static void sharc_compute_mul_uuin(int rn, int rx, int ry) {
	uint64_t const r = (uint64_t) SHARC_REG(rx) * SHARC_REG(ry);

	SHARC_CLEAR_MULTIPLIER_FLAGS();
	SHARC_SET_FLAG_MN((uint32_t) r);
	SHARC_SET_FLAG_MV(r);
	SHARC_SET_FLAG_MU(r);

	SHARC_REG(rn) = (uint32_t) r;
}

static inline uint64_t sharc_mul_32x32(uint32_t a, uint32_t b) {
	return (uint64_t) ((int64_t) (int32_t) a * (int32_t) b);
}

/* Rn = (signed)Rx * (signed)Ry, integer, no rounding */
static void sharc_compute_mul_ssin(int rn, int rx, int ry) {
	uint64_t const r = sharc_mul_32x32(SHARC_REG(rx), SHARC_REG(ry));

	SHARC_CLEAR_MULTIPLIER_FLAGS();
	SHARC_SET_FLAG_MN((uint32_t) r);
	SHARC_SET_FLAG_MV(r);
	SHARC_SET_FLAG_MU(r);

	SHARC_REG(rn) = (uint32_t) r;
}

/* MRF + (signed)Rx * (signed)Ry, integer, no rounding */
static uint32_t sharc_compute_mrf_plus_mul_ssin(int rx, int ry) {
	uint64_t const r = sharc.mrf + sharc_mul_32x32(SHARC_REG(rx), SHARC_REG(ry));

	SHARC_CLEAR_MULTIPLIER_FLAGS();
	SHARC_SET_FLAG_MN((uint32_t) r);
	SHARC_SET_FLAG_MV(r);
	SHARC_SET_FLAG_MU(r);

	return (uint32_t) r;
}

/* MRB + (signed)Rx * (signed)Ry, integer, no rounding */
static uint32_t sharc_compute_mrb_plus_mul_ssin(int rx, int ry) {
	uint64_t const r = sharc.mrb + sharc_mul_32x32(SHARC_REG(rx), SHARC_REG(ry));

	SHARC_CLEAR_MULTIPLIER_FLAGS();
	SHARC_SET_FLAG_MN((uint32_t) r);
	SHARC_SET_FLAG_MV(r);
	SHARC_SET_FLAG_MU(r);

	return (uint32_t) r;
}

/* Fn = Fx * Fy */
static void sharc_compute_fmul(int fn, int fx, int fy) {
	SHARC_CLEAR_MULTIPLIER_FLAGS();
	SHARC_REG(fn) = sharc_FMUL(fx, fy);
}

/*****************************************************************************/

/* multi function opcodes */

/* integer*/
static void sharc_compute_multi_mr_to_reg(int ai, int rk) {
	switch (ai) {
	case 0: sharc_SET_UREG(rk, (uint32_t) sharc.mrf); break;
	case 1: sharc_SET_UREG(rk, (uint32_t) (sharc.mrf >> 32)); break;
	case 4: sharc_SET_UREG(rk, (uint32_t) sharc.mrb); break;
	case 5: sharc_SET_UREG(rk, (uint32_t) (sharc.mrb >> 32)); break;
	case 2:
		SHARC_LOG("SHARC: tried to load MR2F\n");
		sharc_fatal();
		return;
	case 6:
		SHARC_LOG("SHARC: tried to load MR2B\n");
		sharc_fatal();
		return;
	default:
		SHARC_LOG("SHARC: unknown ai %d in mr_to_reg\n", ai);
		sharc_fatal();
		return;
	}

	SHARC_CLEAR_MULTIPLIER_FLAGS();
}

static void sharc_compute_multi_reg_to_mr(int ai, int rk) {
	switch (ai) {
	// MAME's "mrf &= ~0xffffffff" complements a 32-bit constant: it clears all of MR, so MR0 written
	// clears MR1 (sharcfuzz)
	case 0: sharc.mrf = sharc_GET_UREG(rk); break;
	case 1: sharc.mrf &= 0xffffffff; sharc.mrf |= (uint64_t) sharc_GET_UREG(rk) << 32; break;
	case 4: sharc.mrb = sharc_GET_UREG(rk); break;
	case 5: sharc.mrb &= 0xffffffff; sharc.mrb |= (uint64_t) sharc_GET_UREG(rk) << 32; break;
	case 2:
		SHARC_LOG("SHARC: tried to write MR2F\n");
		sharc_fatal();
		return;
	case 6:
		SHARC_LOG("SHARC: tried to write MR2B\n");
		sharc_fatal();
		return;
	default:
		SHARC_LOG("SHARC: unknown ai %d in reg_to_mr\n", ai);
		sharc_fatal();
		return;
	}

	SHARC_CLEAR_MULTIPLIER_FLAGS();
}

/* Ra = Rx + Ry,   Rs = Rx - Ry */
static void sharc_compute_dual_add_sub(int ra, int rs, int rx, int ry) {
	uint32_t const x = SHARC_REG(rx), y = SHARC_REG(ry);
	uint32_t r_add = x + y;
	uint32_t r_sub = x - y;
	int const av_add = (~(x ^ y) & (x ^ r_add) & 0x80000000u) != 0;
	int const av_sub = ((x ^ y) & (x ^ r_sub) & 0x80000000u) != 0;

	SHARC_CLEAR_ALU_FLAGS();
	if (av_add || av_sub) {
		sharc.astat |= SHARC_AV;
		sharc.stky |= SHARC_AOS;
	}
	sharc.astat |= ((r_add < x) || (r_sub <= x)) ? SHARC_AC : 0;

	if (sharc.mode1 & SHARC_MODE1_ALUSAT) {
		if (av_add) {
			r_add = sharc_SATURATE(r_add);
		}
		if (av_sub) {
			r_sub = sharc_SATURATE(r_sub);
		}
	}

	sharc.astat |= ((r_add == 0) || (r_sub == 0)) ? SHARC_AZ : 0;
	sharc.astat |= ((r_add | r_sub) & 0x80000000u) ? SHARC_AN : 0;

	SHARC_REG(ra) = r_add;
	SHARC_REG(rs) = r_sub;

	sharc.astat &= ~(uint32_t) SHARC_AF;
}

// MAME's mul_32x32_shift(a, b, 31): the signed product's bits 31-62.
static inline uint32_t sharc_mul_32x32_shift31(uint32_t a, uint32_t b) {
	return (uint32_t) (int32_t) ((int64_t) (int32_t) a * (int32_t) b >> 31);
}

/* Rm = (signed)Rxm * (signed)Rym, fractional, rounding,   Ra = Rxa + Rya */
static void sharc_compute_mul_ssfr_add(int rm, int rxm, int rym, int ra, int rxa, int rya) {
	uint32_t const r_mul = sharc_mul_32x32_shift31(SHARC_REG(rxm), SHARC_REG(rym));
	uint32_t const r_add = SHARC_REG(rxa) + SHARC_REG(rya);

	SHARC_CLEAR_MULTIPLIER_FLAGS();
	SHARC_SET_FLAG_MN(r_mul);
	/* TODO: MV flag */
	/* TODO: MU flag */
	/* TODO: MI flag */

	SHARC_CLEAR_ALU_FLAGS();
	SHARC_SET_FLAG_AN(r_add);
	SHARC_SET_FLAG_AZ(r_add);
	SHARC_SET_FLAG_AV_ADD(r_add, SHARC_REG(rxa), SHARC_REG(rya));
	SHARC_SET_FLAG_AC_ADD(r_add, SHARC_REG(rxa), SHARC_REG(rya));

	SHARC_REG(rm) = r_mul;
	SHARC_REG(ra) = r_add;

	sharc.astat &= ~(uint32_t) SHARC_AF;
}

/* Rm = (signed)Rxm * (signed)Rym, fractional, rounding,   Ra = Rxa - Rya */
static void sharc_compute_mul_ssfr_sub(int rm, int rxm, int rym, int ra, int rxa, int rya) {
	uint32_t const r_mul = sharc_mul_32x32_shift31(SHARC_REG(rxm), SHARC_REG(rym));
	uint32_t const r_sub = SHARC_REG(rxa) - SHARC_REG(rya);

	SHARC_CLEAR_MULTIPLIER_FLAGS();
	SHARC_SET_FLAG_MN(r_mul);
	/* TODO: MV flag */
	/* TODO: MU flag */
	/* TODO: MI flag */

	SHARC_CLEAR_ALU_FLAGS();
	SHARC_SET_FLAG_AN(r_sub);
	SHARC_SET_FLAG_AZ(r_sub);
	SHARC_SET_FLAG_AV_SUB(r_sub, SHARC_REG(rxa), SHARC_REG(rya));
	SHARC_SET_FLAG_AC_SUB(r_sub, SHARC_REG(rxa), SHARC_REG(rya));

	SHARC_REG(rm) = r_mul;
	SHARC_REG(ra) = r_sub;

	sharc.astat &= ~(uint32_t) SHARC_AF;
}

/*****************************************************************************/
/* Dual add/subtract */

/* Fa = Fx + Fy,   Fs = Fx - Fy */
static void sharc_compute_dual_fadd_fsub(int fa, int fs, int fx, int fy) {
	uint32_t r_add, r_sub;
	SHARC_CLEAR_ALU_FLAGS();
	sharc_FADD_FSUB(fx, fy, &r_add, &r_sub);
	SHARC_REG(fa) = r_add;
	SHARC_REG(fs) = r_sub;
}

/*****************************************************************************/
/* Floating-point multiplication and ALU operation */

/* Fm = Fxm * Fym,   Fa = Fxa + Fya */
static void sharc_compute_fmul_fadd(int fm, int fxm, int fym, int fa, int fxa, int fya) {
	SHARC_CLEAR_MULTIPLIER_FLAGS();
	SHARC_CLEAR_ALU_FLAGS();

	uint32_t const r_mul = sharc_FMUL(fxm, fym);
	uint32_t const r_alu = sharc_FADD(fxa, fya);

	SHARC_REG(fm) = r_mul;
	SHARC_REG(fa) = r_alu;
}

/* Fm = Fxm * Fym,   Fa = Fxa - Fya */
static void sharc_compute_fmul_fsub(int fm, int fxm, int fym, int fa, int fxa, int fya) {
	SHARC_CLEAR_MULTIPLIER_FLAGS();
	SHARC_CLEAR_ALU_FLAGS();

	uint32_t const r_mul = sharc_FMUL(fxm, fym);
	uint32_t const r_alu = sharc_FSUB(fxa, fya);

	SHARC_REG(fm) = r_mul;
	SHARC_REG(fa) = r_alu;
}

/* Fm = Fxm * Fym,   Fa = FLOAT Rxa BY Rya */
static void sharc_compute_fmul_float_scaled(int fm, int fxm, int fym, int fa, int rxa, int rya) {
	SHARC_CLEAR_MULTIPLIER_FLAGS();
	SHARC_CLEAR_ALU_FLAGS();

	uint32_t const r_mul = sharc_FMUL(fxm, fym);

	uint32_t const x = sharc_f2u((float) (int32_t) SHARC_REG(rxa));
	uint32_t const r_alu = sharc_SCALB(x, rya);

	sharc.astat |= (sharc_u2f(r_alu) < 0.0f) ? SHARC_AN : 0;
	// AZ
	sharc.astat |= sharc_IS_FLOAT_DENORMAL_OR_ZERO(r_alu) ? SHARC_AZ : 0;
	// AU
	sharc.stky |= sharc_IS_FLOAT_DENORMAL(r_alu) ? SHARC_AUS : 0;
	/* TODO: set AV if overflowed */

	SHARC_REG(fm) = r_mul;
	SHARC_REG(fa) = r_alu;
	sharc.astat |= SHARC_AF;
}

/* Fm = Fxm * Fym,   Ra = FIX Fxa BY Rya */
static void sharc_compute_fmul_fix_scaled(int fm, int fxm, int fym, int ra, int fxa, int rya) {
	SHARC_CLEAR_MULTIPLIER_FLAGS();
	SHARC_CLEAR_ALU_FLAGS();

	uint32_t const r_mul = sharc_FMUL(fxm, fym);

	uint32_t const r_alu = sharc_SCALB(SHARC_REG(fxa), rya);
	uint32_t alu_i;

	if (sharc.mode1 & SHARC_MODE1_TRUNCATE) {
		alu_i = sharc_f2i(sharc_u2f(r_alu));  // (toward zero here, where FIX alone floors)
	} else {
		alu_i = sharc_f2i(nearbyintf(sharc_u2f(r_alu)));  // assume rounding mode is set to FE_TONEAREST
	}

	SHARC_SET_FLAG_AN(alu_i);
	// AZ
	SHARC_SET_FLAG_AZ(alu_i);
	// AU
	sharc.stky |= sharc_IS_FLOAT_DENORMAL(r_alu) ? SHARC_AUS : 0;
	// AI
	sharc.astat |= sharc_IS_FLOAT_NAN(SHARC_REG(fxa)) ? SHARC_AI : 0;
	/* TODO: AV flag */

	SHARC_REG(fm) = r_mul;
	SHARC_REG(ra) = alu_i;
	sharc.astat |= SHARC_AF;
}

static void sharc_compute_fmul_favg(int fm, int fxm, int fym, int fa, int fxa, int fya) {
	SHARC_CLEAR_MULTIPLIER_FLAGS();
	SHARC_CLEAR_ALU_FLAGS();

	uint32_t const r_mul = sharc_FMUL(fxm, fym);
	uint32_t const r_alu = sharc_FAVG(fxa, fya);

	SHARC_REG(fm) = r_mul;
	SHARC_REG(fa) = r_alu;
}

static void sharc_compute_fmul_fabs(int fm, int fxm, int fym, int fa, int fxa) {
	SHARC_CLEAR_MULTIPLIER_FLAGS();
	SHARC_CLEAR_ALU_FLAGS();

	uint32_t const r_mul = sharc_FMUL(fxm, fym);
	uint32_t const r_alu = sharc_FABS(fxa);

	SHARC_REG(fm) = r_mul;
	SHARC_REG(fa) = r_alu;
}

/* Fm = Fxm * Fym,   Fa = MAX(Fxa, Fya) */
static void sharc_compute_fmul_fmax(int fm, int fxm, int fym, int fa, int fxa, int fya) {
	SHARC_CLEAR_MULTIPLIER_FLAGS();
	SHARC_CLEAR_ALU_FLAGS();

	uint32_t const r_mul = sharc_FMUL(fxm, fym);
	uint32_t const r_alu = sharc_FMAX(fxa, fya);

	SHARC_REG(fm) = r_mul;
	SHARC_REG(fa) = r_alu;
}

/* Fm = Fxm * Fym,   Fa = MIN(Fxa, Fya) */
static void sharc_compute_fmul_fmin(int fm, int fxm, int fym, int fa, int fxa, int fya) {
	SHARC_CLEAR_MULTIPLIER_FLAGS();
	SHARC_CLEAR_ALU_FLAGS();

	uint32_t const r_mul = sharc_FMUL(fxm, fym);
	uint32_t const r_alu = sharc_FMIN(fxa, fya);

	SHARC_REG(fm) = r_mul;
	SHARC_REG(fa) = r_alu;
}

/*****************************************************************************/
/* Multiplication and dual add/subtract */

/* Fm = Fxm * Fym,   Fa = Fxa + Fya,   Fs = Fxa - Fya */
static void sharc_compute_fmul_dual_fadd_fsub(int fm, int fxm, int fym, int fa, int fs, int fxa, int fya) {
	uint32_t r_add, r_sub;
	SHARC_CLEAR_MULTIPLIER_FLAGS();
	SHARC_CLEAR_ALU_FLAGS();

	uint32_t const r_mul = sharc_FMUL(fxm, fym);
	sharc_FADD_FSUB(fxa, fya, &r_add, &r_sub);

	SHARC_REG(fm) = r_mul;
	SHARC_REG(fa) = r_add;
	SHARC_REG(fs) = r_sub;
}

/*****************************************************************************/
// sharcops.hxx again: COMPUTE

static void sharc_COMPUTE(uint32_t opcode) {
	int const op = (opcode >> 12) & 0xff;
	int const cu = (opcode >> 20) & 0x3;
	int const rn = (opcode >> 8) & 0xf;
	int const rx = (opcode >> 4) & 0xf;
	int const ry = (opcode >> 0) & 0xf;

	if (opcode & 0x400000) { /* Multi-function opcode */
		int const fm = (opcode >> 12) & 0xf;
		int const fa = (opcode >> 8) & 0xf;
		int const fxm = (opcode >> 6) & 0x3;        // registers 0 - 3
		int const fym = ((opcode >> 4) & 0x3) + 4;  // registers 4 - 7
		int const fxa = ((opcode >> 2) & 0x3) + 8;  // registers 8 - 11
		int const fya = (opcode & 0x3) + 12;        // registers 12 - 15

		int const multiop = (opcode >> 16) & 0x3f;
		switch (multiop) {
		case 0x00: sharc_compute_multi_mr_to_reg(op & 0xf, rn); break;
		case 0x01: sharc_compute_multi_reg_to_mr(op & 0xf, rn); break;

		case 0x04: /* Rm = Rxm * Rym (SSFR),   Ra = Rxa + Rya */
			sharc_compute_mul_ssfr_add(fm, fxm, fym, fa, fxa, fya);
			break;

		case 0x05: /* Rm = Rxm * Rym (SSFR),   Ra = Rxa - Rya */
			sharc_compute_mul_ssfr_sub(fm, fxm, fym, fa, fxa, fya);
			break;

		case 0x18: /* Fm = Fxm * Fym,   Fa = Fxa + Fya */
			sharc_compute_fmul_fadd(fm, fxm, fym, fa, fxa, fya);
			break;

		case 0x19: /* Fm = Fxm * Fym,   Fa = Fxa - Fya */
			sharc_compute_fmul_fsub(fm, fxm, fym, fa, fxa, fya);
			break;

		case 0x1a: /* Fm = Fxm * Fym,   Fa = FLOAT Fxa BY Rya */
			sharc_compute_fmul_float_scaled(fm, fxm, fym, fa, fxa, fya);
			break;

		case 0x1b: /* Fm = Fxm * Fym,   Ra = FIX Fxa BY Rya */
			sharc_compute_fmul_fix_scaled(fm, fxm, fym, fa, fxa, fya);
			break;

		case 0x1c: /* Fm = Fxm * Fym,   Fa = (Fxa + Fya) / 2 */
			sharc_compute_fmul_favg(fm, fxm, fym, fa, fxa, fya);
			break;

		case 0x1d: /* Fm = Fxm * Fym,   Fa = ABS Fxa */
			sharc_compute_fmul_fabs(fm, fxm, fym, fa, fxa);
			break;

		case 0x1e: /* Fm = Fxm * Fym,   Fa = MAX(Fxa, Fya) */
			sharc_compute_fmul_fmax(fm, fxm, fym, fa, fxa, fya);
			break;

		case 0x1f: /* Fm = Fxm * Fym,   Fa = MIN(Fxa, Fya) */
			sharc_compute_fmul_fmin(fm, fxm, fym, fa, fxa, fya);
			break;

		case 0x30: case 0x31: case 0x32: case 0x33: case 0x34: case 0x35: case 0x36: case 0x37:
		case 0x38: case 0x39: case 0x3a: case 0x3b: case 0x3c: case 0x3d: case 0x3e: case 0x3f: {
			/* Parallel Multiplier & Dual Add/Subtract */
			/* Floating-point */
			int const fs = (opcode >> 16) & 0xf;
			sharc_compute_fmul_dual_fadd_fsub(fm, fxm, fym, fa, fs, fxa, fya);
			break;
		}

		default:
			SHARC_LOG("SHARC: compute: multi-function opcode %02X not implemented ! (%08X, %08X)\n", multiop, sharc.pc, opcode);
			sharc_fatal();
			break;
		}
		return;
	}

	/* Single-function opcode */
	switch (cu) {
	/* ALU operations */
	case 0:
		switch (op) {
		case 0x01: sharc_compute_add(rn, rx, ry); break;
		case 0x02: sharc_compute_sub(rn, rx, ry); break;
		case 0x05: sharc_compute_add_ci(rn, rx, ry); break;
		case 0x06: sharc_compute_sub_ci(rn, rx, ry); break;
		case 0x0a: sharc_compute_comp(rx, ry); break;
		case 0x21: sharc_compute_pass(rn, rx); break;
		case 0x22: sharc_compute_neg(rn, rx); break;
		case 0x25: sharc_compute_add_ci1(rn, rx); break;
		case 0x26: sharc_compute_sub_ci1(rn, rx); break;
		case 0x29: sharc_compute_inc(rn, rx); break;
		case 0x2a: sharc_compute_dec(rn, rx); break;
		case 0x30: sharc_compute_abs(rn, rx); break;
		case 0x40: sharc_compute_and(rn, rx, ry); break;
		case 0x41: sharc_compute_or(rn, rx, ry); break;
		case 0x42: sharc_compute_xor(rn, rx, ry); break;
		case 0x43: sharc_compute_not(rn, rx); break;
		case 0x61: sharc_compute_min(rn, rx, ry); break;
		case 0x62: sharc_compute_max(rn, rx, ry); break;
		case 0x63: sharc_compute_clip(rn, rx, ry); break;
		case 0x81: sharc_compute_fadd(rn, rx, ry); break;
		case 0x82: sharc_compute_fsub(rn, rx, ry); break;
		case 0x89: sharc_compute_favg(rn, rx, ry); break;
		case 0x8a: sharc_compute_fcomp(rx, ry); break;
		case 0x91: sharc_compute_fadd_abs(rn, rx, ry); break;
		case 0x92: sharc_compute_fsub_abs(rn, rx, ry); break;
		case 0xa1: sharc_compute_fpass(rn, rx); break;
		case 0xa2: sharc_compute_fneg(rn, rx); break;
		case 0xb0: sharc_compute_fabs(rn, rx); break;
		case 0xbd: sharc_compute_scalb(rn, rx, ry); break;
		case 0xc1: sharc_compute_logb(rn, rx); break;
		case 0xc4: sharc_compute_recips(rn, rx); break;
		case 0xc5: sharc_compute_rsqrts(rn, rx); break;
		case 0xc9: sharc_compute_fix(rn, rx); break;
		case 0xca: sharc_compute_float(rn, rx); break;
		case 0xd9: sharc_compute_fix_scaled(rn, rx, ry); break;
		case 0xda: sharc_compute_float_scaled(rn, rx, ry); break;
		case 0xe0: sharc_compute_fcopysign(rn, rx, ry); break;
		case 0xe1: sharc_compute_fmin(rn, rx, ry); break;
		case 0xe2: sharc_compute_fmax(rn, rx, ry); break;
		case 0xe3: sharc_compute_fclip(rn, rx, ry); break;

		case 0x70: case 0x71: case 0x72: case 0x73: case 0x74: case 0x75: case 0x76: case 0x77:
		case 0x78: case 0x79: case 0x7a: case 0x7b: case 0x7c: case 0x7d: case 0x7e: case 0x7f:
			/* Fixed-point Dual Add/Subtract */
			sharc_compute_dual_add_sub((int) sharc_op_get_ra(opcode), (int) sharc_op_get_rs(opcode), rx, ry);
			break;

		case 0xf0: case 0xf1: case 0xf2: case 0xf3: case 0xf4: case 0xf5: case 0xf6: case 0xf7:
		case 0xf8: case 0xf9: case 0xfa: case 0xfb: case 0xfc: case 0xfd: case 0xfe: case 0xff:
			/* Floating-point Dual Add/Subtract */
			sharc_compute_dual_fadd_fsub((int) sharc_op_get_ra(opcode), (int) sharc_op_get_rs(opcode), rx, ry);
			break;

		default:
			SHARC_LOG("SHARC: compute: unimplemented ALU operation %02X (%08X, %08X)\n", op, sharc.pc, opcode);
			sharc_fatal();
			break;
		}
		break;

	/* Multiplier operations */
	case 1:
		switch (op) {
		case 0x14: sharc.mrf = 0; break;
		case 0x16: sharc.mrb = 0; break;

		case 0x30: sharc_compute_fmul(rn, rx, ry); break;
		case 0x40: sharc_compute_mul_uuin(rn, rx, ry); break;
		case 0x70: sharc_compute_mul_ssin(rn, rx, ry); break;

		case 0xb0: SHARC_REG(rn) = sharc_compute_mrf_plus_mul_ssin(rx, ry); break;
		case 0xb2: SHARC_REG(rn) = sharc_compute_mrb_plus_mul_ssin(rx, ry); break;

		default:
			SHARC_LOG("SHARC: compute: multiplier operation %02X not implemented ! (%08X, %08X)\n", op, sharc.pc, opcode);
			sharc_fatal();
			break;
		}
		break;

	/* Shifter operations */
	case 2:
		sharc.astat &= ~(uint32_t) (SHARC_SZ | SHARC_SV | SHARC_SS);

		switch (op >> 2) {
		case 0x00: { /* LSHIFT Rx BY Ry*/
			int const shift = (int32_t) SHARC_REG(ry);
			if (shift < 0) {
				SHARC_REG(rn) = (shift > -32) ? (SHARC_REG(rx) >> -shift) : 0;
			} else {
				SHARC_REG(rn) = (shift < 32) ? (SHARC_REG(rx) << shift) : 0;
				if (shift > 0) {
					sharc.astat |= SHARC_SV;
				}
			}
			SHARC_SET_FLAG_SZ(SHARC_REG(rn));
			break;
		}

		case 0x02: { /* ROT Rx BY Ry */
			int const shift = (int32_t) SHARC_REG(ry);
			if (shift < 0) {
				SHARC_REG(rn) = sharc_rotr_32(SHARC_REG(rx), (int) (0u - (uint32_t) shift));
			} else {
				SHARC_REG(rn) = sharc_rotl_32(SHARC_REG(rx), shift);
				if (shift > 0) {
					sharc.astat |= SHARC_SV;
				}
			}
			SHARC_SET_FLAG_SZ(SHARC_REG(rn));
			break;
		}

		case 0x08: { /* Rn = Rn OR LSHIFT Rx BY Ry*/
			// (MAME shifts the signed register right here: an arithmetic shift)
			int8_t const shift = (int8_t) SHARC_REG(ry);
			if (shift < 0) {
				SHARC_REG(rn) = SHARC_REG(rn) | ((shift > -32) ? (uint32_t) ((int32_t) SHARC_REG(rx) >> -shift) : 0);
			} else {
				SHARC_REG(rn) = SHARC_REG(rn) | ((shift < 32) ? (SHARC_REG(rx) << shift) : 0);
				if (shift > 0) {
					sharc.astat |= SHARC_SV;
				}
			}
			SHARC_SET_FLAG_SZ(SHARC_REG(rn));
			break;
		}

		case 0x10: { /* FEXT Rx BY Ry */
			int const bit = SHARC_REG(ry) & 0x3f;
			int const len = (SHARC_REG(ry) >> 6) & 0x3f;
			if (len == 0 || bit >= 32) {
				SHARC_REG(rn) = 0;
			} else {
				SHARC_REG(rn) = sharc_bit_signed(SHARC_REG(rx), bit, len < 32 ? len : 32);
			}

			SHARC_SET_FLAG_SZ(SHARC_REG(rn));
			if (bit + len > 32) {
				sharc.astat |= SHARC_SV;
			}
			break;
		}

		case 0x12: { /* FEXT Rx BY Ry (Sign Extended) */
			int const bit = SHARC_REG(ry) & 0x3f;
			int const len = (SHARC_REG(ry) >> 6) & 0x3f;
			if (len == 0 || bit >= 32) {
				SHARC_REG(rn) = 0;
			} else if (bit + len > 32) {
				SHARC_REG(rn) = SHARC_REG(rx) >> bit;
			} else {
				SHARC_REG(rn) = (uint32_t) sharc_sext((uint32_t) ((int32_t) SHARC_REG(rx) >> bit), (unsigned) (len < 32 ? len : 32));
			}

			SHARC_SET_FLAG_SZ(SHARC_REG(rn));
			if (bit + len > 32) {
				sharc.astat |= SHARC_SV;
			}
			break;
		}

		case 0x19: { /* Rn = Rn OR FDEP Rx BY Ry */
			int const bit = SHARC_REG(ry) & 0x3f;
			int const len = (SHARC_REG(ry) >> 6) & 0x3f;

			if (len != 0 && bit < 32) {
				SHARC_REG(rn) |= (SHARC_REG(rx) & sharc_bitmask(len < 32 ? len : 32)) << bit;
			}

			SHARC_SET_FLAG_SZ(SHARC_REG(rn));
			if (bit + len > 32) {
				sharc.astat |= SHARC_SV;
			}
			break;
		}

		case 0x30: { /* BSET Rx BY Ry */
			uint32_t const shift = SHARC_REG(ry);
			SHARC_REG(rn) = SHARC_REG(rx);
			if (shift < 32) {
				SHARC_REG(rn) |= 1u << shift;
			} else {
				sharc.astat |= SHARC_SV;
			}
			SHARC_SET_FLAG_SZ(SHARC_REG(rn));
			break;
		}

		case 0x31: { /* BCLR Rx BY Ry */
			uint32_t const shift = SHARC_REG(ry);
			SHARC_REG(rn) = SHARC_REG(rx);
			if (shift < 32) {
				SHARC_REG(rn) &= ~(1u << shift);
			} else {
				sharc.astat |= SHARC_SV;
			}
			SHARC_SET_FLAG_SZ(SHARC_REG(rn));
			break;
		}

		case 0x33: { /* BTST Rx BY Ry */
			uint32_t const shift = SHARC_REG(ry);
			if (shift < 32) {
				uint32_t const r = SHARC_REG(rx) & (1u << shift);

				SHARC_SET_FLAG_SZ(r);
			} else {
				sharc.astat |= SHARC_SZ | SHARC_SV;
			}
			break;
		}

		default:
			SHARC_LOG("SHARC: compute: shift operation %02X not implemented ! (%08X, %08X)\n", op >> 2, sharc.pc, opcode);
			sharc_fatal();
			break;
		}
		break;

	default:
		SHARC_LOG("SHARC: compute: invalid single-function operation %02X\n", cu);
		sharc_fatal();
		break;
	}
}

static inline void sharc_PUSH_PC(void) {
	if (sharc.pcstkp >= 30) {
		SHARC_LOG("SHARC: PC Stack overflow!\n");
		sharc_fatal();
		return;
	}

	if (sharc.pcstkp > 0) {
		sharc.pcstack[sharc.pcstkp - 1] = sharc.pcstk;
	}

	sharc.pcstkp++;

	sharc.stky &= ~(uint32_t) SHARC_PCEM;
	if (sharc.pcstkp >= 30) {
		sharc.stky |= SHARC_PCFL;
	}
}

static inline uint32_t sharc_POP_PC(void) {
	if (sharc.pcstkp == 0) {
		SHARC_LOG("SHARC: PC Stack underflow!\n");
		sharc_fatal();
		return sharc.pcstk;
	}

	uint32_t const result = sharc.pcstk;

	sharc.pcstkp--;

	if (sharc.pcstkp < 30) {
		sharc.pcstack[sharc.pcstkp] = sharc.pcstk;
		if (sharc.pcstkp > 0) {
			sharc.pcstk = sharc.pcstack[sharc.pcstkp - 1];
		} else {
			sharc.pcstk = 0x00ffffff;
			sharc.stky |= SHARC_PCEM;
		}
		sharc.stky &= ~(uint32_t) SHARC_PCFL;
	}

	return result;
}

static inline uint32_t sharc_TOP_PC(void) {
	return sharc.pcstk;
}

static inline uint32_t sharc_laddr_pack(void) {
	return (sharc.laddr.loop_type << 30) | (sharc.laddr.code << 24) | sharc.laddr.addr;
}

static inline void sharc_laddr_unpack(uint32_t in) {
	sharc.laddr.addr = in & 0xffffff;
	sharc.laddr.code = (in >> 24) & 0x1f;
	sharc.laddr.loop_type = (in >> 30) & 3;
}

static inline void sharc_PUSH_LOOP(void) {
	if (sharc.lstkp >= 6) {
		SHARC_LOG("SHARC: Loop Stack overflow!\n");
		sharc_fatal();
		return;
	}

	if (sharc.lstkp > 0) {
		sharc.lcstack[sharc.lstkp - 1] = sharc.curlcntr;
		sharc.lastack[sharc.lstkp - 1] = sharc_laddr_pack();
	}
	sharc.curlcntr = sharc.lcntr;
	sharc_laddr_unpack(sharc.lastack[sharc.lstkp]);

	sharc.lstkp++;

	if (sharc.lstkp < 6) {
		sharc.lcntr = sharc.lcstack[sharc.lstkp];
	} else {
		sharc.lcntr = 0xffffffff;
	}

	sharc.stky &= ~(uint32_t) SHARC_LSEM;
}

static inline void sharc_POP_LOOP(void) {
	if (sharc.lstkp == 0) {
		SHARC_LOG("SHARC: Loop Stack underflow!\n");
		sharc_fatal();
		return;
	}

	sharc.lstkp--;

	sharc.lcntr = sharc.curlcntr;
	sharc.lastack[sharc.lstkp] = sharc_laddr_pack();

	if (sharc.lstkp > 0) {
		sharc.curlcntr = sharc.lcstack[sharc.lstkp - 1];
		sharc_laddr_unpack(sharc.lastack[sharc.lstkp - 1]);
	} else {
		sharc.curlcntr = 0xffffffff;
		sharc_laddr_unpack(0xffffffff);

		sharc.stky |= SHARC_LSEM;
	}
}

static inline void sharc_PUSH_STATUS_STACK(void) {
	sharc.status_stkp++;
	if (sharc.status_stkp >= 5) {
		// (MAME stops here, one push short of its five entries)
		SHARC_LOG("SHARC: Status stack overflow!\n");
		sharc_fatal();
		sharc.status_stkp--;
		return;
	}

	sharc.status_stack[sharc.status_stkp - 1].mode1 = sharc_GET_UREG(SHARC_REG_MODE1);
	sharc.status_stack[sharc.status_stkp - 1].astat = sharc_GET_UREG(SHARC_REG_ASTAT);

	sharc.stky &= ~(uint32_t) SHARC_SSEM;
}

static inline void sharc_POP_STATUS_STACK(void) {
	if (sharc.status_stkp <= 0) {
		SHARC_LOG("SHARC: Status stack underflow!\n");
		sharc_fatal();
		return;
	}

	sharc.status_stkp--;

	uint32_t const flags_mask = SHARC_FLG0 | SHARC_FLG1 | SHARC_FLG2 | SHARC_FLG3;
	sharc_SET_UREG(SHARC_REG_MODE1, sharc.status_stack[sharc.status_stkp].mode1);
	sharc_SET_UREG(SHARC_REG_ASTAT, (sharc.astat & flags_mask) | (sharc.status_stack[sharc.status_stkp].astat & ~flags_mask));

	if (sharc.status_stkp == 0) {
		sharc.stky |= SHARC_SSEM;
	}
}

static inline int sharc_IF_CONDITION_CODE(int cond) {
	uint32_t const astat = sharc.astat;
	switch (cond) {
	case 0x00: return (astat & SHARC_AZ) != 0;     /* EQ */
	case 0x01: return sharc_COND_LT();             /* LT */
	case 0x02: return sharc_COND_LE();             /* LE */
	case 0x03: return (astat & SHARC_AC) != 0;     /* AC */
	case 0x04: return (astat & SHARC_AV) != 0;     /* AV */
	case 0x05: return (astat & SHARC_MV) != 0;     /* MV */
	case 0x06: return (astat & SHARC_MN) != 0;     /* MS */
	case 0x07: return (astat & SHARC_SV) != 0;     /* SV */
	case 0x08: return (astat & SHARC_SZ) != 0;     /* SZ */
	case 0x09: return sharc.flag[0] != 0;          /* FLAG0 */
	case 0x0a: return sharc.flag[1] != 0;          /* FLAG1 */
	case 0x0b: return sharc.flag[2] != 0;          /* FLAG2 */
	case 0x0c: return sharc.flag[3] != 0;          /* FLAG3 */
	case 0x0d: return (astat & SHARC_BTF) != 0;    /* TF */
	case 0x0e: return 0;                           /* BM */
	case 0x0f: return sharc.curlcntr != 1;         /* NOT LCE */
	case 0x10: return !(astat & SHARC_AZ);         /* NOT EQUAL */
	case 0x11: return !sharc_COND_LT();            /* GE */
	case 0x12: return !sharc_COND_LE();            /* GT */
	case 0x13: return !(astat & SHARC_AC);         /* NOT AC */
	case 0x14: return !(astat & SHARC_AV);         /* NOT AV */
	case 0x15: return !(astat & SHARC_MV);         /* NOT MV */
	case 0x16: return !(astat & SHARC_MN);         /* NOT MS */
	case 0x17: return !(astat & SHARC_SV);         /* NOT SV */
	case 0x18: return !(astat & SHARC_SZ);         /* NOT SZ */
	case 0x19: return sharc.flag[0] == 0;          /* NOT FLAG0 */
	case 0x1a: return sharc.flag[1] == 0;          /* NOT FLAG1 */
	case 0x1b: return sharc.flag[2] == 0;          /* NOT FLAG2 */
	case 0x1c: return sharc.flag[3] == 0;          /* NOT FLAG3 */
	case 0x1d: return !(astat & SHARC_BTF);        /* NOT TF */
	case 0x1e: return 1;                           /* NOT BM */
	case 0x1f: return 1;                           /* TRUE */
	}
	return 1;
}

static inline int sharc_DO_CONDITION_CODE(int cond) {
	switch (cond) {
	case 0x0f: return sharc.curlcntr == 1;  /* LCE */
	case 0x1f: return 0;                    /* FALSE (FOREVER) */
	default: return sharc_IF_CONDITION_CODE(cond);  // (the rest are IF's)
	}
}

/*****************************************************************************/
/* | 001xxxxxx | */

/* compute / dreg <-> DM / dreg <-> PM */
static void sharcop_compute_dreg_dm_dreg_pm(void) {
	uint64_t const opcode = sharc.opcode;
	int const pm_dreg = (opcode >> 23) & 0xf;
	unsigned const pmm = sharc_op_get_pmm(opcode);
	unsigned const pmi = sharc_op_get_pmi(opcode);
	int const dm_dreg = (opcode >> 33) & 0xf;
	unsigned const dmm = sharc_op_get_dmm(opcode);
	unsigned const dmi = sharc_op_get_dmi(opcode);
	int const pmd = (opcode >> 37) & 0x1;
	int const dmd = (opcode >> 44) & 0x1;
	uint32_t const compute = sharc_op_get_compute(opcode);

	/* due to parallelity issues, source DREGs must be saved */
	/* because the compute operation may change them */
	uint32_t const parallel_pm_dreg = SHARC_REG(pm_dreg);
	uint32_t const parallel_dm_dreg = SHARC_REG(dm_dreg);

	if (compute) {
		sharc_COMPUTE(compute);
	}

	if (pmd) {  // dreg -> PM
		sharc_pm_write32(SHARC_PM_REG_I(pmi), parallel_pm_dreg);
		SHARC_PM_REG_I(pmi) += SHARC_PM_REG_M(pmm);
		SHARC_UPDATE_CIRCULAR_BUFFER_PM(pmi);
	} else {  // PM -> dreg
		SHARC_REG(pm_dreg) = sharc_pm_read32(SHARC_PM_REG_I(pmi));
		SHARC_PM_REG_I(pmi) += SHARC_PM_REG_M(pmm);
		SHARC_UPDATE_CIRCULAR_BUFFER_PM(pmi);
	}

	if (dmd) {  // dreg -> DM
		sharc_dm_write32(SHARC_DM_REG_I(dmi), parallel_dm_dreg);
		SHARC_DM_REG_I(dmi) += SHARC_DM_REG_M(dmm);
		SHARC_UPDATE_CIRCULAR_BUFFER_DM(dmi);
	} else {  // DM -> dreg
		SHARC_REG(dm_dreg) = sharc_dm_read32(SHARC_DM_REG_I(dmi));
		SHARC_DM_REG_I(dmi) += SHARC_DM_REG_M(dmm);
		SHARC_UPDATE_CIRCULAR_BUFFER_DM(dmi);
	}
}

/*****************************************************************************/
/* | 00000001x | */

/* compute */
static void sharcop_compute(void) {
	int const cond = (int) sharc_op_get_cond(sharc.opcode);
	uint32_t const compute = sharc_op_get_compute(sharc.opcode);

	if (sharc_IF_CONDITION_CODE(cond) && compute) {
		sharc_COMPUTE(compute);
	}
}

/*****************************************************************************/
/* | 010xxxxxx | */

/* compute / ureg <-> DM|PM, pre-modify */
static void sharcop_compute_ureg_dmpm_premod(void) {
	uint64_t const opcode = sharc.opcode;
	int const i = (opcode >> 41) & 0x7;
	int const m = (opcode >> 38) & 0x7;
	int const cond = (int) sharc_op_get_cond(opcode);
	int const g = (opcode >> 32) & 0x1;
	int const d = (opcode >> 31) & 0x1;
	int const ureg = (opcode >> 23) & 0xff;
	uint32_t const compute = sharc_op_get_compute(opcode);

	if (sharc_IF_CONDITION_CODE(cond)) {
		/* due to parallelity issues, source UREG must be saved */
		/* because the compute operation may change it */
		uint32_t const parallel_ureg = sharc_GET_UREG(ureg);

		if (compute) {
			sharc_COMPUTE(compute);
		}

		if (g) { /* PM */
			if (d) { /* ureg -> PM */
				if (ureg == 0xdb) { /* PX register access is always 48-bit */
					sharc_pm_write48(SHARC_PM_REG_I(i) + SHARC_PM_REG_M(m), sharc.px);
				} else {
					sharc_pm_write32(SHARC_PM_REG_I(i) + SHARC_PM_REG_M(m), parallel_ureg);
				}
			} else { /* PM <- ureg */
				if (ureg == 0xdb) { /* PX register access is always 48-bit */
					sharc.px = sharc_pm_read48(SHARC_PM_REG_I(i) + SHARC_PM_REG_M(m));
				} else {
					sharc_SET_UREG(ureg, sharc_pm_read32(SHARC_PM_REG_I(i) + SHARC_PM_REG_M(m)));
				}
			}
		} else { /* DM */
			if (d) { /* ureg -> DM */
				sharc_dm_write32(SHARC_DM_REG_I(i) + SHARC_DM_REG_M(m), parallel_ureg);
			} else { /* DM <- ureg */
				sharc_SET_UREG(ureg, sharc_dm_read32(SHARC_DM_REG_I(i) + SHARC_DM_REG_M(m)));
			}
		}
	}
}

/* compute / ureg <-> DM|PM, post-modify */
static void sharcop_compute_ureg_dmpm_postmod(void) {
	uint64_t const opcode = sharc.opcode;
	int const i = (opcode >> 41) & 0x7;
	int const m = (opcode >> 38) & 0x7;
	int const cond = (int) sharc_op_get_cond(opcode);
	int const g = (opcode >> 32) & 0x1;
	int const d = (opcode >> 31) & 0x1;
	int const ureg = (opcode >> 23) & 0xff;
	uint32_t const compute = sharc_op_get_compute(opcode);

	if (sharc_IF_CONDITION_CODE(cond)) {
		/* due to parallelity issues, source UREG must be saved */
		/* because the compute operation may change it */
		uint32_t const parallel_ureg = sharc_GET_UREG(ureg);

		if (compute) {
			sharc_COMPUTE(compute);
		}

		if (g) { /* PM */
			if (d) { /* ureg -> PM */
				if (ureg == 0xdb) { /* PX register access is always 48-bit */
					sharc_pm_write48(SHARC_PM_REG_I(i), sharc.px);
				} else {
					sharc_pm_write32(SHARC_PM_REG_I(i), parallel_ureg);
				}
				SHARC_PM_REG_I(i) += SHARC_PM_REG_M(m);
				SHARC_UPDATE_CIRCULAR_BUFFER_PM(i);
			} else { /* PM <- ureg */
				if (ureg == 0xdb) { /* PX register access is always 48-bit */
					sharc.px = sharc_pm_read48(SHARC_PM_REG_I(i));
				} else {
					sharc_SET_UREG(ureg, sharc_pm_read32(SHARC_PM_REG_I(i)));
				}
				SHARC_PM_REG_I(i) += SHARC_PM_REG_M(m);
				SHARC_UPDATE_CIRCULAR_BUFFER_PM(i);
			}
		} else { /* DM */
			if (d) { /* ureg -> DM */
				sharc_dm_write32(SHARC_DM_REG_I(i), parallel_ureg);
				SHARC_DM_REG_I(i) += SHARC_DM_REG_M(m);
				SHARC_UPDATE_CIRCULAR_BUFFER_DM(i);
			} else { /* DM <- ureg */
				sharc_SET_UREG(ureg, sharc_dm_read32(SHARC_DM_REG_I(i)));
				SHARC_DM_REG_I(i) += SHARC_DM_REG_M(m);
				SHARC_UPDATE_CIRCULAR_BUFFER_DM(i);
			}
		}
	}
}

/*****************************************************************************/
/* | 0110xxxxx | */

/* compute / dreg <- DM, immediate modify */
static void sharcop_compute_dm_to_dreg_immmod(void) {
	uint64_t const opcode = sharc.opcode;
	int const cond = (int) sharc_op_get_cond(opcode);
	int const u = (opcode >> 38) & 0x1;
	int const dreg = (opcode >> 23) & 0xf;
	int const i = (opcode >> 41) & 0x7;
	int const mod = sharc_op_get_reladdr(opcode);
	uint32_t const compute = sharc_op_get_compute(opcode);

	if (sharc_IF_CONDITION_CODE(cond)) {
		if (compute) {
			sharc_COMPUTE(compute);
		}

		if (u) { /* post-modify with update */
			SHARC_REG(dreg) = sharc_dm_read32(SHARC_DM_REG_I(i));
			SHARC_DM_REG_I(i) += (uint32_t) mod;
			SHARC_UPDATE_CIRCULAR_BUFFER_DM(i);
		} else { /* pre-modify, no update */
			SHARC_REG(dreg) = sharc_dm_read32(SHARC_DM_REG_I(i) + (uint32_t) mod);
		}
	}
}

/* compute / dreg -> DM, immediate modify */
static void sharcop_compute_dreg_to_dm_immmod(void) {
	uint64_t const opcode = sharc.opcode;
	int const cond = (int) sharc_op_get_cond(opcode);
	int const u = (opcode >> 38) & 0x1;
	int const dreg = (opcode >> 23) & 0xf;
	int const i = (opcode >> 41) & 0x7;
	int const mod = sharc_op_get_reladdr(opcode);
	uint32_t const compute = sharc_op_get_compute(opcode);

	/* due to parallelity issues, source REG must be saved */
	/* because the shift operation may change it */
	uint32_t const parallel_dreg = SHARC_REG(dreg);

	if (sharc_IF_CONDITION_CODE(cond)) {
		if (compute) {
			sharc_COMPUTE(compute);
		}

		if (u) { /* post-modify with update */
			sharc_dm_write32(SHARC_DM_REG_I(i), parallel_dreg);
			SHARC_DM_REG_I(i) += (uint32_t) mod;
			SHARC_UPDATE_CIRCULAR_BUFFER_DM(i);
		} else { /* pre-modify, no update */
			sharc_dm_write32(SHARC_DM_REG_I(i) + (uint32_t) mod, parallel_dreg);
		}
	}
}

/* compute / dreg <- PM, immediate modify */
static void sharcop_compute_pm_to_dreg_immmod(void) {
	uint64_t const opcode = sharc.opcode;
	int const cond = (int) sharc_op_get_cond(opcode);
	int const u = (opcode >> 38) & 0x1;
	int const dreg = (opcode >> 23) & 0xf;
	int const i = (opcode >> 41) & 0x7;
	int const mod = sharc_op_get_reladdr(opcode);
	uint32_t const compute = sharc_op_get_compute(opcode);

	if (sharc_IF_CONDITION_CODE(cond)) {
		if (compute) {
			sharc_COMPUTE(compute);
		}

		if (u) { /* post-modify with update */
			SHARC_REG(dreg) = sharc_pm_read32(SHARC_PM_REG_I(i));
			SHARC_PM_REG_I(i) += (uint32_t) mod;
			SHARC_UPDATE_CIRCULAR_BUFFER_PM(i);
		} else { /* pre-modify, no update */
			SHARC_REG(dreg) = sharc_pm_read32(SHARC_PM_REG_I(i) + (uint32_t) mod);
		}
	}
}

/* compute / dreg -> PM, immediate modify */
static void sharcop_compute_dreg_to_pm_immmod(void) {
	uint64_t const opcode = sharc.opcode;
	int const cond = (int) sharc_op_get_cond(opcode);
	int const u = (opcode >> 38) & 0x1;
	int const dreg = (opcode >> 23) & 0xf;
	int const i = (opcode >> 41) & 0x7;
	int const mod = sharc_op_get_reladdr(opcode);
	uint32_t const compute = sharc_op_get_compute(opcode);

	/* due to parallelity issues, source REG must be saved */
	/* because the compute operation may change it */
	uint32_t const parallel_dreg = SHARC_REG(dreg);

	if (sharc_IF_CONDITION_CODE(cond)) {
		if (compute) {
			sharc_COMPUTE(compute);
		}

		if (u) { /* post-modify with update */
			sharc_pm_write32(SHARC_PM_REG_I(i), parallel_dreg);
			SHARC_PM_REG_I(i) += (uint32_t) mod;
			SHARC_UPDATE_CIRCULAR_BUFFER_PM(i);
		} else { /* pre-modify, no update */
			sharc_pm_write32(SHARC_PM_REG_I(i) + (uint32_t) mod, parallel_dreg);
		}
	}
}

/*****************************************************************************/
/* | 0111xxxxx | */

/* compute / ureg <-> ureg */
static void sharcop_compute_ureg_to_ureg(void) {
	uint64_t const opcode = sharc.opcode;
	int const src_ureg = (int) sharc_op_get_ureg_src(opcode);
	int const dst_ureg = (int) sharc_op_get_ureg_dst(opcode);
	int const cond = (int) sharc_op_get_cond_ureg(opcode);
	uint32_t const compute = sharc_op_get_compute(opcode);

	if (sharc_IF_CONDITION_CODE(cond)) {
		/* due to parallelity issues, source UREG must be saved */
		/* because the compute operation may change it */
		uint32_t const parallel_ureg = sharc_GET_UREG(src_ureg);

		if (compute) {
			sharc_COMPUTE(compute);
		}

		sharc_SET_UREG(dst_ureg, parallel_ureg);
	}
}

/*****************************************************************************/
/* | 1000xxxxx | */

/* immediate shift / dreg <-> DM|PM */
static void sharcop_imm_shift_dreg_dmpm(void) {
	uint64_t const opcode = sharc.opcode;
	int const i = (opcode >> 41) & 0x7;
	int const m = (opcode >> 38) & 0x7;
	int const g = (opcode >> 32) & 0x1;
	int const d = (opcode >> 31) & 0x1;
	int const dreg = (opcode >> 23) & 0xf;
	int const cond = (int) sharc_op_get_cond(opcode);
	int const data = (int) (((opcode >> 8) & 0xff) | ((opcode >> 19) & 0xf00));
	int const shiftop = (opcode >> 16) & 0x3f;
	int const rn = (opcode >> 4) & 0xf;
	int const rx = (opcode & 0xf);

	if (sharc_IF_CONDITION_CODE(cond)) {
		/* due to parallelity issues, source REG must be saved */
		/* because the shift operation may change it */
		uint32_t const parallel_dreg = SHARC_REG(dreg);

		sharc_SHIFT_OPERATION_IMM(shiftop, data, rn, rx);

		if (g) { /* PM */
			if (d) { /* dreg -> PM */
				sharc_pm_write32(SHARC_PM_REG_I(i), parallel_dreg);
				SHARC_PM_REG_I(i) += SHARC_PM_REG_M(m);
				SHARC_UPDATE_CIRCULAR_BUFFER_PM(i);
			} else { /* PM <- dreg */
				SHARC_REG(dreg) = sharc_pm_read32(SHARC_PM_REG_I(i));
				SHARC_PM_REG_I(i) += SHARC_PM_REG_M(m);
				SHARC_UPDATE_CIRCULAR_BUFFER_PM(i);
			}
		} else { /* DM */
			if (d) { /* dreg -> DM */
				sharc_dm_write32(SHARC_DM_REG_I(i), parallel_dreg);
				SHARC_DM_REG_I(i) += SHARC_DM_REG_M(m);
				SHARC_UPDATE_CIRCULAR_BUFFER_DM(i);
			} else { /* DM <- dreg */
				SHARC_REG(dreg) = sharc_dm_read32(SHARC_DM_REG_I(i));
				SHARC_DM_REG_I(i) += SHARC_DM_REG_M(m);
				SHARC_UPDATE_CIRCULAR_BUFFER_DM(i);
			}
		}
	}
}

/*****************************************************************************/
/* | 00000010x | */

/* immediate shift */
static void sharcop_imm_shift(void) {
	uint64_t const opcode = sharc.opcode;
	int const cond = (int) sharc_op_get_cond(opcode);
	int const data = (int) (((opcode >> 8) & 0xff) | ((opcode >> 19) & 0xf00));
	int const shiftop = (opcode >> 16) & 0x3f;
	int const rn = (opcode >> 4) & 0xf;
	int const rx = (opcode & 0xf);

	if (sharc_IF_CONDITION_CODE(cond)) {
		sharc_SHIFT_OPERATION_IMM(shiftop, data, rn, rx);
	}
}

/*****************************************************************************/
/* | 00000100x | */

/* compute / modify */
static void sharcop_compute_modify(void) {
	uint64_t const opcode = sharc.opcode;
	int const cond = (int) sharc_op_get_cond(opcode);
	uint32_t const compute = sharc_op_get_compute(opcode);
	int const g = (opcode >> 38) & 0x1;
	int const m = (opcode >> 27) & 0x7;
	int const i = (opcode >> 30) & 0x7;

	if (sharc_IF_CONDITION_CODE(cond)) {
		if (compute) {
			sharc_COMPUTE(compute);
		}

		if (g) { /* Modify PM */
			SHARC_PM_REG_I(i) += SHARC_PM_REG_M(m);
			SHARC_UPDATE_CIRCULAR_BUFFER_PM(i);
		} else { /* Modify DM */
			SHARC_DM_REG_I(i) += SHARC_DM_REG_M(m);
			SHARC_UPDATE_CIRCULAR_BUFFER_DM(i);
		}
	}
}

/*****************************************************************************/
/* | 00000110x | */

/* direct call to absolute address */
static void sharcop_direct_call(void) {
	uint64_t const opcode = sharc.opcode;
	unsigned const j = sharc_op_get_jump_j(opcode);
	int const cond = (int) sharc_op_get_cond(opcode);
	uint32_t const address = opcode & 0xffffff;

	if (sharc_IF_CONDITION_CODE(cond)) {
		sharc_PUSH_PC();
		if (j) {
			//sharc.pcstk = sharc.pc + 3;  /* 1 instruction + 2 delayed instructions */
			sharc.pcstk = sharc.nfaddr;    /* 1 instruction + 2 delayed instructions */
			sharc_CHANGE_PC_DELAYED(address);
		} else {
			//sharc.pcstk = sharc.pc + 1;
			sharc.pcstk = sharc.daddr;
			sharc_CHANGE_PC(address);
		}
	}
}

// Clear Interrupt (the CI bit of a jump)
static inline void sharc_clear_interrupt(void) {
	// TODO: timer and VIRPT interrupts also push the status stack
	if (sharc.active_irq_num >= 6 && sharc.active_irq_num <= 8) {
		sharc_POP_STATUS_STACK();
	}

	sharc.interrupt_active = 0;
	sharc.irptl &= ~(1u << sharc.active_irq_num);
}

/* direct jump to absolute address */
static void sharcop_direct_jump(void) {
	uint64_t const opcode = sharc.opcode;
	unsigned const la = sharc_op_get_jump_la(opcode);
	unsigned const ci = sharc_op_get_jump_ci(opcode);
	unsigned const j = sharc_op_get_jump_j(opcode);
	int const cond = (int) sharc_op_get_cond(opcode);
	uint32_t const address = opcode & 0xffffff;

	if (sharc_IF_CONDITION_CODE(cond)) {
		// Clear Interrupt
		if (ci) {
			sharc_clear_interrupt();
		}

		if (la) {
			sharc_POP_PC();
			sharc_POP_LOOP();
		}

		if (j) {
			sharc_CHANGE_PC_DELAYED(address);
		} else {
			sharc_CHANGE_PC(address);
		}
	}
}

/*****************************************************************************/
/* | 00000111x | */

/* direct call to relative address */
static void sharcop_relative_call(void) {
	uint64_t const opcode = sharc.opcode;
	unsigned const j = sharc_op_get_jump_j(opcode);
	int const cond = (int) sharc_op_get_cond(opcode);
	uint32_t const address = opcode & 0xffffff;

	if (sharc_IF_CONDITION_CODE(cond)) {
		sharc_PUSH_PC();
		if (j) {
			sharc.pcstk = sharc.pc + 3; /* 1 instruction + 2 delayed instructions */
			sharc_CHANGE_PC_DELAYED(sharc.pc + (uint32_t) sharc_sext(address, 24));
		} else {
			sharc.pcstk = sharc.pc + 1;
			sharc_CHANGE_PC(sharc.pc + (uint32_t) sharc_sext(address, 24));
		}
	}
}

/* direct jump to relative address */
static void sharcop_relative_jump(void) {
	uint64_t const opcode = sharc.opcode;
	unsigned const la = sharc_op_get_jump_la(opcode);
	unsigned const ci = sharc_op_get_jump_ci(opcode);
	unsigned const j = sharc_op_get_jump_j(opcode);
	int const cond = (int) sharc_op_get_cond(opcode);
	uint32_t const address = opcode & 0xffffff;

	if (sharc_IF_CONDITION_CODE(cond)) {
		// Clear Interrupt
		if (ci) {
			sharc_clear_interrupt();
		}

		if (la) {
			sharc_POP_PC();
			sharc_POP_LOOP();
		}

		if (j) {
			sharc_CHANGE_PC_DELAYED(sharc.pc + (uint32_t) sharc_sext(address, 24));
		} else {
			sharc_CHANGE_PC(sharc.pc + (uint32_t) sharc_sext(address, 24));
		}
	}
}

/*****************************************************************************/
/* | 00001000x | */

/* indirect jump */
static void sharcop_indirect_jump(void) {
	uint64_t const opcode = sharc.opcode;
	unsigned const la = sharc_op_get_jump_la(opcode);
	unsigned const ci = sharc_op_get_jump_ci(opcode);
	unsigned const j = sharc_op_get_jump_j(opcode);
	unsigned const e = sharc_op_get_jump_e(opcode);
	unsigned const pmi = sharc_op_get_pmi(opcode);
	unsigned const pmm = sharc_op_get_pmm(opcode);
	int const cond = (int) sharc_op_get_cond(opcode);
	uint32_t const compute = sharc_op_get_compute(opcode);

	// Clear Interrupt
	if (ci) {
		sharc_clear_interrupt();
	}

	if (e) { /* IF...ELSE */
		if (sharc_IF_CONDITION_CODE(cond)) {
			if (la) {
				sharc_POP_PC();
				sharc_POP_LOOP();
			}

			if (j) {
				sharc_CHANGE_PC_DELAYED(SHARC_PM_REG_I(pmi) + SHARC_PM_REG_M(pmm));
			} else {
				sharc_CHANGE_PC(SHARC_PM_REG_I(pmi) + SHARC_PM_REG_M(pmm));
			}
		} else {
			if (compute) {
				sharc_COMPUTE(compute);
			}
		}
	} else { /* IF */
		if (sharc_IF_CONDITION_CODE(cond)) {
			if (compute) {
				sharc_COMPUTE(compute);
			}

			if (la) {
				sharc_POP_PC();
				sharc_POP_LOOP();
			}

			if (j) {
				sharc_CHANGE_PC_DELAYED(SHARC_PM_REG_I(pmi) + SHARC_PM_REG_M(pmm));
			} else {
				sharc_CHANGE_PC(SHARC_PM_REG_I(pmi) + SHARC_PM_REG_M(pmm));
			}
		}
	}
}

/* indirect call */
static void sharcop_indirect_call(void) {
	uint64_t const opcode = sharc.opcode;
	unsigned const j = sharc_op_get_jump_j(opcode);
	unsigned const e = sharc_op_get_jump_e(opcode);
	unsigned const pmi = sharc_op_get_pmi(opcode);
	unsigned const pmm = sharc_op_get_pmm(opcode);
	int const cond = (int) sharc_op_get_cond(opcode);
	uint32_t const compute = sharc_op_get_compute(opcode);

	if (e) { /* IF...ELSE */
		if (sharc_IF_CONDITION_CODE(cond)) {
			sharc_PUSH_PC();
			if (j) {
				//sharc.pcstk = sharc.pc + 3;  /* 1 instruction + 2 delayed instructions */
				sharc.pcstk = sharc.nfaddr;    /* 1 instruction + 2 delayed instructions */
				sharc_CHANGE_PC_DELAYED(SHARC_PM_REG_I(pmi) + SHARC_PM_REG_M(pmm));
			} else {
				//sharc.pcstk = sharc.pc + 1;
				sharc.pcstk = sharc.daddr;
				sharc_CHANGE_PC(SHARC_PM_REG_I(pmi) + SHARC_PM_REG_M(pmm));
			}
		} else {
			if (compute) {
				sharc_COMPUTE(compute);
			}
		}
	} else { /* IF */
		if (sharc_IF_CONDITION_CODE(cond)) {
			if (compute) {
				sharc_COMPUTE(compute);
			}

			sharc_PUSH_PC();
			if (j) {
				//sharc.pcstk = sharc.pc + 3;  /* 1 instruction + 2 delayed instructions */
				sharc.pcstk = sharc.nfaddr;    /* 1 instruction + 2 delayed instructions */
				sharc_CHANGE_PC_DELAYED(SHARC_PM_REG_I(pmi) + SHARC_PM_REG_M(pmm));
			} else {
				//sharc.pcstk = sharc.pc + 1;
				sharc.pcstk = sharc.daddr;
				sharc_CHANGE_PC(SHARC_PM_REG_I(pmi) + SHARC_PM_REG_M(pmm));
			}
		}
	}
}

/*****************************************************************************/
/* | 00001001x | */

/* indirect jump to relative address */
static void sharcop_relative_jump_compute(void) {
	uint64_t const opcode = sharc.opcode;
	unsigned const la = sharc_op_get_jump_la(opcode);
	unsigned const ci = sharc_op_get_jump_ci(opcode);
	unsigned const j = sharc_op_get_jump_j(opcode);
	unsigned const e = sharc_op_get_jump_e(opcode);
	int const cond = (int) sharc_op_get_cond(opcode);
	uint32_t const compute = sharc_op_get_compute(opcode);
	uint32_t const reladdr = (uint32_t) sharc_op_get_reladdr(opcode);

	// Clear Interrupt
	if (ci) {
		sharc_clear_interrupt();
	}

	if (e) { /* IF...ELSE */
		if (sharc_IF_CONDITION_CODE(cond)) {
			if (la) {
				sharc_POP_PC();
				sharc_POP_LOOP();
			}

			if (j) {
				sharc_CHANGE_PC_DELAYED(sharc.pc + reladdr);
			} else {
				sharc_CHANGE_PC(sharc.pc + reladdr);
			}
		} else {
			if (compute) {
				sharc_COMPUTE(compute);
			}
		}
	} else { /* IF */
		if (sharc_IF_CONDITION_CODE(cond)) {
			if (compute) {
				sharc_COMPUTE(compute);
			}

			if (la) {
				sharc_POP_PC();
				sharc_POP_LOOP();
			}

			if (j) {
				sharc_CHANGE_PC_DELAYED(sharc.pc + reladdr);
			} else {
				sharc_CHANGE_PC(sharc.pc + reladdr);
			}
		}
	}
}

/* indirect call to relative address */
static void sharcop_relative_call_compute(void) {
	uint64_t const opcode = sharc.opcode;
	unsigned const j = sharc_op_get_jump_j(opcode);
	unsigned const e = sharc_op_get_jump_e(opcode);
	int const cond = (int) sharc_op_get_cond(opcode);
	uint32_t const compute = sharc_op_get_compute(opcode);
	uint32_t const reladdr = (uint32_t) sharc_op_get_reladdr(opcode);

	if (e) { /* IF...ELSE */
		if (sharc_IF_CONDITION_CODE(cond)) {
			sharc_PUSH_PC();
			if (j) {
				//sharc.pcstk = sharc.pc + 3;  /* 1 instruction + 2 delayed instructions */
				sharc.pcstk = sharc.nfaddr;    /* 1 instruction + 2 delayed instructions */
				sharc_CHANGE_PC_DELAYED(sharc.pc + reladdr);
			} else {
				//sharc.pcstk = sharc.pc + 1;
				sharc.pcstk = sharc.daddr;
				sharc_CHANGE_PC(sharc.pc + reladdr);
			}
		} else {
			if (compute) {
				sharc_COMPUTE(compute);
			}
		}
	} else { /* IF */
		if (sharc_IF_CONDITION_CODE(cond)) {
			if (compute) {
				sharc_COMPUTE(compute);
			}

			sharc_PUSH_PC();
			if (j) {
				//sharc.pcstk = sharc.pc + 3;  /* 1 instruction + 2 delayed instructions */
				sharc.pcstk = sharc.nfaddr;    /* 1 instruction + 2 delayed instructions */
				sharc_CHANGE_PC_DELAYED(sharc.pc + reladdr);
			} else {
				//sharc.pcstk = sharc.pc + 1;
				sharc.pcstk = sharc.daddr;
				sharc_CHANGE_PC(sharc.pc + reladdr);
			}
		}
	}
}

/*****************************************************************************/
/* | 110xxxxxx | */

/* indirect jump / compute / dreg <-> DM */
static void sharcop_indirect_jump_compute_dreg_dm(void) {
	uint64_t const opcode = sharc.opcode;
	int const d = (opcode >> 44) & 0x1;
	unsigned const dmi = sharc_op_get_dmi(opcode);
	unsigned const dmm = sharc_op_get_dmm(opcode);
	unsigned const pmi = sharc_op_get_pmi(opcode);
	unsigned const pmm = sharc_op_get_pmm(opcode);
	int const cond = (int) sharc_op_get_cond(opcode);
	int const dreg = (opcode >> 23) & 0xf;

	if (sharc_IF_CONDITION_CODE(cond)) {
		sharc_CHANGE_PC(SHARC_PM_REG_I(pmi) + SHARC_PM_REG_M(pmm));
	} else {
		uint32_t const compute = sharc_op_get_compute(opcode);
		/* due to parallelity issues, source REG must be saved */
		/* because the compute operation may change it */
		uint32_t const parallel_dreg = SHARC_REG(dreg);

		if (compute) {
			sharc_COMPUTE(compute);
		}

		if (d) { /* dreg -> DM */
			sharc_dm_write32(SHARC_DM_REG_I(dmi), parallel_dreg);
			SHARC_DM_REG_I(dmi) += SHARC_DM_REG_M(dmm);
			SHARC_UPDATE_CIRCULAR_BUFFER_DM(dmi);
		} else { /* DM <- dreg */
			SHARC_REG(dreg) = sharc_dm_read32(SHARC_DM_REG_I(dmi));
			SHARC_DM_REG_I(dmi) += SHARC_DM_REG_M(dmm);
			SHARC_UPDATE_CIRCULAR_BUFFER_DM(dmi);
		}
	}
}

/*****************************************************************************/
/* | 111xxxxxx | */

/* relative jump / compute / dreg <-> DM */
static void sharcop_relative_jump_compute_dreg_dm(void) {
	uint64_t const opcode = sharc.opcode;
	int const d = (opcode >> 44) & 0x1;
	unsigned const dmi = sharc_op_get_dmi(opcode);
	unsigned const dmm = sharc_op_get_dmm(opcode);
	int const cond = (int) sharc_op_get_cond(opcode);
	int const dreg = (opcode >> 23) & 0xf;

	if (sharc_IF_CONDITION_CODE(cond)) {
		sharc_CHANGE_PC(sharc.pc + (uint32_t) sharc_op_get_reladdr(opcode));
	} else {
		uint32_t const compute = sharc_op_get_compute(opcode);
		/* due to parallelity issues, source REG must be saved */
		/* because the compute operation may change it */
		uint32_t const parallel_dreg = SHARC_REG(dreg);

		if (compute) {
			sharc_COMPUTE(compute);
		}

		if (d) { /* dreg -> DM */
			sharc_dm_write32(SHARC_DM_REG_I(dmi), parallel_dreg);
			SHARC_DM_REG_I(dmi) += SHARC_DM_REG_M(dmm);
			SHARC_UPDATE_CIRCULAR_BUFFER_DM(dmi);
		} else { /* DM <- dreg */
			SHARC_REG(dreg) = sharc_dm_read32(SHARC_DM_REG_I(dmi));
			SHARC_DM_REG_I(dmi) += SHARC_DM_REG_M(dmm);
			SHARC_UPDATE_CIRCULAR_BUFFER_DM(dmi);
		}
	}
}

/*****************************************************************************/
/* | 00001010x | */

/* return from subroutine / compute */
static void sharcop_rts(void) {
	uint64_t const opcode = sharc.opcode;
	int const cond = (int) sharc_op_get_cond(opcode);
	unsigned const j = sharc_op_get_jump_j(opcode);
	unsigned const e = sharc_op_get_jump_e(opcode);
	//int const lr = (opcode >> 24) & 0x1;
	uint32_t const compute = sharc_op_get_compute(opcode);

	//if (lr)
	//  throw emu_fatalerror("%s: rts: loop reentry not implemented!", tag());

	if (e) { /* IF...ELSE */
		if (sharc_IF_CONDITION_CODE(cond)) {
			if (j) {
				sharc_CHANGE_PC_DELAYED(sharc_POP_PC());
			} else {
				sharc_CHANGE_PC(sharc_POP_PC());
			}
		} else {
			if (compute) {
				sharc_COMPUTE(compute);
			}
		}
	} else { /* IF */
		if (sharc_IF_CONDITION_CODE(cond)) {
			if (compute) {
				sharc_COMPUTE(compute);
			}

			if (j) {
				sharc_CHANGE_PC_DELAYED(sharc_POP_PC());
			} else {
				sharc_CHANGE_PC(sharc_POP_PC());
			}
		}
	}
}

/*****************************************************************************/
/* | 00001011x | */

/* return from interrupt / compute */
static void sharcop_rti(void) {
	uint64_t const opcode = sharc.opcode;
	int const cond = (int) sharc_op_get_cond(opcode);
	unsigned const j = sharc_op_get_jump_j(opcode);
	unsigned const e = sharc_op_get_jump_e(opcode);
	uint32_t const compute = sharc_op_get_compute(opcode);

	sharc.irptl &= ~(1u << sharc.active_irq_num);

	if (e) { /* IF...ELSE */
		if (sharc_IF_CONDITION_CODE(cond)) {
			if (j) {
				sharc_CHANGE_PC_DELAYED(sharc_POP_PC());
			} else {
				sharc_CHANGE_PC(sharc_POP_PC());
			}
		} else {
			if (compute) {
				sharc_COMPUTE(compute);
			}
		}
	} else { /* IF */
		if (sharc_IF_CONDITION_CODE(cond)) {
			if (compute) {
				sharc_COMPUTE(compute);
			}

			if (j) {
				sharc_CHANGE_PC_DELAYED(sharc_POP_PC());
			} else {
				sharc_CHANGE_PC(sharc_POP_PC());
			}
		}
	}

	// TODO: timer and VIRPT interrupts also push the status stack
	if (sharc.active_irq_num >= 6 && sharc.active_irq_num <= 8) {
		sharc_POP_STATUS_STACK();
	}

	sharc.interrupt_active = 0;
	sharc_check_interrupts();
}

/*****************************************************************************/
/* | 00001100x | */

// The type of a counter loop from its length.
static inline uint32_t sharc_counter_loop_type(int offset) {
	int const distance = abs(offset);
	if (distance == 1) {
		return 1;
	} else if (distance == 2) {
		return 2;
	}
	return 3;
}

/* do until counter expired, LCNTR immediate */
static void sharcop_do_until_counter_imm(void) {
	uint16_t const data = (uint16_t) (sharc.opcode >> 24);
	int const offset = sharc_sext((uint32_t) (sharc.opcode & 0xffffff), 24);
	uint32_t const address = sharc.pc + (uint32_t) offset;
	int const cond = 0xf; /* until LCE (loop counter expired */
	uint32_t const type = sharc_counter_loop_type(offset);

	sharc.lcntr = data;
	sharc_PUSH_PC();
	sharc_PUSH_LOOP();
	sharc.pcstk = sharc.pc + 1;
	sharc.laddr.addr = address;
	sharc.laddr.code = cond;
	sharc.laddr.loop_type = type;
}

/*****************************************************************************/
/* | 00001101x | */

/* do until counter expired, LCNTR from UREG */
static void sharcop_do_until_counter_ureg(void) {
	int const ureg = (sharc.opcode >> 32) & 0xff;
	int const offset = sharc_sext((uint32_t) (sharc.opcode & 0xffffff), 24);
	uint32_t const address = sharc.pc + (uint32_t) offset;
	int const cond = 0xf; /* until LCE (loop counter expired */
	uint32_t const type = sharc_counter_loop_type(offset);

	sharc.lcntr = sharc_GET_UREG(ureg);
	sharc_PUSH_PC();
	sharc_PUSH_LOOP();
	sharc.pcstk = sharc.pc + 1;
	sharc.laddr.addr = address;
	sharc.laddr.code = cond;
	sharc.laddr.loop_type = type;
}

/*****************************************************************************/
/* | 00001110x | */

/* do until */
static void sharcop_do_until(void) {
	int const cond = (int) sharc_op_get_cond(sharc.opcode);
	int const offset = sharc_sext((uint32_t) (sharc.opcode & 0xffffff), 24);
	uint32_t const address = sharc.pc + (uint32_t) offset;

	sharc_PUSH_PC();
	sharc_PUSH_LOOP();
	sharc.pcstk = sharc.pc + 1;
	sharc.laddr.addr = address;
	sharc.laddr.code = (uint32_t) cond;
	sharc.laddr.loop_type = 0;
}

/*****************************************************************************/
/* | 000100 | G | D | */

/* ureg <- DM (direct addressing) */
static void sharcop_dm_to_ureg_direct(void) {
	int const ureg = (sharc.opcode >> 32) & 0xff;
	uint32_t const address = (uint32_t) sharc.opcode;

	sharc_SET_UREG(ureg, sharc_dm_read32(address));
}

/* ureg -> DM (direct addressing) */
static void sharcop_ureg_to_dm_direct(void) {
	int const ureg = (sharc.opcode >> 32) & 0xff;
	uint32_t const address = (uint32_t) sharc.opcode;

	sharc_dm_write32(address, sharc_GET_UREG(ureg));
}

/* ureg <- PM (direct addressing) */
static void sharcop_pm_to_ureg_direct(void) {
	int const ureg = (sharc.opcode >> 32) & 0xff;
	uint32_t const address = (uint32_t) sharc.opcode;

	if (ureg == 0xdb) {  // PX is 48-bit
		sharc.px = sharc_pm_read48(address);
	} else {
		sharc_SET_UREG(ureg, sharc_pm_read32(address));
	}
}

/* ureg -> PM (direct addressing) */
static void sharcop_ureg_to_pm_direct(void) {
	int const ureg = (sharc.opcode >> 32) & 0xff;
	uint32_t const address = (uint32_t) sharc.opcode;

	if (ureg == 0xdb) {  // PX is 48-bit
		sharc_pm_write48(address, sharc.px);
	} else {
		sharc_pm_write32(address, sharc_GET_UREG(ureg));
	}
}

/*****************************************************************************/
/* | 101 | G | III | D | */

/* ureg <- DM (indirect addressing) */
static void sharcop_dm_to_ureg_indirect(void) {
	int const ureg = (sharc.opcode >> 32) & 0xff;
	uint32_t const offset = (uint32_t) sharc.opcode;
	int const i = (sharc.opcode >> 41) & 0x7;

	sharc_SET_UREG(ureg, sharc_dm_read32(SHARC_DM_REG_I(i) + offset));
}

/* ureg -> DM (indirect addressing) */
static void sharcop_ureg_to_dm_indirect(void) {
	int const ureg = (sharc.opcode >> 32) & 0xff;
	uint32_t const offset = (uint32_t) sharc.opcode;
	int const i = (sharc.opcode >> 41) & 0x7;

	sharc_dm_write32(SHARC_DM_REG_I(i) + offset, sharc_GET_UREG(ureg));
}

/* ureg <- PM (indirect addressing) */
static void sharcop_pm_to_ureg_indirect(void) {
	int const ureg = (sharc.opcode >> 32) & 0xff;
	uint32_t const offset = sharc.opcode & 0xffffff;
	int const i = (sharc.opcode >> 41) & 0x7;

	if (ureg == 0xdb) { /* PX is 48-bit */
		sharc.px = sharc_pm_read48(SHARC_PM_REG_I(i) + offset);
	} else {
		sharc_SET_UREG(ureg, sharc_pm_read32(SHARC_PM_REG_I(i) + offset));
	}
}

/* ureg -> PM (indirect addressing) */
static void sharcop_ureg_to_pm_indirect(void) {
	int const ureg = (sharc.opcode >> 32) & 0xff;
	uint32_t const offset = (uint32_t) sharc.opcode;
	int const i = (sharc.opcode >> 41) & 0x7;

	if (ureg == 0xdb) { /* PX is 48-bit */
		sharc_pm_write48(SHARC_PM_REG_I(i) + offset, sharc.px);
	} else {
		sharc_pm_write32(SHARC_PM_REG_I(i) + offset, sharc_GET_UREG(ureg));
	}
}

/*****************************************************************************/
/* | 1001xxxxx | */

/* immediate data -> DM|PM */
static void sharcop_imm_to_dmpm(void) {
	int const i = (sharc.opcode >> 41) & 0x7;
	int const m = (sharc.opcode >> 38) & 0x7;
	int const g = (sharc.opcode >> 37) & 0x1;
	uint32_t const data = (uint32_t) sharc.opcode;

	if (g) {
		/* program memory (PM) */
		sharc_pm_write32(SHARC_PM_REG_I(i), data);
		SHARC_PM_REG_I(i) += SHARC_PM_REG_M(m);
		SHARC_UPDATE_CIRCULAR_BUFFER_PM(i);
	} else {
		/* data memory (DM) */
		sharc_dm_write32(SHARC_DM_REG_I(i), data);
		SHARC_DM_REG_I(i) += SHARC_DM_REG_M(m);
		SHARC_UPDATE_CIRCULAR_BUFFER_DM(i);
	}
}

/*****************************************************************************/
/* | 00001111x | */

/* immediate data -> ureg */
static void sharcop_imm_to_ureg(void) {
	int const ureg = (sharc.opcode >> 32) & 0xff;
	uint32_t const data = (uint32_t) sharc.opcode;

	sharc_SET_UREG(ureg, data);
}

/*****************************************************************************/
/* | 00010100x | */

/* system register bit manipulation */
static void sharcop_sysreg_bitop(void) {
	int const bop = (sharc.opcode >> 37) & 0x7;
	int const sreg = (sharc.opcode >> 32) & 0xf;
	uint32_t const data = (uint32_t) sharc.opcode;

	uint32_t src = sharc_GET_UREG(0x70 | sreg);

	switch (bop) {
	case 0: /* SET */
		src |= data;
		break;
	case 1: /* CLEAR */
		src &= ~data;
		break;
	case 2: /* TOGGLE */
		src ^= data;
		break;
	case 4: /* TEST */
		if ((src & data) == data) {
			sharc.astat |= SHARC_BTF;
		} else {
			sharc.astat &= ~(uint32_t) SHARC_BTF;
		}
		break;
	case 5: /* XOR */
		if (src == data) {
			sharc.astat |= SHARC_BTF;
		} else {
			sharc.astat &= ~(uint32_t) SHARC_BTF;
		}
		break;
	default:
		SHARC_LOG("SHARC: sysreg_bitop: invalid bitop %d\n", bop);
		sharc_fatal();
		return;
	}

	sharc_SET_UREG(0x70 | sreg, src);
}

/*****************************************************************************/
/* | 000101100 | */

/* I register modify */
static void sharcop_modify(void) {
	int const g = (sharc.opcode >> 38) & 0x1;
	int const i = (sharc.opcode >> 32) & 0x7;
	uint32_t const data = (uint32_t) sharc.opcode;

	if (g) {  // PM
		SHARC_PM_REG_I(i) += data;
		SHARC_UPDATE_CIRCULAR_BUFFER_PM(i);
	} else {  // DM
		SHARC_DM_REG_I(i) += data;
		SHARC_UPDATE_CIRCULAR_BUFFER_DM(i);
	}
}

/*****************************************************************************/
/* | 000101101 | */

/* I register bit-reverse */
static void sharcop_bit_reverse(void) {
	SHARC_LOG("SHARC: sharcop_bit_reverse unimplemented\n");
	sharc_fatal();
}

/*****************************************************************************/
/* | 00010111x | */

/* push/pop stacks / flush cache */
static void sharcop_push_pop_stacks(void) {
	if (sharc.opcode & 0x008000000000u) {
		sharc_PUSH_LOOP();
	}
	if (sharc.opcode & 0x004000000000u) {
		sharc_POP_LOOP();
	}
	if (sharc.opcode & 0x002000000000u) {
		sharc_PUSH_STATUS_STACK();
	}
	if (sharc.opcode & 0x001000000000u) {
		sharc_POP_STATUS_STACK();
	}
	if (sharc.opcode & 0x000800000000u) {
		// TODO: what should the top-of-stack value be after this?
		sharc_PUSH_PC();
	}
	if (sharc.opcode & 0x000400000000u) {
		sharc_POP_PC();
	}
}

/*****************************************************************************/
/* | 000000000 | */

static void sharcop_nop(void) {
}

/*****************************************************************************/
/* | 000000001 | */

static void sharcop_idle(void) {
	//sharc_CHANGE_PC(sharc.pc);

	sharc.daddr = sharc.pc;
	sharc.faddr = sharc.pc + 1;
	sharc.nfaddr = sharc.pc + 2;

	sharc.idle = 1;
}

/*****************************************************************************/

static void sharcop_unimplemented(void) {
	SHARC_LOG("SHARC: Unimplemented opcode %012llX at %08X\n", (unsigned long long) sharc.opcode, sharc.pc);
	sharc_fatal();
}

/*****************************************************************************/
// sharcops_table.cpp: the 9 bits at the opcode's top (47-39) pick its handler, the first in this
// table whose mask matches (MAME's build_opcode_table).

typedef void (*sharc_opcode_func)(void);

static const struct {
	uint16_t op_mask;
	uint16_t op_bits;
	sharc_opcode_func handler;
} sharc_opcode_table[] = {
	{ 0xe000, 0x2000, sharcop_compute_dreg_dm_dreg_pm },        //  |0 0 1|
	{ 0xff00, 0x0100, sharcop_compute },                        //  |0 0 0|0 0 0 0 1|
	{ 0xf000, 0x4000, sharcop_compute_ureg_dmpm_premod },       //  |0 1 0|0|
	{ 0xf000, 0x5000, sharcop_compute_ureg_dmpm_postmod },      //  |0 1 0|1|
	{ 0xf180, 0x6000, sharcop_compute_dm_to_dreg_immmod },      //  |0 1 1|0|x x x|0|0|
	{ 0xf180, 0x6080, sharcop_compute_dreg_to_dm_immmod },      //  |0 1 1|0|x x x|0|1|
	{ 0xf180, 0x6100, sharcop_compute_pm_to_dreg_immmod },      //  |0 1 1|0|x x x|1|0|
	{ 0xf180, 0x6180, sharcop_compute_dreg_to_pm_immmod },      //  |0 1 1|0|x x x|1|1|
	{ 0xf000, 0x7000, sharcop_compute_ureg_to_ureg },           //  |0 1 1|1|
	{ 0xf000, 0x8000, sharcop_imm_shift_dreg_dmpm },            //  |1 0 0|0|
	{ 0xff00, 0x0200, sharcop_imm_shift },                      //  |0 0 0|0 0 0 1 0|
	{ 0xff00, 0x0400, sharcop_compute_modify },                 //  |0 0 0|0 0 1 0 0|
	{ 0xff80, 0x0600, sharcop_direct_jump },                    //  |0 0 0|0 0 1 1 0|0|
	{ 0xff80, 0x0680, sharcop_direct_call },                    //  |0 0 0|0 0 1 1 0|1|
	{ 0xff80, 0x0700, sharcop_relative_jump },                  //  |0 0 0|0 0 1 1 1|0|
	{ 0xff80, 0x0780, sharcop_relative_call },                  //  |0 0 0|0 0 1 1 1|1|
	{ 0xff80, 0x0800, sharcop_indirect_jump },                  //  |0 0 0|0 1 0 0 0|0|
	{ 0xff80, 0x0880, sharcop_indirect_call },                  //  |0 0 0|0 1 0 0 0|1|
	{ 0xff80, 0x0900, sharcop_relative_jump_compute },          //  |0 0 0|0 1 0 0 1|0|
	{ 0xff80, 0x0980, sharcop_relative_call_compute },          //  |0 0 0|0 1 0 0 1|1|
	{ 0xe000, 0xc000, sharcop_indirect_jump_compute_dreg_dm },  //  |1 1 0|
	{ 0xe000, 0xe000, sharcop_relative_jump_compute_dreg_dm },  //  |1 1 1|
	{ 0xff00, 0x0a00, sharcop_rts },                            //  |0 0 0|0 1 0 1 0|
	{ 0xff00, 0x0b00, sharcop_rti },                            //  |0 0 0|0 1 0 1 1|
	{ 0xff00, 0x0c00, sharcop_do_until_counter_imm },           //  |0 0 0|0 1 1 0 0|
	{ 0xff00, 0x0d00, sharcop_do_until_counter_ureg },          //  |0 0 0|0 1 1 0 1|
	{ 0xff00, 0x0e00, sharcop_do_until },                       //  |0 0 0|0 1 1 1 0|
	{ 0xff00, 0x1000, sharcop_dm_to_ureg_direct },              //  |0 0 0|1 0 0|0|0|
	{ 0xff00, 0x1100, sharcop_ureg_to_dm_direct },              //  |0 0 0|1 0 0|0|1|
	{ 0xff00, 0x1200, sharcop_pm_to_ureg_direct },              //  |0 0 0|1 0 0|1|0|
	{ 0xff00, 0x1300, sharcop_ureg_to_pm_direct },              //  |0 0 0|1 0 0|1|1|
	{ 0xf100, 0xa000, sharcop_dm_to_ureg_indirect },            //  |1 0 1|0|x x x|0|
	{ 0xf100, 0xa100, sharcop_ureg_to_dm_indirect },            //  |1 0 1|0|x x x|1|
	{ 0xf100, 0xb000, sharcop_pm_to_ureg_indirect },            //  |1 0 1|1|x x x|0|
	{ 0xf100, 0xb100, sharcop_ureg_to_pm_indirect },            //  |1 0 1|1|x x x|1|
	{ 0xf000, 0x9000, sharcop_imm_to_dmpm },                    //  |1 0 0|1|
	{ 0xff00, 0x0f00, sharcop_imm_to_ureg },                    //  |0 0 0|0 1 1 1 1|
	{ 0xff00, 0x1400, sharcop_sysreg_bitop },                   //  |0 0 0|1 0 1 0 0|
	{ 0xff80, 0x1600, sharcop_modify },                         //  |0 0 0|1 0 1 1 0|0|
	{ 0xff80, 0x1680, sharcop_bit_reverse },                    //  |0 0 0|1 0 1 1 0|1|
	{ 0xff00, 0x1700, sharcop_push_pop_stacks },                //  |0 0 0|1 0 1 1 1|
	{ 0xff80, 0x0000, sharcop_nop },                            //  |0 0 0|0 0 0 0 0|0|
	{ 0xff80, 0x0080, sharcop_idle },                           //  |0 0 0|0 0 0 0 0|1|
};

// MAME's m_sharc_op: built once (not part of the state).
static sharc_opcode_func sharc_op_table[512];

static void sharc_build_opcode_table(void) {
	if (sharc_op_table[0]) {
		return;
	}
	for (unsigned i = 0; i < 512; i++) {
		uint16_t const op = (uint16_t) (i << 7);
		sharc_op_table[i] = sharcop_unimplemented;
		for (size_t j = 0; j < sizeof(sharc_opcode_table) / sizeof(sharc_opcode_table[0]); j++) {
			if ((sharc_opcode_table[j].op_mask & op) == sharc_opcode_table[j].op_bits) {
				sharc_op_table[i] = sharc_opcode_table[j].handler;
				break;
			}
		}
	}
}

/*****************************************************************************/
// sharc.cpp again: interrupts and the run loop

static void sharc_check_interrupts(void) {
	if ((sharc.imask & (uint32_t) sharc.irq_pending) && (sharc.mode1 & SHARC_MODE1_IRPTEN) && !sharc.interrupt_active &&
			sharc.pc != sharc.delay_slot1 && sharc.pc != sharc.delay_slot2) {
		// (the lowest pending interrupt, whether IMASK lets it through or not)
		int which = 0;
		for (int i = 0; i < 32; i++) {
			if (((uint32_t) sharc.irq_pending >> i) & 1) {
				break;
			}
			which++;
		}

		sharc_PUSH_PC();
		if (sharc.idle) {
			sharc.pcstk = sharc.pc + 1;
		} else {
			sharc.pcstk = sharc.daddr;
		}

		sharc.irptl |= 1u << which;

		// TODO: timer and VIRPT interrupts also push the status stack
		if (which >= 6 && which <= 8) {
			sharc_PUSH_STATUS_STACK();
		}

		sharc_CHANGE_PC(0x20000 + (uint32_t) (which * 0x4));

		/* TODO: alter IMASKP */

		sharc.active_irq_num = which;
		sharc.irq_pending &= (int32_t) ~(1u << which);

		sharc.interrupt_active = 1;
	}
}

// The wait-loop watch's place (sharc_execute_run): the instruction watched next, the one that last
// failed four passes, and its misses so far. Only which passes are watched depends on them, never what
// runs: forgotten at a reset or a state load.
static uint32_t spinAt = ~0u, spinDropped = ~0u;
static int spinMisses;

static void sharc_spinForget(void) {
	spinAt = spinDropped = ~0u;
	spinMisses = 0;
}

// MAME's execute_run, its interpreter's branch: one timeslice, of sharc.icount cycles.
static void sharc_execute_run(void) {
	if (sharc.write_stalled) {
		sharc.icount = 0;  // eat_cycles(icount)
	}

	if (sharc.idle && sharc.irq_pending == 0) {
		// run active DMAs even while idling
		while ((sharc.icount > 0) && (sharc.dma_status & ((1u << 6) | (1u << 7)))) {
			if (!sharc.write_stalled) {
				sharc_dma_run_cycle(6);
				sharc_dma_run_cycle(7);
			}
			sharc.icount--;
		}

		sharc.icount = 0;
	}
	if (sharc.irq_pending != 0) {
		sharc_check_interrupts();
		sharc.idle = 0;
	}

	// The wait loops: an instruction that runs itself again (a loop of one, or a jump to itself) is
	// watched for one pass. If the pass left every register as it found it (the cycle count aside)
	// and touched nothing outside them, every later pass in the slice would do the same, as nothing
	// outside the core changes during its slice (its flag inputs and IRQs change between slices, and
	// it has no timer): the slice's remaining cycles are then those passes, and are skipped. (A loop
	// of one that does work, such as a counted vector operation, changes something each pass: after
	// four passes that do, it isn't watched again until it ends.)
	// (spinAt, spinDropped and spinMisses, above, are kept from slice to slice: the board's slices are
	// a few dozen cycles, shorter than many a counted loop of one. Only a watched pass itself proves.)
	static struct SHARC spinBefore;
	while (sharc.icount > 0 && !sharc.idle && !sharc.write_stalled && !sharc.slice_abort) {
		int const watch = sharc.daddr == spinAt;
		uint32_t const touched = sharc_touched;
		if (watch) {
			memcpy(&spinBefore, &sharc, offsetof(struct SHARC, blocks));
		}
		sharc.pc = sharc.daddr;
		uint32_t const at = sharc.pc;
		sharc.daddr = sharc.faddr;
		sharc.faddr = sharc.nfaddr;
		sharc.nfaddr++;

		sharc.astat_old_old_old = sharc.astat_old_old;
		sharc.astat_old_old = sharc.astat_old;
		sharc.astat_old = sharc.astat;

#ifdef SHARC_HOOK
		SHARC_HOOK();
#endif

		{
			// (sharc_pm_read48, its internal memory inline: where nearly every instruction is)
			uint32_t const fetch = sharc.pc & 0xffffff;
			unsigned n;
			uint32_t offset;
			sharc.opcode = sharc_pm_internal(fetch, &n, &offset) ? sharc_pm_r(n, offset)
				: sharc_pm_read48(fetch);
		}

		// handle looping
		if (!(sharc.stky & SHARC_LSEM) && (sharc.pc == sharc.laddr.addr)) {
			switch (sharc.laddr.loop_type) {
			case 0: // arithmetic condition-based
				if ((sharc.pc - sharc_TOP_PC()) > 2) {
					sharc.astat = sharc.astat_old_old_old;
				}

				if (sharc_DO_CONDITION_CODE((int) sharc.laddr.code)) {
					sharc_POP_LOOP();
					sharc_POP_PC();
				} else {
					sharc_CHANGE_PC(sharc_TOP_PC());
				}

				sharc.astat = sharc.astat_old;
				break;

			case 1: // counter-based, length 1
				//throw emu_fatalerror("SHARC: counter-based loop, length 1 at %08X\n", m_pc);
				// fall through
			case 2: // counter-based, length 2
				//throw emu_fatalerror("SHARC: counter-based loop, length 2 at %08X\n", m_pc);
				// fall through
			case 3: // counter-based, length >2
				--sharc.curlcntr;
				if (sharc.curlcntr == 0) {
					sharc_POP_LOOP();
					sharc_POP_PC();
				} else {
					sharc_CHANGE_PC(sharc_TOP_PC());
				}
				break;
			}
		}

		sharc_op_table[(sharc.opcode >> 39) & 0x1ff]();

		// System register latency effect
		if (sharc.systemreg_latency_cycles > 0) {
			--sharc.systemreg_latency_cycles;
			if (sharc.systemreg_latency_cycles <= 0) {
				sharc_systemreg_write_latency_effect();
			}
		}

		if (!sharc.write_stalled && (sharc.dma_status & ((1u << 6) | (1u << 7)))) {
			sharc_dma_run_cycle(6);
			sharc_dma_run_cycle(7);
		}

		--sharc.icount;
#ifndef SHARC_HOOK
		if (sharc.daddr != at) {
			spinAt = spinDropped = ~0u;
			spinMisses = 0;
		} else if (!watch) {
			spinAt = at != spinDropped ? at : ~0u;
		} else {
			spinBefore.icount = sharc.icount;
			if (sharc_touched == touched &&
					!memcmp(&spinBefore, &sharc, offsetof(struct SHARC, blocks))) {
				sharc.icount = 0;
				sharc_spinning = 1;
			} else if (++spinMisses == 4) {
				spinAt = ~0u;
				spinDropped = at;
			}
		}
#endif
	}
}

// Runs the core for cycles more cycles: MAME's execute_run, cut into slices where the delayed IOP write
// fires (or is armed), as MAME's scheduler cuts it.
static void sharcRun(int cycles) {
	sharc_build_opcode_table();
	sharc.icount += cycles;
	while (sharc.icount > 0) {
		int32_t budget = sharc.icount;
		if (sharc.iop_delay_cycles > 0 && sharc.iop_delay_cycles < budget) {
			budget = sharc.iop_delay_cycles;
		}
		int32_t const rest = sharc.icount - budget;
		sharc.icount = budget;
		sharc.slice_budget = budget;
		sharc.slice_abort = 0;
		sharc.in_run = 1;
		if (sharc_spinning) {
			sharc.icount = 0;
		} else {
			sharc_execute_run();
		}
		sharc.in_run = 0;
		sharc.slice_abort = 0;
		int32_t const ran = budget - sharc.icount;
		sharc.icount += rest;
		if (sharc.iop_delay_cycles > 0) {
			sharc.iop_delay_cycles -= ran;
			if (sharc.iop_delay_cycles <= 0) {
				sharc_spinning = 0;
				sharc_iop_delayed_write_callback();
			}
		}
	}
}

// Time passing while the machine holds the core halted: only the delayed IOP write's timer runs.
static void sharcAdvanceHalted(int cycles) {
	if (sharc.iop_delay_cycles > 0) {
		sharc.iop_delay_cycles -= cycles;
		if (sharc.iop_delay_cycles <= 0) {
			sharc_spinning = 0;
			sharc_iop_delayed_write_callback();
		}
	}
}

// A state loaded into sharc: whatever wait loop was proved is forgotten.
static void sharcStateLoaded(void) {
	sharc_spinning = 0;
	sharc_spinForget();
}

// MAME's device_start: everything zero.
static void sharcPower(void) {
	sharc_spinning = 0;
	sharc_spinForget();
	memset(&sharc, 0, sizeof(sharc));
	sharc_build_opcode_table();
}

static void sharcReset(int bootMode) {
	sharc_spinning = 0;
	sharc_spinForget();
	sharc_build_opcode_table();
	memset(sharc.blocks, 0, sizeof(sharc.blocks));

	switch (bootMode) {
	case SHARC_BOOT_EPROM:
		sharc.dma[6].int_index = 0x20000;
		sharc.dma[6].int_modifier = 1;
		sharc.dma[6].int_count = 0x100;
		sharc.dma[6].ext_index = 0x400000;
		sharc.dma[6].ext_modifier = 1;
		sharc.dma[6].ext_count = 0x600;
		sharc.dma[6].control = 0x2a1;

		sharc_dma_exec(6);
		sharc_dma_op(6);
		break;

	case SHARC_BOOT_HOST:
		sharc.dma[6].int_index = 0x20000;
		sharc.dma[6].int_modifier = 1;
		sharc.dma[6].int_count = 0x100;
		sharc.dma[6].ext_index = 0x400000;
		sharc.dma[6].ext_modifier = 1;
		sharc.dma[6].ext_count = 0x600;
		sharc.dma[6].control = 0xa1;
		break;

	default:
		SHARC_LOG("SHARC: Unimplemented boot mode %d\n", bootMode);
		sharc_fatal();
		break;
	}

	// (the first instruction run is the one at 0x20005: MAME starts its pipeline with 0x20004 already
	// in its execute stage)
	sharc.pc = 0x20004;
	sharc.extdma_shift = 0;
	sharc.daddr = sharc.pc + 1;
	sharc.faddr = sharc.daddr + 1;
	sharc.nfaddr = sharc.faddr + 1;

	sharc.idle = 0;
	sharc.mode1 = 0x00000000;
	sharc.mode2 &= 0xf0000000;
	sharc.astat &= SHARC_FLG0 | SHARC_FLG1 | SHARC_FLG2 | SHARC_FLG3;
	sharc.stky = SHARC_PCEM | SHARC_SSEM | SHARC_LSEM;
	sharc.irptl = 0x0000;
	sharc.imask = 0x0003;
	sharc.ustat1 = 0x0000;
	sharc.ustat2 = 0x0000;

	sharc.pcstkp = 0;
	sharc.lstkp = 0;
	sharc.pcstk = 0x00ffffff;
	sharc.curlcntr = 0xffffffff;
	sharc.lcntr = sharc.lcstack[0];
	sharc_laddr_unpack(0xffffffff);
	sharc.status_stkp = 0;
	sharc.interrupt_active = 0;

	sharc.syscon = 0x00000010;
	sharc.sysstat &= 0x00000ff0;
	sharc.iop_write_num = 0;
	sharc.iop_data = 0;
}

// IRQ0-2 (MAME's execute_set_input): line n is interrupt 8 - n.
static void sharcSetInput(int line, int state) {
	sharc_spinning = 0;
	if (line >= 0 && line <= 2) {
		if (state) {
			sharc.irq_pending |= 1 << (8 - line);
		} else {
			sharc.irq_pending &= ~(1 << (8 - line));
		}
	}
}

static void sharcSetFlagInput(int flag_num, int state) {
	sharc_spinning = 0;
	// Check if flag is set to input in MODE2 (bit == 0)
	if ((sharc.mode2 >> (flag_num + 15)) & 1) {
		SHARC_LOG("sharc_set_flag_input: flag %d is set output!\n", flag_num);
		sharc_fatal();
		return;
	}
	sharc.flag[flag_num & 3] = state ? 1 : 0;
}

static void sharcWriteStall(int state) {
	sharc_spinning = 0;
	sharc.write_stalled = state != 0;
}

static void sharcExternalIopWrite(uint32_t address, uint32_t data) {
	sharc_spinning = 0;
	sharc_external_iop_write(address, data);
}

static void sharcExternalDmaWrite(uint32_t address, uint64_t data) {
	sharc_spinning = 0;
	sharc_external_dma_write(address, data);
}

static uint32_t sharcIopRead(uint32_t offset) {
	sharc_spinning = 0;
	return sharc_iop_r(offset);
}

static void sharcIopWrite(uint32_t offset, uint32_t data) {
	sharc_spinning = 0;
	sharc_iop_w(offset, data);
}
