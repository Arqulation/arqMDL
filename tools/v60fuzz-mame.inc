/* Copyright (c) Farfetch'd, R. Belmont
 * Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Instructions as MAME 0.285 (the MAME tools/v60fuzz.lua runs) has them in src/devices/cpu/v60/op12.hxx
 * (BSD-3-Clause, copyright Farfetch'd and R. Belmont; see LICENSES/BSD-3-Clause-MAME.txt), where
 * arqMDL's V60 does otherwise (docs/OPEN-QUESTIONS.md): MUL, SHL and SHA, where the port follows NEC's
 * manual (0.289 has them as 0.285 does), and ADDC and SUBC, which 0.289 corrected. For tools/v60fuzz.c
 * built with -DV60FUZZ_MAME, which runs these in place of the port's so that what is left different
 * from MAME is something else. Where MAME's C shifts by a count past the type's width (undefined),
 * these shift as its x86-64 build does: by the count modulo 32 (modulo 64 for a 64-bit value).
 * Included by src/cpu/v60/v60.inc (V60_EXTRA_OPS), after the instructions. */

#define V60_OP(op) op##Mame

// x86's shifts: the count modulo the register's width.
#define SHL32(v, n) ((uint32_t) (v) << ((n) & 31))
#define SHR32(v, n) ((uint32_t) (v) >> ((n) & 31))
#define SAR32(v, n) ((int32_t) (v) >> ((n) & 31))
#define SHL64(v, n) ((uint64_t) (v) << ((n) & 63))
#define SHR64(v, n) ((uint64_t) (v) >> ((n) & 63))

static uint32_t opMULBMame(void)
{
	uint8_t appb;
	uint32_t tmp;
	F12DecodeOperands(ReadAM, 0, ReadAMAddress, 0);
	F12LOADOP2BYTE();
	tmp = (uint32_t) ((int8_t) appb * (int32_t) (int8_t) v60.op1);
	appb = (uint8_t) tmp;
	_Z = (appb == 0);
	_S = ((appb & 0x80) != 0);
	_OV = ((tmp >> 8) != 0);
	F12STOREOP2BYTE();
	F12END();
}

static uint32_t opMULHMame(void)
{
	uint16_t apph;
	uint32_t tmp;
	F12DecodeOperands(ReadAM, 1, ReadAMAddress, 1);
	F12LOADOP2HALF();
	tmp = (uint32_t) ((int16_t) apph * (int32_t) (int16_t) v60.op1);
	apph = (uint16_t) tmp;
	_Z = (apph == 0);
	_S = ((apph & 0x8000) != 0);
	_OV = ((tmp >> 16) != 0);
	F12STOREOP2HALF();
	F12END();
}

static uint32_t opMULWMame(void)
{
	uint32_t appw;
	uint64_t tmp;
	F12DecodeOperands(ReadAM, 2, ReadAMAddress, 2);
	F12LOADOP2WORD();
	tmp = (uint64_t) mul_32x32(appw, v60.op1);
	appw = (uint32_t) tmp;
	_Z = (appw == 0);
	_S = ((appw & 0x80000000) != 0);
	_OV = ((tmp >> 32) != 0);
	F12STOREOP2WORD();
	F12END();
}

// MAME's SHL: count is an int8_t; a byte or halfword is shifted as an int (32 bits), a word's carry in
// 64 bits.
static inline uint8_t shlCarryMame(uint32_t v, int count, int bits)
{
	if (count > 0)
		return (uint8_t) (bits == 32 ? SHL64(v, count) >> 32 & 1 : SHL32(v, count) >> bits & 1);
	return (uint8_t) (bits == 32 ? SHR64(v, -count - 1) & 1 : SHR32(v, -count - 1) & 1);
}

#define SHL_MAME(app, bits, mask)                     \
	int8_t count = (int8_t) (v60.op1 & 0xFF);         \
	if (count > 0) {                                  \
		_OV = 0;                                      \
		_CY = shlCarryMame((app) & (mask), count, bits); \
		app = SHL32(app, count);                      \
	} else if (count == 0) {                          \
		_CY = _OV = 0;                                \
	} else {                                          \
		_CY = shlCarryMame((app) & (mask), count, bits); \
		_OV = 0;                                      \
		app = SHR32((uint32_t) (app) & (mask), -count); \
	}

static uint32_t opSHLBMame(void)
{
	uint8_t appb;
	F12DecodeOperands(ReadAM, 0, ReadAMAddress, 0);
	F12LOADOP2BYTE();
	{
		SHL_MAME(appb, 8, 0xff)
	}
	SetSZPF_Byte(appb);
	F12STOREOP2BYTE();
	F12END();
}

static uint32_t opSHLHMame(void)
{
	uint16_t apph;
	F12DecodeOperands(ReadAM, 0, ReadAMAddress, 1);
	F12LOADOP2HALF();
	{
		SHL_MAME(apph, 16, 0xffff)
	}
	SetSZPF_Word(apph);
	F12STOREOP2HALF();
	F12END();
}

static uint32_t opSHLWMame(void)
{
	uint32_t appw;
	F12DecodeOperands(ReadAM, 0, ReadAMAddress, 2);
	F12LOADOP2WORD();
	{
		SHL_MAME(appw, 32, 0xffffffffu)
	}
	SetSZPF_Long(appw);
	F12STOREOP2WORD();
	F12END();
}

