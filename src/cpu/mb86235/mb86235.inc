/* Copyright (c) Angelo Salese, ElSemi, Ville Linde, Matthew Daniels
 * Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Ported from MAME 0.289's src/devices/cpu/mb86235 (BSD-3-Clause, copyright Angelo Salese, ElSemi,
 * Ville Linde, Matthew Daniels); see LICENSES/BSD-3-Clause-MAME.txt. */

// The MB86235 "TGPx4", MAME's interpreter (mb86235.cpp's execute_run and mb86235ops.cpp: MAME 0.289
// builds the chip with ENABLE_DRC 0, so this is what MAME runs) in C, function by function with MAME's
// names kept, prefixed mb86235_, so that each can be compared with its original. The recompiler
// (mb86235drc.cpp, mb86235fe.cpp) isn't ported.
//
// Before including it, the machine defines:
//   mb86235                      its struct MB86235 (an lvalue)
//   MB86235_PROGRAM_READ(a)      the 64-bit instruction at a (0-0xfff): Model 2C's program RAM, which
//                                the i960 fills (copro_tgpx4_map)
//   MB86235_EXT_READ(a), MB86235_EXT_WRITE(a, v)
//                                the external data bus, 32-bit words at 24-bit addresses (a is masked to
//                                0xffffff, as MAME's space masks it): Model 2C's copro_tgpx4_data_map,
//                                the buffer RAM at 0x400000-0x407fff mirrored up to 0x7fffff and the
//                                data ROM at 0x800000-0x9fffff; nothing elsewhere (reads give 0)
//   MB86235_FIFOIN_EMPTY(), MB86235_FIFOIN_FULL()
//   MB86235_FIFOIN_POP()         the FIFO in (MAME's m_fifoin, a generic_fifo_u32_device): is_empty,
//                                is_full and pop. A pop of an empty FIFO returns 0 and calls
//                                mb86235Stall() before it returns (model2c's on_fifo_empty_pre_sync);
//                                MAME's FIFO also arms a sync then, which ends the core's timeslice
//                                (mb86235AbortTimeslice), and halts the core if it is still empty after
//                                the sync. The core then runs the instruction that popped again: see
//                                "Stalls" below.
//   MB86235_FIFOIN_CLEAR()       its clear (CLRFI)
//   MB86235_FIFOOUT_EMPTY(), MB86235_FIFOOUT_FULL()
//   MB86235_FIFOOUT_PUSH(v)      the FIFO out (m_fifoout): is_empty, is_full and push. The core pushes
//                                without looking: on a full FIFO MAME keeps the value and halts the core
//                                after a sync if there is still no room (on_fifo_full_post_sync).
//   MB86235_FIFOOUT_CLEAR()      its clear (CLRFO)
// and may define:
//   MB86235_HOOK(pc)             called before each instruction with the address it is fetched from
//   MB86235_LOG(...)             what MAME stops on (printf's arguments); nothing without it
// and gets:
//   mb86235Power()               everything zero, the RAMs too (MAME's device_start)
//   mb86235Reset()               MAME's device_reset: PC, delayed PC and PPC zero, no delay slot; the
//                                rest is kept
//   mb86235Run(cycles)           adds cycles to mb86235.icount and runs until it's used up (execute_run)
//   mb86235Stall()               MAME's stall(): the instruction running is run again (see below)
//   mb86235AbortTimeslice()      ends the run after the instruction running (MAME's abort_timeslice:
//                                icount goes to 0) and returns the cycles it took away, which the
//                                machine counts as not run
// The machine holds the core in halt (MAME's INPUT_LINE_HALT: model2c asserts it at reset and clears it
// when the i960 boots the core) by not calling mb86235Run.
//
// Stalls: a pop of the empty FIFO in (a read of FI) stalls the instruction: MAME's FIFO returns 0 and
// calls stall(), which sets has_stalled. The instruction carries on with that 0 (it is written where
// the instruction writes it, and a PUSH still moves SP), but its ALU and multiplier don't run, its
// address registers aren't stepped, and a write to PR doesn't move PWP; the read of FI records the
// instruction's address in fifo_pc (unless it is repeating). The next instruction is that one again,
// from fifo_pc, without PC moving (or, repeating, without RPC counting down). It is MAME's
// cur_fifo_state, kept as it is: has_stalled is only cleared when the next instruction starts, so a
// stall set from outside between runs sends the next instruction to whatever fifo_pc holds.
//
// Timing: an instruction takes a cycle; DBcc, DBNcc, DJMP, DCcc and DCNcc take another, DBBC and DBBS
// two more, and a branch relative to the PC another (do_control_dst), as MAME counts them. MAME's
// scheduler starts each timeslice afresh and counts what the core ran past it; adding the cycles to
// icount, as here, comes to the same time.
//
// Floating point is done in the host's single precision (double for FLOG and FABC, as MAME's code
// promotes them), with the NaNs x86-64 makes put in by hand, so that the bits are MAME's (built for
// x86-64) on any host: an operation on a NaN gives its first NaN operand (in the order MAME's compiled
// code has them: FADD, FSUB and FMUL put their second source, f2, first), quieted, and one that makes a
// NaN out of numbers gives 0xffc00000. A conversion to an integer out of range does what x86-64's
// conversions do. FLOG calls the C library's log, which isn't promised to round alike everywhere; the
// rest is exact IEEE single precision as long as the compiler doesn't fuse a multiply and an add
// (-ffp-contract=off) and the host keeps denormals. The registers are kept as their bits.
//
// Where MAME stops (fatalerror: an opcode type 3, address mode 0xc, a PR, constant, register, branch
// condition or control op that doesn't exist, PRP or PWP set past 23...), this core logs it with
// MB86235_LOG, counts it in mb86235.fatal, and carries on as MAME's code reads after the call (a read
// gives 0), except that PRP and PWP keep their values.
//
// MAME's oddities, kept (each is marked "MAME:" where it is):
//   - FEA and FES keep only the exponent of their operand and OR the new exponent into the old one;
//   - CFIB sets AU and AV but never clears them, and leaves AN;
//   - FMUL never clears MV or MU, and sets MU on a zero result (|x| < FLT_MIN);
//   - the ALU's second operand is read (a PR read moves PRP) for NOT and NOP, which don't use it, but
//     not for ABS, FABS, ATR, the shifts or the float ops from FEA up;
//   - set_alureg's register numbers (MA, MB, AA, AB) aren't get_alureg's (AA, AB, PR, constants);
//   - the PC counts past 0xfff (instructions are fetched at PC & 0xfff), and calls push PC + 1 as it is;
//   - a stalled instruction still does its transfers, with 0 for what it popped (see Stalls);
//   - where MAME's C++ is undefined (int overflow in ADD, SUB, CMP and MUL, conversions of floats out of
//     range), this does what its compiled x86-64 code does: the sums and products wrap, and the
//     conversions are x86-64's (marked where);
//   - FLOG's log and FABC's fabs are the C library's double ones (MAME calls them unqualified);
//   - branch conditions 14 and 15 are never true, and IF (24) is always false.

#include "mb86235.h"

#include <math.h>
#include <string.h>

#ifndef MB86235_LOG
#define MB86235_LOG(...) ((void) 0)
#endif
#ifndef MB86235_HOOK
#define MB86235_HOOK(pc) ((void) (pc))
#endif
#if !defined(MB86235_PROGRAM_READ) || !defined(MB86235_EXT_READ) || !defined(MB86235_EXT_WRITE)
#error "mb86235.inc: define MB86235_PROGRAM_READ, MB86235_EXT_READ and MB86235_EXT_WRITE"
#endif
#if !defined(MB86235_FIFOIN_EMPTY) || !defined(MB86235_FIFOIN_FULL) || !defined(MB86235_FIFOIN_POP) || \
	!defined(MB86235_FIFOIN_CLEAR)
