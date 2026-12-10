/* Copyright (c) Ville Linde
 * Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Ported from MAME 0.289's src/devices/cpu/sharc (BSD-3-Clause, copyright Ville Linde);
 * see LICENSES/BSD-3-Clause-MAME.txt. */

#ifndef ARQ_MDL_SHARC_H
#define ARQ_MDL_SHARC_H

#include <stdint.h>

// The Analog Devices ADSP-21062 "SHARC": Model 2B-CRX's geometry processor, a DSP with 48-bit
// instructions, a 40-bit (here 32-bit) floating-point register file and 2 Mbit of RAM inside it. Its
// state is this struct, plain data that the machine can save with memcpy; its instructions are in
// sharc.inc, which the machine includes after defining its buses (sharc.inc lists the macros).

// The boot modes (MAME's sharc_boot_mode). Model 2B boots from its host.
enum { SHARC_BOOT_EPROM, SHARC_BOOT_HOST, SHARC_BOOT_LINK, SHARC_BOOT_NOBOOT };

// ASTAT's bits.
enum {
	SHARC_AZ = 0x00000001,    // ALU result zero
	SHARC_AV = 0x00000002,    // ALU overflow
	SHARC_AN = 0x00000004,    // ALU result negative
	SHARC_AC = 0x00000008,    // ALU fixed-point carry
	SHARC_AS = 0x00000010,    // ALU X input sign
	SHARC_AI = 0x00000020,    // ALU floating-point invalid operation
	SHARC_MN = 0x00000040,    // Multiplier result negative
	SHARC_MV = 0x00000080,    // Multiplier overflow
	SHARC_MU = 0x00000100,    // Multiplier underflow
	SHARC_MI = 0x00000200,    // Multiplier floating-point invalid operation
	SHARC_AF = 0x00000400,    // Last ALU operation was a floating-point operation
	SHARC_SV = 0x00000800,    // Shifter overflow
	SHARC_SZ = 0x00001000,    // Shifter result zero
	SHARC_SS = 0x00002000,    // Shifter input sign
	SHARC_BTF = 0x00040000,   // Bit Test Flag
	SHARC_FLG0 = 0x00080000,  // FLAG0
	SHARC_FLG1 = 0x00100000,  // FLAG1
	SHARC_FLG2 = 0x00200000,  // FLAG2
	SHARC_FLG3 = 0x00400000,  // FLAG3
	SHARC_FLG0_SHIFT = 19,
};

// STKY's bits.
enum {
	SHARC_AUS = 0x00000001,   // ALU floating-point underflow
	SHARC_AVS = 0x00000002,   // ALU floating-point overflow
	SHARC_AOS = 0x00000004,   // ALU fixed-point overflow
	SHARC_AIS = 0x00000020,   // ALU floating-point invalid operation
	SHARC_MOS = 0x00000040,   // Multiplier fixed-point overflow
	SHARC_MVS = 0x00000080,   // Multiplier floating-point overflow
	SHARC_MUS = 0x00000100,   // Multiplier underflow
	SHARC_MIS = 0x00000200,   // Multiplier floating-point invalid operation
	SHARC_PCFL = 0x00200000,  // PC stack full
	SHARC_PCEM = 0x00400000,  // PC stack empty
	SHARC_SSOV = 0x00800000,  // Status stack overflow
	SHARC_SSEM = 0x01000000,  // Status stack empty
	SHARC_LSOV = 0x02000000,  // Loop stacks overflow
	SHARC_LSEM = 0x04000000,  // Loop stacks empty
};

// MODE1's bits.
enum {
	SHARC_MODE1_BR8 = 0x00000001,       // Bit-reverse for I8
	SHARC_MODE1_BR0 = 0x00000002,       // Bit-reverse for I0
	SHARC_MODE1_SRCU = 0x00000004,      // Alternate register select for computational units
	SHARC_MODE1_SRD1H = 0x00000008,     // DAG alternate register select (7-4)
	SHARC_MODE1_SRD1L = 0x00000010,     // DAG alternate register select (3-0)
	SHARC_MODE1_SRD2H = 0x00000020,     // DAG alternate register select (15-12)
	SHARC_MODE1_SRD2L = 0x00000040,     // DAG alternate register select (11-8)
	SHARC_MODE1_SRRFH = 0x00000080,     // Register file alternate select for R(15-8)
	SHARC_MODE1_SRRFL = 0x00000400,     // Register file alternate select for R(7-0)
	SHARC_MODE1_NESTM = 0x00000800,     // Interrupt nesting enable
	SHARC_MODE1_IRPTEN = 0x00001000,    // Global interrupt enable
	SHARC_MODE1_ALUSAT = 0x00002000,    // Enable ALU fixed-point saturation
	SHARC_MODE1_SSE = 0x00004000,       // Enable short word sign extension
	SHARC_MODE1_TRUNCATE = 0x00008000,  // (1) Floating-point truncation / (0) round to nearest
	SHARC_MODE1_RND32 = 0x00010000,     // (1) 32-bit floating-point rounding / (0) 40-bit rounding
	SHARC_MODE1_CSEL = 0x00060000,      // CSelect
};

