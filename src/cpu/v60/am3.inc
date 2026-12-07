/* Copyright (c) Farfetch'd, R. Belmont
 * Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Ported from MAME 0.289's src/devices/cpu/v60/am3.hxx (BSD-3-Clause, copyright Farfetch'd and
 * R. Belmont); see LICENSES/BSD-3-Clause-MAME.txt. Part of v60.inc, which includes it. */
// AM3 Functions (for ReadAM)
// **************************

static uint32_t am3Register(void)
{
	switch (v60.moddim)
	{
	case 0:
		SETREG8(v60.reg[v60.modval & 0x1F], v60.modwritevalb);
		break;
	case 1:
		SETREG16(v60.reg[v60.modval & 0x1F], v60.modwritevalh);
		break;
	case 2:
		v60.reg[v60.modval & 0x1F] = v60.modwritevalw;
		break;
	}

	return 1;
}

static uint32_t am3RegisterIndirect(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(v60.reg[v60.modval & 0x1F], v60.modwritevalb);
		break;
	case 1:
		V60_WRITE16(v60.reg[v60.modval & 0x1F], v60.modwritevalh);
		break;
	case 2:
		V60_WRITE32(v60.reg[v60.modval & 0x1F], v60.modwritevalw);
		break;
	}

	return 1;
}

static uint32_t am3RegisterIndirectIndexed(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(v60.reg[v60.modval2 & 0x1F] + v60.reg[v60.modval & 0x1F], v60.modwritevalb);
		break;
	case 1:
		V60_WRITE16(v60.reg[v60.modval2 & 0x1F] + v60.reg[v60.modval & 0x1F] * 2, v60.modwritevalh);
		break;
	case 2:
		V60_WRITE32(v60.reg[v60.modval2 & 0x1F] + v60.reg[v60.modval & 0x1F] * 4, v60.modwritevalw);
		break;
	}

	return 2;
}

static uint32_t am3Autoincrement(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(v60.reg[v60.modval & 0x1F], v60.modwritevalb);
		v60.reg[v60.modval & 0x1F] += 1;
		break;
	case 1:
		V60_WRITE16(v60.reg[v60.modval & 0x1F], v60.modwritevalh);
		v60.reg[v60.modval & 0x1F] += 2;
		break;
	case 2:
		V60_WRITE32(v60.reg[v60.modval & 0x1F], v60.modwritevalw);
		v60.reg[v60.modval & 0x1F] += 4;
		break;
	}

	return 1;
}

static uint32_t am3Autodecrement(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.reg[v60.modval & 0x1F] -= 1;
		V60_WRITE8(v60.reg[v60.modval & 0x1F], v60.modwritevalb);
		break;
	case 1:
		v60.reg[v60.modval & 0x1F] -= 2;
		V60_WRITE16(v60.reg[v60.modval & 0x1F], v60.modwritevalh);
		break;
	case 2:
		v60.reg[v60.modval & 0x1F] -= 4;
		V60_WRITE32(v60.reg[v60.modval & 0x1F], v60.modwritevalw);
		break;
	}

	return 1;
}

static uint32_t am3Displacement8(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(v60.reg[v60.modval & 0x1F] + (int8_t)OpRead8(v60.modadd + 1), v60.modwritevalb);
		break;
	case 1:
		V60_WRITE16(v60.reg[v60.modval & 0x1F] + (int8_t)OpRead8(v60.modadd + 1), v60.modwritevalh);
		break;
	case 2:
		V60_WRITE32(v60.reg[v60.modval & 0x1F] + (int8_t)OpRead8(v60.modadd + 1), v60.modwritevalw);
		break;
	}

	return 2;
}

static uint32_t am3Displacement16(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(v60.reg[v60.modval & 0x1F] + (int16_t)OpRead16(v60.modadd + 1), v60.modwritevalb);
		break;
	case 1:
		V60_WRITE16(v60.reg[v60.modval & 0x1F] + (int16_t)OpRead16(v60.modadd + 1), v60.modwritevalh);
		break;
	case 2:
		V60_WRITE32(v60.reg[v60.modval & 0x1F] + (int16_t)OpRead16(v60.modadd + 1), v60.modwritevalw);
		break;
	}

	return 3;
}