// MAME's SHA: count is an int8_t, so -(-128) is -128 again; SHIFTLEFT_OV, SHIFTLEFT_CY and
// SHIFTARITHMETICRIGHT_CY as its macros have them.
#define SHA_MAME(app, bits, signedType)                                                      \
	int8_t count = (int8_t) (v60.op1 & 0xFF);                                                \
	if (count == 0) {                                                                        \
		_CY = _OV = 0;                                                                       \
	} else if (count > 0) {                                                                  \
		uint32_t top = count == 32 ? 0xFFFFFFFFu : SHL32(1, count) - 1;                      \
		top = SHL32(top, (bits) - count);                                                    \
		if (((app) >> ((bits) - 1)) & 1)                                                     \
			_OV = (((app) & top) != top);                                                    \
		else                                                                                 \
			_OV = (((app) & top) != 0);                                                      \
		_CY = (uint8_t) (SHR32(app, (bits) - count) & 1);                                    \
		if (count >= (bits))                                                                 \
			app = 0;                                                                         \
		else                                                                                 \
			app = SHL32(app, count);                                                         \
	} else {                                                                                 \
		count = (int8_t) -count;                                                             \
		_OV = 0;                                                                             \
		_CY = (uint8_t) (SHR32(app, count - 1) & 1);                                         \
		if (count >= (bits))                                                                 \
			app = (app >> ((bits) - 1)) & 1 ? (uint32_t) -1 : 0;                             \
		else                                                                                 \
			app = SAR32((signedType) (app), count);                                          \
	}

static uint32_t opSHABMame(void)
{
	uint8_t appb;
	F12DecodeOperands(ReadAM, 0, ReadAMAddress, 0);
	F12LOADOP2BYTE();
	{
		SHA_MAME(appb, 8, int8_t)
	}
	SetSZPF_Byte(appb);
	F12STOREOP2BYTE();
	F12END();
}

static uint32_t opSHAHMame(void)
{
	uint16_t apph;
	F12DecodeOperands(ReadAM, 0, ReadAMAddress, 1);
	F12LOADOP2HALF();
	{
		SHA_MAME(apph, 16, int16_t)
	}
	SetSZPF_Word(apph);
	F12STOREOP2HALF();
	F12END();
}

static uint32_t opSHAWMame(void)
{
	uint32_t appw;
	F12DecodeOperands(ReadAM, 0, ReadAMAddress, 2);
	F12LOADOP2WORD();
	{
		SHA_MAME(appw, 32, int32_t)
	}
	SetSZPF_Long(appw);
	F12STOREOP2WORD();
	F12END();
}


// 0.285's ADDC and SUBC: the carry added to the source first, in the operand's size, and the flags those
// of adding or subtracting that (MAME 0.289's "correction to addc/subc overflow flag calculation"
// computes them from the whole sum, as the port does).
static uint32_t opADDCBMame(void)
{
	uint8_t appb;
	F12DecodeOperands(ReadAM, 0, ReadAMAddress, 0);
	F12LOADOP2BYTE();
	uint8_t const temp = (uint8_t) ((uint8_t) v60.op1 + (_CY ? 1 : 0));
	ADDB(appb, temp, 0);
	F12STOREOP2BYTE();
	F12END();
}

static uint32_t opADDCHMame(void)
{
	uint16_t apph;
	F12DecodeOperands(ReadAM, 1, ReadAMAddress, 1);
	F12LOADOP2HALF();
	uint16_t const temp = (uint16_t) ((uint16_t) v60.op1 + (_CY ? 1 : 0));
	ADDW(apph, temp, 0);
	F12STOREOP2HALF();
	F12END();
}

static uint32_t opADDCWMame(void)
{
	uint32_t appw;
	F12DecodeOperands(ReadAM, 2, ReadAMAddress, 2);
	F12LOADOP2WORD();
	uint32_t const temp = v60.op1 + (_CY ? 1 : 0);
	ADDL(appw, temp, 0);
	F12STOREOP2WORD();
	F12END();
}

static uint32_t opSUBCBMame(void)
{
	uint8_t appb;
	F12DecodeOperands(ReadAM, 0, ReadAMAddress, 0);
	F12LOADOP2BYTE();
	uint8_t const src = (uint8_t) ((uint8_t) v60.op1 + (_CY ? 1 : 0));
	SUBB(appb, src, 0);
	F12STOREOP2BYTE();
	F12END();
}

static uint32_t opSUBCHMame(void)
{
	uint16_t apph;
	F12DecodeOperands(ReadAM, 1, ReadAMAddress, 1);
	F12LOADOP2HALF();
	uint16_t const src = (uint16_t) ((uint16_t) v60.op1 + (_CY ? 1 : 0));
	SUBW(apph, src, 0);
	F12STOREOP2HALF();
	F12END();
}

static uint32_t opSUBCWMame(void)
{
	uint32_t appw;
	F12DecodeOperands(ReadAM, 2, ReadAMAddress, 2);
	F12LOADOP2WORD();
	uint32_t const src = v60.op1 + (_CY ? 1 : 0);
	SUBL(appw, src, 0);
	F12STOREOP2WORD();
	F12END();
}