// MODE2's bits.
enum {
	SHARC_MODE2_IRQ0E = 0x00000001,  // IRQ0 (1) Edge sens. / (0) Level sens.
	SHARC_MODE2_IRQ1E = 0x00000002,  // IRQ1 (1) Edge sens. / (0) Level sens.
	SHARC_MODE2_IRQ2E = 0x00000004,  // IRQ2 (1) Edge sens. / (0) Level sens.
	SHARC_MODE2_CADIS = 0x00000010,  // Cache disable
	SHARC_MODE2_TIMEN = 0x00000020,  // Timer enable
	SHARC_MODE2_BUSLK = 0x00000040,  // External bus lock
	SHARC_MODE2_FLG0O = 0x00008000,  // FLAG0 (1) Output / (0) Input
	SHARC_MODE2_FLG1O = 0x00010000,  // FLAG1 (1) Output / (0) Input
	SHARC_MODE2_FLG2O = 0x00020000,  // FLAG2 (1) Output / (0) Input
	SHARC_MODE2_FLG3O = 0x00040000,  // FLAG3 (1) Output / (0) Input
	SHARC_MODE2_CAFRZ = 0x00080000,  // Cache freeze
};

// The ADSP-21062's two blocks of internal RAM, 1 Mbit each, as 32-bit words (MAME's m_blocks).
enum { SHARC_BLOCK_WORDS = 0x8000 };

// A data address generator: DAG1 drives the DM bus (I0-I7...), DAG2 the PM bus (I8-I15...).
struct SHARC_DAG {
	uint32_t i[8];
	uint32_t m[8];
	uint32_t b[8];
	uint32_t l[8];
};

// The top of the loop address stack, unpacked (MAME's SHARC_LADDR).
struct SHARC_LADDR {
	uint32_t addr;
	uint32_t code;
	uint32_t loop_type;
};

// A DMA channel's registers.
struct SHARC_DMA_REGS {
	uint32_t control;
	uint32_t int_index;
	uint32_t int_modifier;
	uint32_t int_count;
	uint32_t chain_ptr;
	uint32_t gen_purpose;
	uint32_t ext_index;
	uint32_t ext_modifier;
	uint32_t ext_count;
};

// A DMA transfer in progress (MAME's SHARC_DMA_OP, without its timer: the interpreter never sets it).
struct SHARC_DMA_OP {
	uint32_t src;
	uint32_t dst;
	uint32_t chain_ptr;
	int32_t src_modifier;
	int32_t dst_modifier;
	int32_t src_count;
	int32_t dst_count;
	int32_t pmode;
	int32_t chained_direction;
	uint8_t active;
	uint8_t chained;
	uint8_t pad[2];
};

struct SHARC {
	// The register file (MAME's union of int32 and float, kept here as the bits) and its alternates.
	uint32_t r[16];
	uint32_t reg_alt[16];

	uint32_t pc;
	uint64_t mrf;
	uint64_t mrb;

	uint32_t pcstack[30];
	uint32_t lcstack[6];
	uint32_t lastack[6];
	uint32_t lstkp;

	uint32_t faddr;
	uint32_t daddr;
	uint32_t pcstk;
	uint32_t pcstkp;
	struct SHARC_LADDR laddr;
	uint32_t curlcntr;
	uint32_t lcntr;
	uint32_t iop_write_num;
	uint32_t iop_data;

	struct SHARC_DAG dag1;  // (DM bus)
	struct SHARC_DAG dag2;  // (PM bus)
	struct SHARC_DAG dag1_alt;
	struct SHARC_DAG dag2_alt;

	struct SHARC_DMA_REGS dma[12];

	// System registers
	uint32_t mode1;
	uint32_t mode2;
	uint32_t astat;
	uint32_t stky;
	uint32_t irptl;
	uint32_t imask;
	uint32_t imaskp;
	uint32_t ustat1;
	uint32_t ustat2;

	uint32_t flag[4];

	uint32_t syscon;
	uint32_t sysstat;

	struct {
		uint32_t mode1;
		uint32_t astat;
	} status_stack[5];
	int32_t status_stkp;

	uint64_t px;

	int32_t icount;  // cycles left to run (sharcRun adds to it)
	uint64_t opcode;

	uint32_t nfaddr;

	int32_t idle;
	int32_t irq_pending;
	int32_t active_irq_num;

	struct SHARC_DMA_OP dma_op[12];
	uint32_t dma_status;
	int32_t write_stalled;

	int32_t interrupt_active;

	uint32_t iop_delayed_reg;
	uint32_t iop_delayed_data;
	// MAME's delayed_iop_timer, in SHARC cycles: 0 when not armed, else the cycles until it fires.
	int32_t iop_delay_cycles;

	uint32_t delay_slot1, delay_slot2;

	int32_t systemreg_latency_cycles;
	int32_t systemreg_latency_reg;
	uint32_t systemreg_latency_data;
	uint32_t systemreg_previous_data;

	uint32_t astat_old;
	uint32_t astat_old_old;
	uint32_t astat_old_old_old;

	uint8_t extdma_shift;
	uint8_t dm_short_se;   // MAME's m_dm_short_view: short-word reads sign-extend (MODE1's SSE, applied late)
	uint8_t slice_abort;   // MAME's abort_timeslice: sharcRun's current slice ends after this instruction
	uint8_t in_run;        // inside sharcRun (a delayed IOP write then counts from the current instruction)
	int32_t slice_budget;  // the cycles the current slice of sharcRun started with

	// Counts what MAME treats as fatal (an unknown register or opcode, a stack overflow...): MAME
	// stops there; this core logs it with SHARC_LOG, carries on, and counts it here for the machine.
	uint32_t fatal;

	// The internal RAM: block 0 at 0x20000, block 1 at 0x28000 (and its mirrors), in the data space;
	// the program space sees each as 48-bit words packed three to two 32-bit words (MAME's pm_r/pm_w).
	uint32_t blocks[2][SHARC_BLOCK_WORDS];
};

#endif