static uint32_t am3Displacement32(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(v60.reg[v60.modval & 0x1F] + OpRead32(v60.modadd + 1), v60.modwritevalb);
		break;
	case 1:
		V60_WRITE16(v60.reg[v60.modval & 0x1F] + OpRead32(v60.modadd + 1), v60.modwritevalh);
		break;
	case 2:
		V60_WRITE32(v60.reg[v60.modval & 0x1F] + OpRead32(v60.modadd + 1), v60.modwritevalw);
		break;
	}

	return 5;
}


static uint32_t am3DisplacementIndexed8(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(v60.reg[v60.modval2 & 0x1F] + (int8_t)OpRead8(v60.modadd + 2) + v60.reg[v60.modval & 0x1F], v60.modwritevalb);
		break;
	case 1:
		V60_WRITE16(v60.reg[v60.modval2 & 0x1F] + (int8_t)OpRead8(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 2, v60.modwritevalh);
		break;
	case 2:
		V60_WRITE32(v60.reg[v60.modval2 & 0x1F] + (int8_t)OpRead8(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 4, v60.modwritevalw);
		break;
	}

	return 3;
}

static uint32_t am3DisplacementIndexed16(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(v60.reg[v60.modval2 & 0x1F] + (int16_t)OpRead16(v60.modadd + 2) + v60.reg[v60.modval & 0x1F], v60.modwritevalb);
		break;
	case 1:
		V60_WRITE16(v60.reg[v60.modval2 & 0x1F] + (int16_t)OpRead16(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 2, v60.modwritevalh);
		break;
	case 2:
		V60_WRITE32(v60.reg[v60.modval2 & 0x1F] + (int16_t)OpRead16(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 4, v60.modwritevalw);
		break;
	}

	return 4;
}

static uint32_t am3DisplacementIndexed32(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(v60.reg[v60.modval2 & 0x1F] + OpRead32(v60.modadd + 2) + v60.reg[v60.modval & 0x1F], v60.modwritevalb);
		break;
	case 1:
		V60_WRITE16(v60.reg[v60.modval2 & 0x1F] + OpRead32(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 2, v60.modwritevalh);
		break;
	case 2:
		V60_WRITE32(v60.reg[v60.modval2 & 0x1F] + OpRead32(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 4, v60.modwritevalw);
		break;
	}

	return 6;
}


static uint32_t am3PCDisplacement8(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(PC + (int8_t)OpRead8(v60.modadd + 1), v60.modwritevalb);
		break;
	case 1:
		V60_WRITE16(PC + (int8_t)OpRead8(v60.modadd + 1), v60.modwritevalh);
		break;
	case 2:
		V60_WRITE32(PC + (int8_t)OpRead8(v60.modadd + 1), v60.modwritevalw);
		break;
	}

	return 2;
}

static uint32_t am3PCDisplacement16(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(PC + (int16_t)OpRead16(v60.modadd + 1), v60.modwritevalb);
		break;
	case 1:
		V60_WRITE16(PC + (int16_t)OpRead16(v60.modadd + 1), v60.modwritevalh);
		break;
	case 2:
		V60_WRITE32(PC + (int16_t)OpRead16(v60.modadd + 1), v60.modwritevalw);
		break;
	}

	return 3;
}

static uint32_t am3PCDisplacement32(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(PC + OpRead32(v60.modadd + 1), v60.modwritevalb);
		break;
	case 1:
		V60_WRITE16(PC + OpRead32(v60.modadd + 1), v60.modwritevalh);
		break;
	case 2:
		V60_WRITE32(PC + OpRead32(v60.modadd + 1), v60.modwritevalw);
		break;
	}

	return 5;
}