#error "mb86235.inc: define MB86235_FIFOIN_EMPTY, _FULL, _POP and _CLEAR"
#endif
#if !defined(MB86235_FIFOOUT_EMPTY) || !defined(MB86235_FIFOOUT_FULL) || !defined(MB86235_FIFOOUT_PUSH) || \
	!defined(MB86235_FIFOOUT_CLEAR)
#error "mb86235.inc: define MB86235_FIFOOUT_EMPTY, _FULL, _PUSH and _CLEAR"
#endif

// Declared here so that the machine's FIFO macros can call them.
static void mb86235Stall(void);
static int mb86235AbortTimeslice(void);

#define MB86235_FSET(f) (mb86235.st |= (f))
#define MB86235_FCLR(f) (mb86235.st &= ~(uint32_t) (f))

static void mb86235_fatal(void) {
	mb86235.fatal++;
}

/*********************
 *
 * Float helpers
 *
 ********************/

static inline float mb86235_u2f(uint32_t v) {
	float f;
	memcpy(&f, &v, sizeof(f));
	return f;
}

static inline uint32_t mb86235_f2u(float f) {
	uint32_t v;
	memcpy(&v, &f, sizeof(v));
	return v;
}

static inline int mb86235_isnan(uint32_t v) {
	return (v & 0x7fffffffu) > 0x7f800000u;
}

// The NaN x86-64 makes from no NaN (an invalid operation): its "indefinite", negative.
#define MB86235_INDEFINITE 0xffc00000u

// The bits of a single-precision operation's result r as x86-64's SSE gives them: a NaN operand (the
// first of a and b that is one) comes out quieted; a NaN made from numbers is the indefinite.
static inline uint32_t mb86235_sse_result(uint32_t a, uint32_t b, float r) {
	if (mb86235_isnan(a)) {
		return a | 0x00400000u;
	}
	if (mb86235_isnan(b)) {
		return b | 0x00400000u;
	}
	if (r != r) {
		return MB86235_INDEFINITE;
	}
	return mb86235_f2u(r);
}

// A float to int (MAME's int(f)) as x86-64's cvttss2si: out of range, or NaN, gives 0x80000000.
static inline int32_t mb86235_f2i(float f) {
	if (!(f >= -2147483648.0f && f < 2147483648.0f)) {
		return INT32_MIN;
	}
	return (int32_t) f;
}

// A float to uint32_t (MAME's uint32_t(f)), as GCC compiles it for x86-64: a conversion to a 64-bit
// integer (cvttss2si with a 64-bit destination, the indefinite 0x8000000000000000 out of range or for a
// NaN) whose low 32 bits are kept. Negative values wrap; MAME's CFIB then replaces those with 0.
static inline uint32_t mb86235_f2u32(float f) {
	if (!(f >= -9223372036854775808.0f && f < 9223372036854775808.0f)) {
		return 0;
	}
	return (uint32_t) (uint64_t) (int64_t) f;
}

/*********************
 *
 * Misc helpers
 *
 ********************/

static void mb86235_handle_single_step_execution(void) {
	if (mb86235.has_stalled) {
		return;
	}

	// repeat opcode
	if (mb86235.st & MB86235_RP) {
		--mb86235.rpc;
		if (mb86235.rpc == 1) {
			MB86235_FCLR(MB86235_RP);
		}
	} else {  // normal operation
		mb86235.pc++;
	}
}

static int mb86235_check_previous_op_stall(void) {
	return mb86235.has_stalled && (mb86235.st & MB86235_RP) == 0;
}

static inline void mb86235_increment_pwp(void) {
	mb86235.pwp++;
	if (mb86235.pwp >= 24) {
		mb86235.pwp = 0;
	}
}

static void mb86235_increment_prp(void) {
	mb86235.prp++;
	if (mb86235.prp >= 24) {
		mb86235.prp = 0;
	}
}

static void mb86235_decrement_prp(void) {
	if (mb86235.prp == 0) {
		mb86235.prp = 24;
	}

	mb86235.prp--;
}

static void mb86235_zero_prp(void) {
	mb86235.prp = 0;
}

static inline uint32_t mb86235_decode_ea(uint8_t mode, uint8_t rx, uint8_t ry, uint16_t disp, int isbbus) {
	uint32_t res;
	uint32_t* const ar = mb86235.ar;
	int const stalled = mb86235.has_stalled;

	switch (mode) {
	case 0x00:  // ARx
		return ar[rx];
	case 0x01:  // ARx++
		res = ar[rx];
		if (stalled) {
			return res;
		}
		ar[rx] = (ar[rx] + 1) & 0x3fff;
		return res;
	case 0x02:  // ARx--
		res = ar[rx];
		if (stalled) {
			return res;
		}
		ar[rx] = (ar[rx] - 1) & 0x3fff;
		return res;
	case 0x03:  // ARx++ disp14
		res = ar[rx];
		if (stalled) {
			return res;
		}
		ar[rx] = (ar[rx] + disp) & 0x3fff;
		return res;
	case 0x04:  // ARx + ARy
		return ar[rx] + ar[ry];
	case 0x05:  // ARx + ARy++
		res = ar[ry];
		if (stalled) {
			return ar[rx] + res;
		}
		ar[ry] = (ar[ry] + 1) & 0x3fff;
		return ar[rx] + res;
	case 0x06:  // ARx + ARy--
		res = ar[ry];
		if (stalled) {
			return ar[rx] + res;
		}
		ar[ry] = (ar[ry] - 1) & 0x3fff;
		return ar[rx] + res;
	case 0x07:  // ARx + (ARy++ disp14)
		res = ar[ry];
		if (stalled) {
			return ar[rx] + res;
		}
		ar[ry] = (ar[ry] + disp) & 0x3fff;
		return ar[rx] + res;
	case 0x08:  // ARx + ARyU/ARyL (A bus/B bus)
		return ar[rx] + (isbbus ? (ar[ry] & 0x7f) : (ar[ry] >> 7));
	case 0x09:  // ARx + ARyL/ARyU (A bus/B bus)
		return ar[rx] + (isbbus ? (ar[ry] >> 7) : (ar[ry] & 0x7f));
	case 0x0a:  // ARx + disp14
		return ar[rx] + disp;
	case 0x0b:  // ARx + ARy + disp14
		return ar[rx] + ar[ry] + disp;
	case 0x0d:  // ARx + [ARy++]
	case 0x0e:  // ARx + [ARy--]
	case 0x0f:  // ARx + [ARy++ disp14]
		res = ar[ry] & (0x1ffu >> (7 - (isbbus ? ((mb86235.mod >> 8) & 7) : ((mb86235.mod >> 12) & 7))));
		if (stalled) {
			return ar[rx] + res;
		}
		if (mode == 0x0d) {
			ar[ry] = (ar[ry] + 1) & 0x3fff;
		} else if (mode == 0x0e) {
			ar[ry] = (ar[ry] - 1) & 0x3fff;
		} else {
			ar[ry] = (ar[ry] + disp) & 0x3fff;
		}
		return ar[rx] + res;
	}

	MB86235_LOG("TGPx4: illegal decode_ea type %02x executed at pc=%03x\n", mode, mb86235.ppc);
	mb86235_fatal();
	return 0;
}

static inline uint32_t mb86235_read_abus(uint32_t addr) {
	if ((addr & 0x3fff) >= 0x400) {
		return MB86235_EXT_READ(((addr & 0x3fff) + (mb86235.eb & 0xffc000)) & 0xffffff);
	}
	return mb86235.ram_a[addr & 0x3ff];
}

