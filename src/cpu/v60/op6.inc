/* Copyright (c) Farfetch'd, R. Belmont
 * Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Ported from MAME 0.289's src/devices/cpu/v60/op6.hxx (BSD-3-Clause, copyright Farfetch'd and
 * R. Belmont); see LICENSES/BSD-3-Clause-MAME.txt. Part of v60.inc, which includes it. */
/*
    FULLY TRUSTED
*/

static uint32_t opTB(int reg) /* TRUSTED */
{
	if (v60.reg[reg] == 0)
	{
		PC += (int16_t)OpRead16(PC + 2);
		return 0;
	}

	return 4;
}

static uint32_t opDBGT(int reg) /* TRUSTED */
{
	v60.reg[reg]--;

	NORMALIZEFLAGS();
	if ((v60.reg[reg] != 0) && !((_S ^ _OV) | _Z))
	{
		PC += (int16_t)OpRead16(PC + 2);
		return 0;
	}

	return 4;
}

static uint32_t opDBLE(int reg) /* TRUSTED */
{
	v60.reg[reg]--;

	NORMALIZEFLAGS();
	if ((v60.reg[reg] != 0) && ((_S ^ _OV) | _Z))
	{
		PC += (int16_t)OpRead16(PC + 2);
		return 0;
	}

	return 4;
}


static uint32_t opDBGE(int reg) /* TRUSTED */
{
	v60.reg[reg]--;

	NORMALIZEFLAGS();
	if ((v60.reg[reg] != 0) && !(_S ^ _OV))
	{
		PC += (int16_t)OpRead16(PC + 2);
		return 0;
	}

	return 4;
}

static uint32_t opDBLT(int reg) /* TRUSTED */
{
	v60.reg[reg]--;

	NORMALIZEFLAGS();
	if ((v60.reg[reg] != 0) && (_S ^ _OV))
	{
		PC += (int16_t)OpRead16(PC + 2);
		return 0;
	}

	return 4;
}

static uint32_t opDBH(int reg) /* TRUSTED */
{
	v60.reg[reg]--;

	if ((v60.reg[reg] != 0) && !(_CY | _Z))
	{
		PC += (int16_t)OpRead16(PC + 2);
		return 0;
	}

	return 4;
}

static uint32_t opDBNH(int reg) /* TRUSTED */
{
	v60.reg[reg]--;

	if ((v60.reg[reg] != 0) && (_CY | _Z))
	{
		PC += (int16_t)OpRead16(PC + 2);
		return 0;
	}

	return 4;
}


static uint32_t opDBL(int reg) /* TRUSTED */
{
	v60.reg[reg]--;

	if ((v60.reg[reg] != 0) && (_CY))
	{
		PC += (int16_t)OpRead16(PC + 2);
		return 0;
	}

	return 4;
}

static uint32_t opDBNL(int reg) /* TRUSTED */
{
	v60.reg[reg]--;

	if ((v60.reg[reg] != 0) && !(_CY))
	{
		PC += (int16_t)OpRead16(PC + 2);
		return 0;
	}

	return 4;
}

static uint32_t opDBE(int reg) /* TRUSTED */
{
	v60.reg[reg]--;

	if ((v60.reg[reg] != 0) && (_Z))
	{
		PC += (int16_t)OpRead16(PC + 2);
		return 0;
	}

	return 4;
}

static uint32_t opDBNE(int reg) /* TRUSTED */
{
	v60.reg[reg]--;

	if ((v60.reg[reg] != 0) && !(_Z))
	{
		PC += (int16_t)OpRead16(PC + 2);
		return 0;
	}

	return 4;
}

static uint32_t opDBV(int reg) /* TRUSTED */
{
	v60.reg[reg]--;

	if ((v60.reg[reg] != 0) && (_OV))
	{
		PC += (int16_t)OpRead16(PC + 2);
		return 0;
	}

	return 4;
}

static uint32_t opDBNV(int reg) /* TRUSTED */
{
	v60.reg[reg]--;

	if ((v60.reg[reg] != 0) && !(_OV))
	{
		PC += (int16_t)OpRead16(PC + 2);
		return 0;
	}

	return 4;
}

static uint32_t opDBN(int reg) /* TRUSTED */
{
	v60.reg[reg]--;

	if ((v60.reg[reg] != 0) && (_S))
	{
		PC += (int16_t)OpRead16(PC + 2);
		return 0;
	}

	return 4;
}

static uint32_t opDBP(int reg) /* TRUSTED */
{
	v60.reg[reg]--;

	if ((v60.reg[reg] != 0) && !(_S))
	{
		PC += (int16_t)OpRead16(PC + 2);
		return 0;
	}

	return 4;
}

static uint32_t opDBR(int reg) /* TRUSTED */
{
	v60.reg[reg]--;

	if (v60.reg[reg] != 0)
	{
		PC += (int16_t)OpRead16(PC + 2);
		return 0;
	}

	return 4;
}

static const op6_func s_OpC6Table[8] = /* TRUSTED */
{
	opDBV,
	opDBL,
	opDBE,
	opDBNH,
	opDBN,
	opDBR,
	opDBLT,
	opDBLE
};

static const op6_func s_OpC7Table[8] = /* TRUSTED */
{
	opDBNV,
	opDBNL,
	opDBNE,
	opDBH,
	opDBP,
	opTB,
	opDBGE,
	opDBGT
};


static uint32_t opC6(void) /* TRUSTED */
{
	uint8_t appb = OpRead8(PC + 1);
	return s_OpC6Table[appb >> 5](appb & 0x1f);
}

static uint32_t opC7(void) /* TRUSTED */
{
	uint8_t appb = OpRead8(PC + 1);
	return s_OpC7Table[appb >> 5](appb & 0x1f);
}