static uint32_t am3PCDisplacementIndexed8(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(PC + (int8_t)OpRead8(v60.modadd + 2) + v60.reg[v60.modval & 0x1F], v60.modwritevalb);
		break;
	case 1:
		V60_WRITE16(PC + (int8_t)OpRead8(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 2, v60.modwritevalh);
		break;
	case 2:
		V60_WRITE32(PC + (int8_t)OpRead8(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 4, v60.modwritevalw);
		break;
	}

	return 3;
}

static uint32_t am3PCDisplacementIndexed16(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(PC + (int16_t)OpRead16(v60.modadd + 2) + v60.reg[v60.modval & 0x1F], v60.modwritevalb);
		break;
	case 1:
		V60_WRITE16(PC + (int16_t)OpRead16(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 2, v60.modwritevalh);
		break;
	case 2:
		V60_WRITE32(PC + (int16_t)OpRead16(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 4, v60.modwritevalw);
		break;
	}

	return 4;
}

static uint32_t am3PCDisplacementIndexed32(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(PC + OpRead32(v60.modadd + 2) + v60.reg[v60.modval & 0x1F], v60.modwritevalb);
		break;
	case 1:
		V60_WRITE16(PC + OpRead32(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 2, v60.modwritevalh);
		break;
	case 2:
		V60_WRITE32(PC + OpRead32(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 4, v60.modwritevalw);
		break;
	}

	return 6;
}

static uint32_t am3DisplacementIndirect8(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(V60_READ32(v60.reg[v60.modval & 0x1F] + (int8_t)OpRead8(v60.modadd + 1)), v60.modwritevalb);
		break;
	case 1:
		V60_WRITE16(V60_READ32(v60.reg[v60.modval & 0x1F] + (int8_t)OpRead8(v60.modadd + 1)), v60.modwritevalh);
		break;
	case 2:
		V60_WRITE32(V60_READ32(v60.reg[v60.modval & 0x1F] + (int8_t)OpRead8(v60.modadd + 1)), v60.modwritevalw);
		break;
	}

	return 2;
}

static uint32_t am3DisplacementIndirect16(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(V60_READ32(v60.reg[v60.modval & 0x1F] + (int16_t)OpRead16(v60.modadd + 1)), v60.modwritevalb);
		break;
	case 1:
		V60_WRITE16(V60_READ32(v60.reg[v60.modval & 0x1F] + (int16_t)OpRead16(v60.modadd + 1)), v60.modwritevalh);
		break;
	case 2:
		V60_WRITE32(V60_READ32(v60.reg[v60.modval & 0x1F] + (int16_t)OpRead16(v60.modadd + 1)), v60.modwritevalw);
		break;
	}

	return 3;
}

static uint32_t am3DisplacementIndirect32(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(V60_READ32(v60.reg[v60.modval & 0x1F] + OpRead32(v60.modadd + 1)), v60.modwritevalb);
		break;
	case 1:
		V60_WRITE16(V60_READ32(v60.reg[v60.modval & 0x1F] + OpRead32(v60.modadd + 1)), v60.modwritevalh);
		break;
	case 2:
		V60_WRITE32(V60_READ32(v60.reg[v60.modval & 0x1F] + OpRead32(v60.modadd + 1)), v60.modwritevalw);
		break;
	}

	return 5;
}