static inline uint32_t mb86235_read_bbus(uint32_t addr) {
	return mb86235.ram_b[addr & 0x3ff];
}

static inline void mb86235_write_abus(uint32_t addr, uint32_t data) {
	if ((addr & 0x3fff) >= 0x400) {
		MB86235_EXT_WRITE(((addr & 0x3fff) + (mb86235.eb & 0xffc000)) & 0xffffff, data);
	} else {
		mb86235.ram_a[addr & 0x3ff] = data;
	}
}

static inline void mb86235_write_bbus(uint32_t addr, uint32_t data) {
	mb86235.ram_b[addr & 0x3ff] = data;
}

static inline uint32_t mb86235_external_read(uint32_t addr) {
	return MB86235_EXT_READ(addr & 0xffffff);
}

static inline void mb86235_external_write(uint32_t addr, uint32_t data) {
	MB86235_EXT_WRITE(addr & 0xffffff, data);
}

/*********************
 *
 * ALU
 *
 ********************/

static inline void mb86235_set_alu_flagsd(uint32_t val) {
	MB86235_FCLR(MB86235_AN | MB86235_AZ);
	if (val & 0x80000000) {
		MB86235_FSET(MB86235_AN);
	}
	if (val == 0) {
		MB86235_FSET(MB86235_AZ);
	}
}

static inline void mb86235_set_alu_flagsf(float val) {
	MB86235_FCLR(MB86235_AN | MB86235_AZ);
	if (val < 0.0f) {
		MB86235_FSET(MB86235_AN);
	}
	if (val == 0.0f) {
		MB86235_FSET(MB86235_AZ);
	}
}

static inline void mb86235_set_alu_flagsi(int32_t val) {
	MB86235_FCLR(MB86235_AN | MB86235_AZ);
	if (val < 0) {
		MB86235_FSET(MB86235_AN);
	}
	if (val == 0) {
		MB86235_FSET(MB86235_AZ);
	}
}

static inline uint32_t mb86235_get_prx(uint8_t which) {
	uint32_t const res = mb86235.pr[mb86235.prp];
	switch (which & 7) {
	case 0:
		break;
	case 1:
		mb86235_increment_prp();
		break;
	case 2:
		mb86235_decrement_prp();
		break;
	case 3:
		mb86235_zero_prp();
		break;
	default:
		MB86235_LOG("TGPx4: illegal get_prx %02x at pc=%03x\n", which & 7, mb86235.ppc);
		mb86235_fatal();
		break;
	}

	return res;
}

static inline uint32_t mb86235_get_constfloat(uint8_t which) {
	// -1.0, 0.0, 0.5, 1.0, 1.5, 2.0, 3.0, 5.0
	static const uint32_t float_table[8] = {0xbf800000, 0x00000000, 0x3f000000, 0x3f800000,
	                                        0x3fc00000, 0x40000000, 0x40400000, 0x40a00000};
	return float_table[which & 7];
}

static inline uint32_t mb86235_get_constint(uint8_t which) {
	switch (which & 7) {
	case 0:  // A0
		return 0;
	case 1:  // A1
		return 1;
	case 2:  // A2
		return 0xffffffff;  // -1
	}

	MB86235_LOG("TGPx4: illegal get_constint %02x at pc=%03x\n", which, mb86235.ppc);
	mb86235_fatal();
	return 0;
}

static inline uint32_t mb86235_get_alureg(uint8_t which, int isfloatop) {
	switch (which >> 3) {
	case 0:  // AAx
		return mb86235.aa[which & 7];
	case 1:  // ABx
		return mb86235.ab[which & 7];
	case 2:  // PRx
		return mb86235_get_prx(which & 7);
	case 3:  // constants
		return isfloatop ? mb86235_get_constfloat(which & 7) : mb86235_get_constint(which & 7);
	}

	MB86235_LOG("TGPx4: illegal get_alureg %02x at pc=%03x\n", which, mb86235.ppc);
	mb86235_fatal();
	return 0;
}

static inline uint32_t mb86235_get_mulreg(uint8_t which, int isfloatop) {
	switch (which >> 3) {
	case 0:  // MAx
		return mb86235.ma[which & 7];
	case 1:  // MBx
		return mb86235.mb[which & 7];
	case 2:  // PRx
		return mb86235_get_prx(which & 7);
	case 3:  // constants
		return isfloatop ? mb86235_get_constfloat(which & 7) : mb86235_get_constint(which & 7);
	}

	MB86235_LOG("TGPx4: illegal get_mulreg %02x at pc=%03x\n", which, mb86235.ppc);
	mb86235_fatal();
	return 0;
}

// MAME: the destinations are numbered MA, MB, AA, AB, not as get_alureg's sources are.
static inline void mb86235_set_alureg(uint8_t which, uint32_t value) {
	switch (which >> 3) {
	case 0:  // MAx
		mb86235.ma[which & 7] = value;
		break;
	case 1:  // MBx
		mb86235.mb[which & 7] = value;
		break;
	case 2:  // AAx
		mb86235.aa[which & 7] = value;
		break;
	case 3:  // ABx
		mb86235.ab[which & 7] = value;
		break;
	}
}

static inline void mb86235_decode_aluop(uint8_t opcode, uint32_t src1, uint32_t src2, uint8_t imm, uint8_t dst_which) {
	switch (opcode) {
	// floating point ops
	case 0x00:  // FADD
	case 0x01:  // FADDZ
	case 0x02:  // FSUB
	case 0x03:  // FSUBZ
	{
		float const f1 = mb86235_u2f(src1);
		float const f2 = mb86235_u2f(src2);
		uint32_t d;

		// of two NaNs, f2's comes out (MAME's compiled add has f2 first too)
		if (opcode & 2) {
			d = mb86235_sse_result(src2, src1, f2 - f1);
		} else {
			d = mb86235_sse_result(src2, src1, f1 + f2);
		}

		if (opcode & 1) {
			MB86235_FCLR(MB86235_ZC);
			if (mb86235_u2f(d) < 0.0f) {
				MB86235_FSET(MB86235_ZC);
				d = 0;
			}
		}

		mb86235_set_alu_flagsf(mb86235_u2f(d));
		mb86235_set_alureg(dst_which, d);
		break;
	}

	case 0x04:  // FCMP
	case 0x06:  // FABC
	{
		// The flags only (a NaN gives neither AN nor AZ). MAME's fabs is the double one; the
		// difference rounds to the same sign and zero either way.
		float const f1 = mb86235_u2f(src1);
		float const f2 = mb86235_u2f(src2);
		float d;

		if (opcode & 2) {
			d = (float) (fabs((double) f2) - fabs((double) f1));
		} else {
			d = f2 - f1;
		}

		mb86235_set_alu_flagsf(d);
		break;
	}

	case 0x05:  // FABS
	{
		uint32_t const d = src1 & 0x7fffffff;
		mb86235_set_alu_flagsf(mb86235_u2f(d));
		mb86235_set_alureg(dst_which, d);
		break;
	}

	case 0x07:  // NOP
		break;

	case 0x08:  // FEA
	case 0x09:  // FES
	{
		// MAME: only the exponent of src1 is kept, and the new exponent is ORed into it.
		uint32_t exp = (src1 >> 23) & 0xff;
		src1 &= 0x7f800000;
		if (opcode & 1) {
			exp -= imm;
		} else {
			exp += imm;
		}
		exp &= 0xff;
		src1 |= exp << 23;
		mb86235_set_alu_flagsd(src1);
		mb86235_set_alureg(dst_which, src1);
		break;
	}

	case 0x0a:  // FRCP
	{
		float const f = mb86235_u2f(src1);
		MB86235_FCLR(MB86235_ZD);
		if (f == 0.0f) {
			MB86235_FSET(MB86235_ZD);
		}
		uint32_t const r = mb86235_sse_result(src1, 0, 1.0f / f);
		mb86235_set_alu_flagsf(mb86235_u2f(r));
		mb86235_set_alureg(dst_which, r);
		break;
	}

	case 0x0b:  // FRSQ
	{
		float const f = mb86235_u2f(src1);
		MB86235_FCLR(MB86235_NR);
		if (f <= 0.0f) {
			MB86235_FSET(MB86235_NR);
		}
		// sqrtf of a number below zero is the indefinite, which 1 / x passes on
		uint32_t const r = mb86235_sse_result(src1, 0, 1.0f / sqrtf(f));
		mb86235_set_alu_flagsf(mb86235_u2f(r));
		mb86235_set_alureg(dst_which, r);
		break;
	}

	case 0x0c:  // FLOG
	{
		// MAME's log is the double one (log(f) / 0.301030F is done in double, then rounded): a NaN
		// comes out quieted, a number below zero gives the indefinite (glibc's (x - x) / (x - x)).
		float const f = mb86235_u2f(src1);
		MB86235_FCLR(MB86235_IL);
		if (f <= 0.0f) {
			MB86235_FSET(MB86235_IL);
		}
		uint32_t r;
		if (mb86235_isnan(src1)) {
			r = src1 | 0x00400000u;
		} else if (f < 0.0f) {
			r = MB86235_INDEFINITE;
		} else {
			r = mb86235_f2u((float) (log((double) f) / (double) 0.301030f));
		}
		mb86235_set_alu_flagsf(mb86235_u2f(r));
		mb86235_set_alureg(dst_which, r);
		break;
	}

	case 0x0d:  // CIF
	{
		float const f = (float) (int32_t) src1;
		mb86235_set_alu_flagsf(f);
		mb86235_set_alureg(dst_which, mb86235_f2u(f));
		break;
	}

	case 0x0e:  // CFI
	{
		int32_t const v = mb86235_f2i(mb86235_u2f(src1));
		mb86235_set_alu_flagsi(v);
		mb86235_set_alureg(dst_which, (uint32_t) v);
		break;
	}

	case 0x0f:  // CFIB
	{
		// MAME: AU and AV are set but never cleared here, and AN is left as it is.
		float const f = mb86235_u2f(src1);
		uint32_t res = mb86235_f2u32(f);
		if (f < 0.0f) {
			MB86235_FSET(MB86235_AU);
			res = 0;
		}
		MB86235_FCLR(MB86235_AZ);
		if (res == 0) {
			MB86235_FSET(MB86235_AZ);
		}
		if (res > 0xff) {
			MB86235_FSET(MB86235_AV);
			res = 0xff;
		}
		mb86235_set_alureg(dst_which, res);
		break;
	}

	// integer ops (MAME: on int, whose overflow C++ leaves undefined; the sums wrap, as compiled)
	case 0x10:  // ADD
	case 0x11:  // ADDZ
	case 0x12:  // SUB
	case 0x13:  // SUBZ
	{
		int32_t res;

		if (opcode & 2) {
			res = (int32_t) (src2 - src1);
		} else {
			res = (int32_t) (src1 + src2);
		}

		if (opcode & 1) {
			MB86235_FCLR(MB86235_ZC);
			if (res < 0) {
				MB86235_FSET(MB86235_ZC);
				res = 0;
			}
		}
		mb86235_set_alu_flagsi(res);
		mb86235_set_alureg(dst_which, (uint32_t) res);
		break;
	}

	case 0x14:  // CMP
	{
		int32_t const res = (int32_t) (src2 - src1);
		mb86235_set_alu_flagsi(res);
		break;
	}

	case 0x15:  // ABS
	{
		src1 &= 0x7fffffff;
		mb86235_set_alu_flagsd(src1);
		mb86235_set_alureg(dst_which, src1);
		break;
	}

	case 0x16:  // ATR
	case 0x17:  // ATRZ
	{
		if (opcode & 1) {
			MB86235_FCLR(MB86235_ZC);
			if (src1 & 0x80000000) {
				MB86235_FSET(MB86235_ZC);
				src1 = 0;
			}
		}
		mb86235_set_alureg(dst_which, src1);
		break;
	}

	// logical ops
	case 0x18:  // AND
	{
		uint32_t const res = src1 & src2;
		mb86235_set_alu_flagsd(res);
		mb86235_set_alureg(dst_which, res);
		break;
	}

	case 0x19:  // OR
	{
		uint32_t const res = src1 | src2;
		mb86235_set_alu_flagsd(res);
		mb86235_set_alureg(dst_which, res);
		break;
	}

	case 0x1a:  // XOR
	{
		uint32_t const res = src1 ^ src2;
		mb86235_set_alu_flagsd(res);
		mb86235_set_alureg(dst_which, res);
		break;
	}

	case 0x1b:  // NOT
	{
		uint32_t const res = ~src1;
		mb86235_set_alu_flagsd(res);
		mb86235_set_alureg(dst_which, res);
		break;
	}

	case 0x1c:  // LSR
	{
		uint32_t const res = src1 >> imm;
		mb86235_set_alu_flagsd(res);
		mb86235_set_alureg(dst_which, res);
		break;
	}

	case 0x1d:  // LSL
	{
		uint32_t const res = src1 << imm;
		mb86235_set_alu_flagsd(res);
		mb86235_set_alureg(dst_which, res);
		break;
	}

	case 0x1e:  // ASR
	{
		// an arithmetic shift, as MAME's int >> is
		uint32_t res = src1 >> imm;
		if ((src1 & 0x80000000) && imm) {
			res |= ~(0xffffffffu >> imm);
		}
		mb86235_set_alu_flagsi((int32_t) res);
		mb86235_set_alureg(dst_which, res);
		break;
	}

	case 0x1f:  // ASL
	{
		// C++20 defines int << as the unsigned shift
		uint32_t const res = src1 << imm;
		mb86235_set_alu_flagsi((int32_t) res);
		mb86235_set_alureg(dst_which, res);
		break;
	}

	default:
		MB86235_LOG("TGPx4: illegal decode_aluop %02x at pc=%03x\n", opcode, mb86235.ppc);
		mb86235_fatal();
	}
}

static void mb86235_decode_mulop(int isfmul, uint32_t src1, uint32_t src2, uint8_t dst_which) {
	if (isfmul) {  // FMUL
		float const f1 = mb86235_u2f(src1);
		float const f2 = mb86235_u2f(src2);
		// MAME's compiled multiply has f2 first: of two NaNs, f2's comes out
		uint32_t const r = mb86235_sse_result(src2, src1, f1 * f2);
		float const res = mb86235_u2f(r);
		// MAME: MV and MU are never cleared, and a zero result sets MU (|x| < FLT_MIN)
		MB86235_FCLR(MB86235_MN | MB86235_MZ | MB86235_MD);
		if (res < 0.0f) {
			MB86235_FSET(MB86235_MN);
		}
		if (res == 0.0f) {
			MB86235_FSET(MB86235_MZ);
		}
		if ((r & 0x7fffffff) == 0x7f800000) {
			MB86235_FSET(MB86235_MV);
		}
		if ((r & 0x7fffffff) < 0x00800000) {
			MB86235_FSET(MB86235_MU);
		}
		if (mb86235_isnan(r)) {
			MB86235_FSET(MB86235_MD);
		}
		mb86235_set_alureg(dst_which, r);
	} else {  // MUL (MAME: on int, whose overflow C++ leaves undefined; the product wraps, as compiled)
		int32_t const res = (int32_t) (uint32_t) ((int64_t) (int32_t) src1 * (int32_t) src2);
		MB86235_FCLR(MB86235_MN | MB86235_MZ);
		if (res < 0) {
			MB86235_FSET(MB86235_MN);
		}
		if (res == 0) {
			MB86235_FSET(MB86235_MZ);
		}
		mb86235_set_alureg(dst_which, (uint32_t) res);
	}
}