static uint32_t am3DisplacementIndirectIndexed8(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(V60_READ32(v60.reg[v60.modval2 & 0x1F] + (int8_t)OpRead8(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F], v60.modwritevalb);
		break;
	case 1:
		V60_WRITE16(V60_READ32(v60.reg[v60.modval2 & 0x1F] + (int8_t)OpRead8(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 2, v60.modwritevalh);
		break;
	case 2:
		V60_WRITE32(V60_READ32(v60.reg[v60.modval2 & 0x1F] + (int8_t)OpRead8(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 4, v60.modwritevalw);
		break;
	}

	return 3;
}

static uint32_t am3DisplacementIndirectIndexed16(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(V60_READ32(v60.reg[v60.modval2 & 0x1F] + (int16_t)OpRead16(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F], v60.modwritevalb);
		break;
	case 1:
		V60_WRITE16(V60_READ32(v60.reg[v60.modval2 & 0x1F] + (int16_t)OpRead16(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 2, v60.modwritevalh);
		break;
	case 2:
		V60_WRITE32(V60_READ32(v60.reg[v60.modval2 & 0x1F] + (int16_t)OpRead16(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 4, v60.modwritevalw);
		break;
	}

	return 4;
}

static uint32_t am3DisplacementIndirectIndexed32(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(V60_READ32(v60.reg[v60.modval2 & 0x1F] + OpRead32(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F], v60.modwritevalb);
		break;
	case 1:
		V60_WRITE16(V60_READ32(v60.reg[v60.modval2 & 0x1F] + OpRead32(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 2, v60.modwritevalh);
		break;
	case 2:
		V60_WRITE32(V60_READ32(v60.reg[v60.modval2 & 0x1F] + OpRead32(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 4, v60.modwritevalw);
		break;
	}

	return 6;
}

static uint32_t am3PCDisplacementIndirect8(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(V60_READ32(PC + (int8_t)OpRead8(v60.modadd + 1)), v60.modwritevalb);
		break;
	case 1:
		V60_WRITE16(V60_READ32(PC + (int8_t)OpRead8(v60.modadd + 1)), v60.modwritevalh);
		break;
	case 2:
		V60_WRITE32(V60_READ32(PC + (int8_t)OpRead8(v60.modadd + 1)), v60.modwritevalw);
		break;
	}

	return 2;
}

static uint32_t am3PCDisplacementIndirect16(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(V60_READ32(PC + (int16_t)OpRead16(v60.modadd + 1)), v60.modwritevalb);
		break;
	case 1:
		V60_WRITE16(V60_READ32(PC + (int16_t)OpRead16(v60.modadd + 1)), v60.modwritevalh);
		break;
	case 2:
		V60_WRITE32(V60_READ32(PC + (int16_t)OpRead16(v60.modadd + 1)), v60.modwritevalw);
		break;
	}

	return 3;
}

static uint32_t am3PCDisplacementIndirect32(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(V60_READ32(PC + OpRead32(v60.modadd + 1)), v60.modwritevalb);
		break;
	case 1:
		V60_WRITE16(V60_READ32(PC + OpRead32(v60.modadd + 1)), v60.modwritevalh);
		break;
	case 2:
		V60_WRITE32(V60_READ32(PC + OpRead32(v60.modadd + 1)), v60.modwritevalw);
		break;
	}

	return 5;
}


static uint32_t am3PCDisplacementIndirectIndexed8(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(V60_READ32(PC + (int8_t)OpRead8(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F], v60.modwritevalb);
		break;
	case 1:
		V60_WRITE16(V60_READ32(PC + (int8_t)OpRead8(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 2, v60.modwritevalh);
		break;
	case 2:
		V60_WRITE32(V60_READ32(PC + (int8_t)OpRead8(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 4, v60.modwritevalw);
		break;
	}

	return 3;
}

static uint32_t am3PCDisplacementIndirectIndexed16(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(V60_READ32(PC + (int16_t)OpRead16(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F], v60.modwritevalb);
		break;
	case 1:
		V60_WRITE16(V60_READ32(PC + (int16_t)OpRead16(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 2, v60.modwritevalh);
		break;
	case 2:
		V60_WRITE32(V60_READ32(PC + (int16_t)OpRead16(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 4, v60.modwritevalw);
		break;
	}

	return 4;
}

static uint32_t am3PCDisplacementIndirectIndexed32(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(V60_READ32(PC + OpRead32(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F], v60.modwritevalb);
		break;
	case 1:
		V60_WRITE16(V60_READ32(PC + OpRead32(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 2, v60.modwritevalh);
		break;
	case 2:
		V60_WRITE32(V60_READ32(PC + OpRead32(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 4, v60.modwritevalw);
		break;
	}

	return 6;
}


static uint32_t am3DoubleDisplacement8(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(V60_READ32(v60.reg[v60.modval & 0x1F] + (int8_t)OpRead8(v60.modadd + 1)) + (int8_t)OpRead8(v60.modadd + 2), v60.modwritevalb);
		break;
	case 1:
		V60_WRITE16(V60_READ32(v60.reg[v60.modval & 0x1F] + (int8_t)OpRead8(v60.modadd + 1)) + (int8_t)OpRead8(v60.modadd + 2), v60.modwritevalh);
		break;
	case 2:
		V60_WRITE32(V60_READ32(v60.reg[v60.modval & 0x1F] + (int8_t)OpRead8(v60.modadd + 1)) + (int8_t)OpRead8(v60.modadd + 2), v60.modwritevalw);
		break;
	}

	return 3;
}

static uint32_t am3DoubleDisplacement16(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(V60_READ32(v60.reg[v60.modval & 0x1F] + (int16_t)OpRead16(v60.modadd + 1)) + (int16_t)OpRead16(v60.modadd + 3), v60.modwritevalb);
		break;
	case 1:
		V60_WRITE16(V60_READ32(v60.reg[v60.modval & 0x1F] + (int16_t)OpRead16(v60.modadd + 1)) + (int16_t)OpRead16(v60.modadd + 3), v60.modwritevalh);
		break;
	case 2:
		V60_WRITE32(V60_READ32(v60.reg[v60.modval & 0x1F] + (int16_t)OpRead16(v60.modadd + 1)) + (int16_t)OpRead16(v60.modadd + 3), v60.modwritevalw);
		break;
	}

	return 5;
}

static uint32_t am3DoubleDisplacement32(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(V60_READ32(v60.reg[v60.modval & 0x1F] + OpRead32(v60.modadd + 1)) + OpRead32(v60.modadd + 5), v60.modwritevalb);
		break;
	case 1:
		V60_WRITE16(V60_READ32(v60.reg[v60.modval & 0x1F] + OpRead32(v60.modadd + 1)) + OpRead32(v60.modadd + 5), v60.modwritevalh);
		break;
	case 2:
		V60_WRITE32(V60_READ32(v60.reg[v60.modval & 0x1F] + OpRead32(v60.modadd + 1)) + OpRead32(v60.modadd + 5), v60.modwritevalw);
		break;
	}

	return 9;
}


static uint32_t am3PCDoubleDisplacement8(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(V60_READ32(PC + (int8_t)OpRead8(v60.modadd + 1)) + (int8_t)OpRead8(v60.modadd + 2), v60.modwritevalb);
		break;
	case 1:
		V60_WRITE16(V60_READ32(PC + (int8_t)OpRead8(v60.modadd + 1)) + (int8_t)OpRead8(v60.modadd + 2), v60.modwritevalh);
		break;
	case 2:
		V60_WRITE32(V60_READ32(PC + (int8_t)OpRead8(v60.modadd + 1)) + (int8_t)OpRead8(v60.modadd + 2), v60.modwritevalw);
		break;
	}

	return 3;
}

static uint32_t am3PCDoubleDisplacement16(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(V60_READ32(PC + (int16_t)OpRead16(v60.modadd + 1)) + (int16_t)OpRead16(v60.modadd + 3), v60.modwritevalb);
		break;
	case 1:
		V60_WRITE16(V60_READ32(PC + (int16_t)OpRead16(v60.modadd + 1)) + (int16_t)OpRead16(v60.modadd + 3), v60.modwritevalh);
		break;
	case 2:
		V60_WRITE32(V60_READ32(PC + (int16_t)OpRead16(v60.modadd + 1)) + (int16_t)OpRead16(v60.modadd + 3), v60.modwritevalw);
		break;
	}

	return 5;
}

static uint32_t am3PCDoubleDisplacement32(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(V60_READ32(PC + OpRead32(v60.modadd + 1)) + OpRead32(v60.modadd + 5), v60.modwritevalb);
		break;
	case 1:
		V60_WRITE16(V60_READ32(PC + OpRead32(v60.modadd + 1)) + OpRead32(v60.modadd + 5), v60.modwritevalh);
		break;
	case 2:
		V60_WRITE32(V60_READ32(PC + OpRead32(v60.modadd + 1)) + OpRead32(v60.modadd + 5), v60.modwritevalw);
		break;
	}

	return 9;
}

static uint32_t am3DirectAddress(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(OpRead32(v60.modadd + 1), v60.modwritevalb);
		break;
	case 1:
		V60_WRITE16(OpRead32(v60.modadd + 1), v60.modwritevalh);
		break;
	case 2:
		V60_WRITE32(OpRead32(v60.modadd + 1), v60.modwritevalw);
		break;
	}

	return 5;
}

static uint32_t am3DirectAddressIndexed(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(OpRead32(v60.modadd + 2) + v60.reg[v60.modval & 0x1F], v60.modwritevalb);
		break;
	case 1:
		V60_WRITE16(OpRead32(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 2, v60.modwritevalh);
		break;
	case 2:
		V60_WRITE32(OpRead32(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 4, v60.modwritevalw);
		break;
	}

	return 6;
}

static uint32_t am3DirectAddressDeferred(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(V60_READ32(OpRead32(v60.modadd + 1)), v60.modwritevalb);
		break;
	case 1:
		V60_WRITE16(V60_READ32(OpRead32(v60.modadd + 1)), v60.modwritevalh);
		break;
	case 2:
		V60_WRITE32(V60_READ32(OpRead32(v60.modadd + 1)), v60.modwritevalw);
		break;
	}

	return 5;
}

static uint32_t am3DirectAddressDeferredIndexed(void)
{
	switch (v60.moddim)
	{
	case 0:
		V60_WRITE8(V60_READ32(OpRead32(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F], v60.modwritevalb);
		break;
	case 1:
		V60_WRITE16(V60_READ32(OpRead32(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F], v60.modwritevalh);
		break;
	case 2:
		V60_WRITE32(V60_READ32(OpRead32(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F], v60.modwritevalw);
		break;
	}

	return 6;
}

static uint32_t am3Immediate(void)
{
	V60_FATAL("CPU - AM3 - IMM (PC=%06x)\n", PC);
}

static uint32_t am3ImmediateQuick(void)
{
	V60_FATAL("CPU - AM3 - IMMQ (PC=%06x)\n", PC);
}



// AM3 Tables (for ReadAMAddress)
// ******************************

static uint32_t am3Error1(void)
{
	V60_FATAL("CPU - AM3 - 1 (PC=%06x)\n", PC);
}

static uint32_t am3Error2(void)
{
	V60_FATAL("CPU - AM3 - 2 (PC=%06x)\n", PC);
}

static uint32_t am3Error3(void)
{
	V60_FATAL("CPU - AM3 - 3 (PC=%06x)\n", PC);
}

static uint32_t am3Error4(void)
{
	V60_FATAL("CPU - AM3 - 4 (PC=%06x)\n", PC);
}

static uint32_t am3Error5(void)
{
	V60_FATAL("CPU - AM3 - 5 (PC=%06x)\n", PC);
}

static const am_func s_AMTable3_G7a[16] =
{
	am3PCDisplacementIndexed8,
	am3PCDisplacementIndexed16,
	am3PCDisplacementIndexed32,
	am3DirectAddressIndexed,
	am3Error5,
	am3Error5,
	am3Error5,
	am3Error5,
	am3PCDisplacementIndirectIndexed8,
	am3PCDisplacementIndirectIndexed16,
	am3PCDisplacementIndirectIndexed32,
	am3DirectAddressDeferredIndexed,
	am3Error5,
	am3Error5,
	am3Error5,
	am3Error5
};

static uint32_t am3Group7a(void)
{
	if (!(v60.modval2 & 0x10))
		return am3Error4();

	return s_AMTable3_G7a[v60.modval2 & 0xF]();
}

static const am_func s_AMTable3_G7[32] =
{
	am3ImmediateQuick,
	am3ImmediateQuick,
	am3ImmediateQuick,
	am3ImmediateQuick,
	am3ImmediateQuick,
	am3ImmediateQuick,
	am3ImmediateQuick,
	am3ImmediateQuick,
	am3ImmediateQuick,
	am3ImmediateQuick,
	am3ImmediateQuick,
	am3ImmediateQuick,
	am3ImmediateQuick,
	am3ImmediateQuick,
	am3ImmediateQuick,
	am3ImmediateQuick,
	am3PCDisplacement8,
	am3PCDisplacement16,
	am3PCDisplacement32,
	am3DirectAddress,
	am3Immediate,
	am3Error2,
	am3Error2,
	am3Error2,
	am3PCDisplacementIndirect8,
	am3PCDisplacementIndirect16,
	am3PCDisplacementIndirect32,
	am3DirectAddressDeferred,
	am3PCDoubleDisplacement8,
	am3PCDoubleDisplacement16,
	am3PCDoubleDisplacement32,
	am3Error2
};

static const am_func s_AMTable3_G6[8] =
{
	am3DisplacementIndexed8,
	am3DisplacementIndexed16,
	am3DisplacementIndexed32,
	am3RegisterIndirectIndexed,
	am3DisplacementIndirectIndexed8,
	am3DisplacementIndirectIndexed16,
	am3DisplacementIndirectIndexed32,
	am3Group7a
};




static uint32_t am3Group6(void)
{
	v60.modval2 = OpRead8(v60.modadd + 1);
	return s_AMTable3_G6[v60.modval2 >> 5]();
}


static uint32_t am3Group7(void)
{
	return s_AMTable3_G7[v60.modval & 0x1F]();
}



static const am_func s_AMTable3[2][8] =
{
	{
		am3Displacement8,
		am3Displacement16,
		am3Displacement32,
		am3RegisterIndirect,
		am3DisplacementIndirect8,
		am3DisplacementIndirect16,
		am3DisplacementIndirect32,
		am3Group7
	},

	{
		am3DoubleDisplacement8,
		am3DoubleDisplacement16,
		am3DoubleDisplacement32,
		am3Register,
		am3Autoincrement,
		am3Autodecrement,
		am3Group6,
		am3Error1
	}
};