#define MB86235_GETAOP(x) (((x) >> 56) & 0x1f)
#define MB86235_GETAI1(x) (((x) >> 52) & 0x0f)
#define MB86235_GETAI2(x) (((x) >> 47) & 0x1f)
#define MB86235_GETAO(x) (((x) >> 42) & 0x1f)

#define MB86235_GETMOP(x) (((x) >> 41) & 0x01)
#define MB86235_GETMI1(x) (((x) >> 37) & 0x0f)
#define MB86235_GETMI2(x) (((x) >> 32) & 0x1f)
#define MB86235_GETMO(x) (((x) >> 27) & 0x1f)

// MAME: NOT and NOP read the second operand too, though they do not use it.
static inline int mb86235_get_alu_second_src(uint8_t which) {
	if ((which & 0x1c) == 0x1c) {  // logical ops
		return 0;
	}

	if ((which & 0x1e) == 0x16) {  // ATRx
		return 0;
	}

	if ((which & 0x0f) == 0x05) {  // ABS/FABS
		return 0;
	}

	if ((which & 0x18) == 0x08) {  // floating point ops
		return 0;
	}

	return 1;
}

static void mb86235_do_alu1(uint64_t op) {
	if (mb86235.has_stalled) {
		return;
	}

	if ((op >> 41) & 1) {  // ALU
		uint8_t const aluop = MB86235_GETAOP(op);
		uint32_t const alusrc1 = mb86235_get_alureg(MB86235_GETAI1(op), 0);
		uint32_t alusrc2;
		if (mb86235_get_alu_second_src(aluop)) {
			alusrc2 = mb86235_get_alureg(MB86235_GETAI2(op), (aluop & 0x10) == 0);
		} else {
			alusrc2 = 0;
		}
		mb86235_decode_aluop(aluop, alusrc1, alusrc2, MB86235_GETAI2(op), MB86235_GETAO(op));
	} else {  // MUL
		int const isfmul = MB86235_GETAOP(op) != 0;
		uint32_t const mulsrc1 = mb86235_get_mulreg(MB86235_GETAI1(op), 0);
		uint32_t const mulsrc2 = mb86235_get_mulreg(MB86235_GETAI2(op), isfmul);
		mb86235_decode_mulop(isfmul, mulsrc1, mulsrc2, MB86235_GETAO(op));
	}
}

static void mb86235_do_alu2(uint64_t op) {
	if (mb86235.has_stalled) {
		return;
	}

	// ALU
	uint8_t const aluop = MB86235_GETAOP(op);
	uint32_t const alusrc1 = mb86235_get_alureg(MB86235_GETAI1(op), 0);
	uint32_t alusrc2;
	if (mb86235_get_alu_second_src(aluop)) {
		alusrc2 = mb86235_get_alureg(MB86235_GETAI2(op), (aluop & 0x10) == 0);
	} else {
		alusrc2 = 0;
	}

	// MUL
	int const isfmul = MB86235_GETMOP(op) != 0;
	uint32_t const mulsrc1 = mb86235_get_mulreg(MB86235_GETMI1(op), 0);
	uint32_t const mulsrc2 = mb86235_get_mulreg(MB86235_GETMI2(op), isfmul);

	mb86235_decode_aluop(aluop, alusrc1, alusrc2, MB86235_GETAI2(op), MB86235_GETAO(op));
	mb86235_decode_mulop(isfmul, mulsrc1, mulsrc2, MB86235_GETMO(op));
}

/*********************
 *
 * Transfer types
 *
 ********************/

static inline uint32_t mb86235_get_transfer_reg(uint8_t which) {
	switch (which >> 3) {
	case 0:  // MAx
		return mb86235.ma[which & 7];
	case 1:  // AAx
		return mb86235.aa[which & 7];
	case 2:
		switch (which & 7) {
		case 0:
			return mb86235.eb;
		case 1:
			return mb86235.eb >> 14;
		case 2:
			return mb86235.eb & 0x3fff;
		case 3:
			return mb86235.eo;
		case 4:
			return mb86235.sp;
		case 5:
			return mb86235.st;
		case 6:
			return mb86235.mod;
		case 7:
			return mb86235.lpc;
		}
		break;
	case 3:  // ARx
		return mb86235.ar[which & 7];
	case 4:  // MBx
		return mb86235.mb[which & 7];
	case 5:  // ABx
		return mb86235.ab[which & 7];
	case 6:
		switch (which & 7) {
		case 0:  // PRx
			return mb86235.pr[mb86235.prp];

		case 1:  // FI
		{
			uint32_t const res = MB86235_FIFOIN_POP();
			if (mb86235.has_stalled) {
				if ((mb86235.st & MB86235_RP) == 0) {
					mb86235.fifo_pc = mb86235.ppc;
				}
			}

			return res;
		}
		case 4:  // PDR
			return mb86235.pdr;
		case 5:  // DDR
			return mb86235.ddr;
		case 6:  // PRP
			return mb86235.prp;
		case 7:  // PWP
			return mb86235.pwp;
		}
		break;
	}

	MB86235_LOG("TGPx4: illegal get_transfer_reg %02x at pc=%03x\n", which, mb86235.ppc);
	mb86235_fatal();
	return 0;
}

static inline void mb86235_set_transfer_reg(uint8_t which, uint32_t value) {
	switch (which >> 3) {
	case 0:  // MAx
		mb86235.ma[which & 7] = value;
		break;
	case 1:  // AAx
		mb86235.aa[which & 7] = value;
		break;
	case 2:
		switch (which & 7) {
		case 0:
			mb86235.eb = value;
			break;
		case 1:
			mb86235.eb = (mb86235.eb & 0x3fff) | (value << 14);
			break;
		case 2:
			mb86235.eb = (mb86235.eb & 0xffc000) | (value << 14);
			break;
		case 3:
			mb86235.eo = value;
			break;
		case 4:
			mb86235.sp = value;
			break;
		case 5:
			mb86235.st = value;
			break;
		case 6:
			mb86235.mod = value;
			break;
		case 7:
			mb86235.lpc = value;
			break;
		}
		break;
	case 3:  // ARx
		mb86235.ar[which & 7] = value & 0x3fff;
		break;
	case 4:  // MBx
		mb86235.mb[which & 7] = value;
		break;
	case 5:  // ABx
		mb86235.ab[which & 7] = value;
		break;
	case 6:
		switch (which & 7) {
		case 0:
			mb86235.pr[mb86235.pwp] = value;
			if (!mb86235.has_stalled) {
				mb86235_increment_pwp();
			}
			break;
		case 2:  // FO0
		case 3:  // FO1 (same FIFO output buffer but sets the 33rd bit; not used by Model 2)
			MB86235_FIFOOUT_PUSH(value);
			break;
		case 4:
			mb86235.pdr = value;
			break;
		case 5:
			mb86235.ddr = value;
			break;
		case 6:
			if (value >= 24) {
				MB86235_LOG("TGPx4: attempting to set prp with a %02x at pc=%03x\n", value, mb86235.ppc);
				mb86235_fatal();
				break;
			}
			mb86235.prp = value;
			break;
		case 7:
			if (value >= 24) {
				MB86235_LOG("TGPx4: attempting to set pwp with a %02x at pc=%03x\n", value, mb86235.ppc);
				mb86235_fatal();
				break;
			}
			mb86235.pwp = value;
			break;
		default:
			MB86235_LOG("TGPx4: illegal set_transfer_reg %02x at pc=%03x\n", which, mb86235.ppc);
			mb86235_fatal();
			break;
		}
		break;
	default:
		MB86235_LOG("TGPx4: illegal set_transfer_reg dst %02x at pc=%03x\n", which, mb86235.ppc);
		mb86235_fatal();
		break;
	}
}

// The displacement of EO in the external transfers: six bits, signed.
static inline uint32_t mb86235_eo_disp(uint32_t bits) {
	return (bits & 0x20) ? (bits & 0x3f) - 0x40u : (bits & 0x3f);
}

// double transfer type 1
static void mb86235_do_alu2_trans2_1(uint64_t op) {
	uint8_t const sd = (op >> 25) & 3;
	uint32_t ares = 0, bres = 0;

	switch (sd) {
	case 0:
	case 1: {
		uint8_t const as = (op >> 20) & 0x1f;
		uint8_t const bs = (op >> 10) & 0xf;
		ares = mb86235_get_transfer_reg(as);
		bres = mb86235_get_transfer_reg(bs | 0x20);
		break;
	}
	case 2: {
		uint32_t addr = mb86235_decode_ea(op & 0xf, (op >> 17) & 7, (op >> 14) & 7, 0, 0);
		ares = mb86235_read_abus(addr);
		addr = mb86235_decode_ea(op & 0xf, (op >> 7) & 7, (op >> 4) & 7, 0, 1);
		bres = mb86235_read_bbus(addr);
		break;
	}
	default:
		MB86235_LOG("TGPx4: illegal trans2_1 SD %02x at pc=%03x\n", sd, mb86235.ppc);
		mb86235_fatal();
		break;
	}

	// do alu
	mb86235_do_alu2(op);

	switch (sd) {
	case 0:
	case 2: {
		uint8_t const ad = (op >> 20) & 0x1f;
		uint8_t const bd = (op >> 10) & 0xf;
		mb86235_set_transfer_reg(ad, ares);
		mb86235_set_transfer_reg(bd | 0x20, bres);
		break;
	}
	case 1: {
		uint32_t addr = mb86235_decode_ea(op & 0xf, (op >> 17) & 7, (op >> 14) & 7, 0, 0);
		mb86235_write_abus(addr, ares);
		addr = mb86235_decode_ea(op & 0xf, (op >> 7) & 7, (op >> 4) & 7, 0, 1);
		mb86235_write_bbus(addr, bres);
		break;
	}
	}
}

// transfer type 1
static void mb86235_do_alu2_trans1_1(uint64_t op) {
	uint8_t sr, dr;
	uint32_t res;

	if ((op >> 26) & 1) {      // External transfer
		if ((op >> 25) & 1) {  // ext -> int
			uint32_t addr = mb86235.eb + mb86235.eo;
			res = mb86235_external_read(addr);

			// do alu
			mb86235_do_alu2(op);

			dr = (op >> 12) & 0x7f;
			if (dr & 0x40) {
				int const isbbus = (dr & 0x20) == 0x20;
				addr = mb86235_decode_ea(op & 0xf, dr & 7, (op >> 4) & 7, (op >> 7) & 0x1f, isbbus) & 0x3ff;
				if (isbbus) {
					mb86235_write_bbus(addr, res);
				} else {
					mb86235_write_abus(addr, res);
				}
			} else {
				mb86235_set_transfer_reg(dr, res);
			}

			mb86235.eo += mb86235_eo_disp((uint32_t) (op >> 19));
		} else {  // int -> ext
			sr = (op >> 12) & 0x7f;
			if (sr & 0x40) {
				int const isbbus = (sr & 0x20) == 0x20;
				uint32_t const addr = mb86235_decode_ea(op & 0xf, sr & 7, (op >> 4) & 7, (op >> 7) & 0x1f, isbbus) & 0x3ff;
				res = isbbus ? mb86235_read_bbus(addr) : mb86235_read_abus(addr);
			} else {
				res = mb86235_get_transfer_reg(sr);
			}

			// do alu
			mb86235_do_alu2(op);

			mb86235_external_write(mb86235.eb + mb86235.eo, res);

			mb86235.eo += mb86235_eo_disp((uint32_t) (op >> 19));
		}
	} else {
		sr = (op >> 19) & 0x7f;
		if (sr & 0x40) {
			if (sr == 0x58) {
				res = op & 0xfff;
			} else {
				int const isbbus = (sr & 0x20) == 0x20;
				uint32_t const addr = mb86235_decode_ea(op & 0xf, sr & 7, (op >> 4) & 7, (op >> 7) & 0x1f, isbbus);
				res = isbbus ? mb86235_read_bbus(addr) : mb86235_read_abus(addr);
			}
		} else {
			res = mb86235_get_transfer_reg(sr);
		}

		// do alu
		mb86235_do_alu2(op);

		dr = (op >> 12) & 0x7f;
		if (dr & 0x40) {
			if (dr == 0x58) {
				MB86235_LOG("TGPx4: illegal do_alu2_trans1_1 dr == 0x58 at pc=%03x\n", mb86235.ppc);
				mb86235_fatal();
			}

			int const isbbus = (dr & 0x20) == 0x20;
			uint32_t const addr = mb86235_decode_ea(op & 0xf, dr & 7, (op >> 4) & 7, (op >> 7) & 0x1f, isbbus);
			if (isbbus) {
				mb86235_write_bbus(addr, res);
			} else {
				mb86235_write_abus(addr, res);
			}
		} else {
			mb86235_set_transfer_reg(dr, res);
		}
	}
}

// double transfer type 2
static void mb86235_do_alu1_trans2_2(uint64_t op) {
	uint8_t const sda = (op >> 38) & 3;
	uint8_t const sdb = (op >> 18) & 3;
	uint32_t ares = 0, bres = 0;

	// A bus read
	switch (sda) {
	case 0:
	case 1: {
		uint8_t const as = (op >> 33) & 0x1f;
		ares = mb86235_get_transfer_reg(as);
		break;
	}
	case 2: {
		uint32_t const addr = mb86235_decode_ea((op >> 20) & 0xf, (op >> 30) & 7, (op >> 27) & 7, (op >> 24) & 7, 0);
		ares = mb86235_read_abus(addr);
		break;
	}
	default:
		MB86235_LOG("TGPx4: illegal trans2_2 SDA %02x at pc=%03x\n", sda, mb86235.ppc);
		mb86235_fatal();
		break;
	}

	// B bus read
	switch (sdb) {
	case 0:
	case 1: {
		uint8_t const bs = (op >> 13) & 0x1f;
		bres = mb86235_get_transfer_reg(bs | 0x20);
		break;
	}
	case 2: {
		uint32_t const addr = mb86235_decode_ea(op & 0xf, (op >> 10) & 7, (op >> 7) & 7, (op >> 4) & 7, 1);
		bres = mb86235_read_bbus(addr);
		break;
	}
	default:
		MB86235_LOG("TGPx4: illegal trans2_2 SDB %02x at pc=%03x\n", sdb, mb86235.ppc);
		mb86235_fatal();
		break;
	}

	// do alu
	mb86235_do_alu1(op);

	// A bus write
	switch (sda) {
	case 0:
	case 2: {
		uint8_t const ad = (op >> 28) & 0x1f;
		mb86235_set_transfer_reg(ad, ares);
		break;
	}
	case 1: {
		uint32_t const addr = mb86235_decode_ea((op >> 20) & 0xf, (op >> 30) & 7, (op >> 27) & 7, (op >> 24) & 7, 0);
		mb86235_write_abus(addr, ares);
		break;
	}
	}

	// B bus write
	switch (sdb) {
	case 0:
	case 2: {
		uint8_t const bd = (op >> 8) & 0x1f;
		mb86235_set_transfer_reg(bd | 0x20, bres);
		break;
	}
	case 1: {
		uint32_t const addr = mb86235_decode_ea(op & 0xf, (op >> 10) & 7, (op >> 7) & 7, (op >> 4) & 7, 1);
		mb86235_write_bbus(addr, bres);
		break;
	}
	}
}

// transfer type 2
static void mb86235_do_alu1_trans1_2(uint64_t op) {
	uint8_t sr, dr;
	uint32_t res;

	if ((op >> 38) & 1) {      // external transfer
		if ((op >> 37) & 1) {  // ext->int
			uint32_t addr = mb86235.eb + mb86235.eo;
			res = mb86235_external_read(addr);

			// do alu
			mb86235_do_alu1(op);

			dr = (op >> 24) & 0x7f;
			if (dr & 0x40) {
				int const isbbus = (dr & 0x20) == 0x20;
				addr = mb86235_decode_ea(op & 0xf, dr & 7, (op >> 4) & 7, (op >> 7) & 0x3fff, isbbus) & 0x3ff;
				if (isbbus) {
					mb86235_write_bbus(addr, res);
				} else {
					mb86235_write_abus(addr, res);
				}
			} else {
				mb86235_set_transfer_reg(dr, res);
			}

			mb86235.eo += mb86235_eo_disp((uint32_t) (op >> 31));
		} else {  // int->ext
			sr = (op >> 24) & 0x7f;
			if (sr & 0x40) {
				if (sr == 0x58) {
					res = op & 0xffffff;
				} else {
					int const isbbus = (sr & 0x20) == 0x20;
					uint32_t const addr = mb86235_decode_ea(op & 0xf, sr & 7, (op >> 4) & 7, (op >> 7) & 0x3fff, isbbus) & 0x3ff;
					res = isbbus ? mb86235_read_bbus(addr) : mb86235_read_abus(addr);
				}
			} else {
				res = mb86235_get_transfer_reg(sr);
			}

			// do alu
			mb86235_do_alu1(op);

			mb86235_external_write(mb86235.eb + mb86235.eo, res);

			mb86235.eo += mb86235_eo_disp((uint32_t) (op >> 31));
		}
	} else {
		sr = (op >> 31) & 0x7f;
		if (sr & 0x40) {
			if (sr == 0x58) {
				res = op & 0xffffff;
			} else {
				int const isbbus = (sr & 0x20) == 0x20;
				uint32_t const addr = mb86235_decode_ea(op & 0xf, sr & 7, (op >> 4) & 7, (op >> 7) & 0x3fff, isbbus);
				res = isbbus ? mb86235_read_bbus(addr) : mb86235_read_abus(addr);
			}
		} else {
			res = mb86235_get_transfer_reg(sr);
		}

		// do alu
		mb86235_do_alu1(op);

		dr = (op >> 24) & 0x7f;
		if (dr & 0x40) {
			if (dr == 0x58) {
				MB86235_LOG("TGPx4: illegal do_alu1_trans1_2 dr == 0x58 at pc=%03x\n", mb86235.ppc);
				mb86235_fatal();
			}

			int const isbbus = (dr & 0x20) == 0x20;
			uint32_t const addr = mb86235_decode_ea(op & 0xf, dr & 7, (op >> 4) & 7, (op >> 7) & 0x3fff, isbbus);
			if (isbbus) {
				mb86235_write_bbus(addr, res);
			} else {
				mb86235_write_abus(addr, res);
			}
		} else {
			mb86235_set_transfer_reg(dr, res);
		}
	}
}

// transfer type 3
static void mb86235_do_trans1_3(uint64_t op) {
	uint8_t const dr = (op >> 19) & 0x7f;
	uint32_t const imm = (uint32_t) (op >> 27);

	if (dr & 0x40) {
		int const isbbus = (dr & 0x20) == 0x20;
		uint32_t const addr = mb86235_decode_ea(op & 0xf, dr & 7, (op >> 4) & 7, (op >> 7) & 0xfff, isbbus);
		if (isbbus) {
			mb86235_write_bbus(addr, imm);
		} else {
			mb86235_write_abus(addr, imm);
		}
	} else {  // direct imm reg
		mb86235_set_transfer_reg(dr, imm);
	}
}

/*********************
 *
 * Control
 *
 ********************/

static inline void mb86235_push_pc(uint32_t pcval) {
	mb86235.pcs[mb86235.pcp & 3] = pcval;
	mb86235.pcp = (mb86235.pcp + 1) & 3;
}

static inline uint32_t mb86235_pop_pc(void) {
	mb86235.pcp = (mb86235.pcp - 1) & 3;
	return mb86235.pcs[mb86235.pcp];
}

static inline uint32_t mb86235_do_control_dst(uint64_t op) {
	uint32_t addr = 0;

	switch ((op >> 13) & 7) {
	case 0:  // immediate
		addr = op & 0xfff;
		break;
	case 1:  // register ARx
		addr = mb86235.ar[(op >> 6) & 7];
		break;
	case 2:
		addr = ((op >> 11) & 1) ? mb86235.ab[(op >> 6) & 7] : mb86235.aa[(op >> 6) & 7];
		break;
	case 3:
		addr = ((op >> 11) & 1) ? mb86235.mb[(op >> 6) & 7] : mb86235.ma[(op >> 6) & 7];
		break;
	case 4:
		addr = mb86235_read_abus(op & 0x3ff);
		break;
	case 5:
		addr = mb86235_read_bbus(op & 0x3ff);
		break;
	case 6:
		addr = mb86235_read_abus(mb86235.ar[(op >> 6) & 7]);
		break;
	case 7:
		addr = mb86235_read_bbus(mb86235.ar[(op >> 6) & 7]);
		break;
	}

	if ((op >> 12) & 1) {
		mb86235.icount--;
		return (mb86235.pc + addr) & 0xfff;
	}
	return addr & 0xfff;
}

static inline void mb86235_set_mod(uint16_t mod1, uint16_t mod2) {
	mb86235.mod &= ~(uint32_t) mod1;
	mb86235.mod |= mod2;
}

static inline int mb86235_decode_branch_jump(uint8_t which) {
	if (which < 19) {
		static const uint32_t condition_table[19] = {
			MB86235_MN, MB86235_MZ, MB86235_MV, MB86235_MU, MB86235_ZD, MB86235_NR, MB86235_IL,
			MB86235_ZC, MB86235_AN, MB86235_AZ, MB86235_AV, MB86235_AU, MB86235_MD, MB86235_AD,
			0,          0,          MB86235_F0, MB86235_F1, MB86235_F2};

		return (mb86235.st & condition_table[which]) != 0;
	}
	switch (which) {
	case 20:  // IFF
		return MB86235_FIFOIN_FULL() ? 1 : 0;
	case 21:  // IFE
		return MB86235_FIFOIN_EMPTY() ? 1 : 0;
	case 22:  // OFF
		return MB86235_FIFOOUT_FULL() ? 1 : 0;
	case 23:  // OFE
		return MB86235_FIFOOUT_EMPTY() ? 1 : 0;
	case 24:  // IF
		return 0;  // bit 33 of input FIFO; not used by Model 2
	default:
		MB86235_LOG("TGPx4: illegal decode_branch_jump mode %02x at pc=%03x\n", which, mb86235.ppc);
		mb86235_fatal();
	}

	return 0;
}

static void mb86235_do_alu_control(uint64_t op) {
	uint32_t const cop = (op >> 22) & 0x1f;
	uint32_t const ef1 = (op >> 16) & 0x3f;
	uint16_t const ef2 = op & 0xffff;

	switch (cop) {
	case 0x00:  // NOP
		break;
	case 0x01:  // REP
		if (ef1 == 0x3f) {
			mb86235.rpc = mb86235.ar[(ef2 >> 13) & 7];
		} else {
			mb86235.rpc = ef2;
		}

		MB86235_FSET(MB86235_RP);  // set repeat flag
		break;
	case 0x02:  // SETL
		if (ef1 == 0x3f) {
			mb86235.lpc = mb86235.ar[(ef2 >> 13) & 7];
		} else {
			mb86235.lpc = ef2;
		}

		MB86235_FSET(MB86235_LP);  // set repeat flag
		break;
	case 0x03:            // CLRF
		if (ef1 & 1) {  // clear fifo in (CLRFI)
			MB86235_FIFOIN_CLEAR();
		}
		if (ef1 & 2) {  // clear fifo out (CLRFO)
			MB86235_FIFOOUT_CLEAR();
		}
		break;
	case 0x04:  // PUSH
		mb86235.sp--;
		mb86235.sp &= 0x3ff;
		mb86235.ram_b[mb86235.sp] = mb86235_get_transfer_reg((ef2 >> 6) & 0x3f);
		break;
	case 0x05:  // POP
		// wait until ALU operation(s) have finished before popping
		break;
	case 0x08:  // SETM
		mb86235_set_mod(0xffff, ef2);
		break;
	case 0x09:  // SETMCBSA
		mb86235_set_mod(0x7000, ef2);
		break;
	case 0x0a:  // SETMCBSB
		mb86235_set_mod(0x0e00, ef2);
		break;
	case 0x0b:  // SETMRF
		mb86235_set_mod(0x0080, ef2);
		break;
	case 0x0c:  // SETMRDY
		mb86235_set_mod(0x0010, ef2);
		break;
	case 0x0d:  // SETMWAIT
		mb86235_set_mod(0x0007, ef2);
		break;

	// control flow
	case 0x10:  // DBcc
		if (mb86235_decode_branch_jump(ef1)) {
			mb86235.delay_slot = 1;
			mb86235.delay_pc = mb86235_do_control_dst(op);
		}
		mb86235.icount--;
		break;
	case 0x11:  // DBNcc
		if (!mb86235_decode_branch_jump(ef1)) {
			mb86235.delay_slot = 1;
			mb86235.delay_pc = mb86235_do_control_dst(op);
		}
		mb86235.icount--;
		break;
	case 0x12:  // DJMP
		mb86235.delay_slot = 1;
		mb86235.delay_pc = mb86235_do_control_dst(op);
		mb86235.icount--;
		break;
	case 0x13:  // DBLP
		if (mb86235.st & MB86235_LP) {
			mb86235.delay_slot = 1;
			// relative addressing only
			mb86235.delay_pc = (mb86235.pc + (op & 0xfff)) & 0xfff;
		}

		--mb86235.lpc;
		if (mb86235.lpc == 1) {
			MB86235_FCLR(MB86235_LP);
		}
		break;
	case 0x14:  // DBBC
		if (!(mb86235.ar[(op >> 13) & 7] & (1u << ((op >> 16) & 0xf)))) {
			mb86235.delay_slot = 1;
			mb86235.delay_pc = (mb86235.pc + (op & 0xfff)) & 0xfff;
		}
		mb86235.icount -= 2;
		break;
	case 0x15:  // DBBS
		if (mb86235.ar[(op >> 13) & 7] & (1u << ((op >> 16) & 0xf))) {
			mb86235.delay_slot = 1;
			mb86235.delay_pc = (mb86235.pc + (op & 0xfff)) & 0xfff;
		}
		mb86235.icount -= 2;
		break;
	case 0x18:  // DCcc
		if (mb86235_decode_branch_jump(ef1)) {
			mb86235.delay_slot = 1;
			mb86235.delay_pc = mb86235_do_control_dst(op);
			mb86235_push_pc(mb86235.pc + 1);
		}
		mb86235.icount--;
		break;
	case 0x19:  // DCNcc
		if (!mb86235_decode_branch_jump(ef1)) {
			mb86235.delay_slot = 1;
			mb86235.delay_pc = mb86235_do_control_dst(op);
			mb86235_push_pc(mb86235.pc + 1);
		}
		mb86235.icount--;
		break;
	case 0x1a:  // DCALL
		mb86235.delay_slot = 1;
		mb86235.delay_pc = mb86235_do_control_dst(op);
		mb86235_push_pc(mb86235.pc + 1);
		break;
	case 0x1b:  // DRET
		mb86235.delay_slot = 1;
		mb86235.delay_pc = mb86235_pop_pc();
		break;
	default:
		MB86235_LOG("TGPx4: illegal control op %02x at pc=%03x\n", cop, mb86235.ppc);
		mb86235_fatal();
	}

	// do alu
	if ((op >> 63) & 1) {
		mb86235_do_alu1(op);
	} else {
		mb86235_do_alu2(op);
	}

	// now we can safely pop if needed
	if (cop == 0x05) {
		mb86235_set_transfer_reg((ef2 >> 6) & 0x3f, mb86235.ram_b[mb86235.sp & 0x3ff]);
		mb86235.sp++;
		mb86235.sp &= 0x3ff;
	}
}

/*********************
 *
 * Instruction fetch
 *
 ********************/

static void mb86235_execute_op(uint64_t op) {
	switch ((op >> 61) & 7) {
	case 0:
		mb86235_do_alu2_trans2_1(op);
		break;
	case 1:
		mb86235_do_alu2_trans1_1(op);
		break;
	case 4:
		mb86235_do_alu1_trans2_2(op);
		break;
	case 5:
		mb86235_do_alu1_trans1_2(op);
		break;
	case 2:
	case 6:
		mb86235_do_alu_control(op);
		break;
	case 7:
		mb86235_do_trans1_3(op);
		break;
	default:
		MB86235_LOG("TGPx4: illegal opcode type %02x executed at pc=%03x\n", (unsigned) ((op >> 61) & 7), mb86235.ppc);
		mb86235_fatal();
	}
}

static void mb86235_execute_run(void) {
	while (mb86235.icount > 0) {
		// MAME: the PC isn't masked; the fetch is (MAME's program space is 12 bits wide)
		uint32_t const curpc = mb86235_check_previous_op_stall() ? mb86235.fifo_pc : mb86235.pc;
		MB86235_HOOK(curpc);
		uint64_t const opcode = MB86235_PROGRAM_READ(curpc & 0xfff);
		mb86235.ppc = curpc;
		if (mb86235.delay_slot) {
			mb86235.pc = mb86235.delay_pc;
			mb86235.delay_slot = 0;
		} else {
			mb86235_handle_single_step_execution();
		}
		mb86235.has_stalled = 0;
		mb86235_execute_op(opcode);
		mb86235.icount--;
	}
}

/*********************
 *
 * The machine's side
 *
 ********************/

static void mb86235Power(void) {
	memset(&mb86235, 0, sizeof(mb86235));
}

static void mb86235Reset(void) {
	mb86235.pc = 0;
	mb86235.delay_pc = 0;
	mb86235.ppc = 0;
	mb86235.delay_slot = 0;
}

static void mb86235Run(int cycles) {
	mb86235.icount += cycles;
	mb86235_execute_run();
}

static void mb86235Stall(void) {
	mb86235.has_stalled = 1;
}

static int mb86235AbortTimeslice(void) {
	int32_t const delta = mb86235.icount;
	mb86235.icount -= delta;
	return delta;
}
