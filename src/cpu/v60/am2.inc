/* Copyright (c) Farfetch'd, R. Belmont
 * Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Ported from MAME 0.289's src/devices/cpu/v60/am2.hxx (BSD-3-Clause, copyright Farfetch'd and
 * R. Belmont); see LICENSES/BSD-3-Clause-MAME.txt. Part of v60.inc, which includes it. */
// AM2 Functions (for ReadAMAddress)
// *********************************

static uint32_t am2Register(void)
{
	v60.amflag = 1;
	v60.amout = v60.modval & 0x1F;
	return 1;
}

static uint32_t am2RegisterIndirect(void)
{
	v60.amflag = 0;
	v60.amout = v60.reg[v60.modval & 0x1F];
	return 1;
}

static uint32_t bam2RegisterIndirect(void)
{
	v60.amflag = 0;
	v60.amout = v60.reg[v60.modval & 0x1F];
	v60.bamoffset = 0;
	return 1;
}

static uint32_t am2RegisterIndirectIndexed(void)
{
	v60.amflag = 0;

	switch (v60.moddim)
	{
	case 0:
		v60.amout = v60.reg[v60.modval2 & 0x1F] + v60.reg[v60.modval & 0x1F];
		break;
	case 1:
		v60.amout = v60.reg[v60.modval2 & 0x1F] + v60.reg[v60.modval & 0x1F] * 2;
		break;
	case 2:
		v60.amout = v60.reg[v60.modval2 & 0x1F] + v60.reg[v60.modval & 0x1F] * 4;
		break;
	case 3:
		v60.amout = v60.reg[v60.modval2 & 0x1F] + v60.reg[v60.modval & 0x1F] * 8;
		break;
	}

	return 2;
}

static uint32_t bam2RegisterIndirectIndexed(void)
{
	v60.amflag = 0;
	v60.amout = v60.reg[v60.modval2 & 0x1F];
	v60.bamoffset = v60.reg[v60.modval & 0x1F];
	return 2;
}

static uint32_t am2Autoincrement(void)
{
	v60.amflag = 0;
	v60.amout = v60.reg[v60.modval & 0x1F];

	switch (v60.moddim)
	{
	case 0:
		v60.reg[v60.modval & 0x1F] += 1;
		break;
	case 1:
		v60.reg[v60.modval & 0x1F] += 2;
		break;
	case 2:
		v60.reg[v60.modval & 0x1F] += 4;
		break;
	case 3:
		v60.reg[v60.modval & 0x1F] += 8;
		break;
	}

	return 1;
}

static uint32_t bam2Autoincrement(void)
{
	v60.amflag = 0;
	v60.amout = v60.reg[v60.modval & 0x1F];
	v60.bamoffset = 0;

	switch (v60.moddim)
	{
	case 10:
		v60.reg[v60.modval & 0x1F] +=1;
		break;
	case 11:
		v60.reg[v60.modval & 0x1F] +=4;
		break;
	default:
		V60_FATAL("CPU - AM2 - 7 (t0 PC=%x)\n", PC);
		break;
	}

	return 1;
}

static uint32_t am2Autodecrement(void)
{
	v60.amflag = 0;

	switch (v60.moddim)
	{
	case 0:
		v60.reg[v60.modval & 0x1F] -= 1;
		break;
	case 1:
		v60.reg[v60.modval & 0x1F] -= 2;
		break;
	case 2:
		v60.reg[v60.modval & 0x1F] -= 4;
		break;
	case 3:
		v60.reg[v60.modval & 0x1F] -= 8;
		break;
	}

	v60.amout = v60.reg[v60.modval & 0x1F];
	return 1;
}

static uint32_t bam2Autodecrement(void)
{
	v60.amflag = 0;
	v60.bamoffset = 0;

	switch (v60.moddim)
	{
	case 10:
		v60.reg[v60.modval & 0x1F]-=1;
		break;
	case 11:
		v60.reg[v60.modval & 0x1F]-=4;
		break;
	default:
		V60_FATAL("CPU - BAM2 - 7 (PC=%06x)\n", PC);
		break;
	}

	v60.amout = v60.reg[v60.modval & 0x1F];
	return 1;
}


static uint32_t am2Displacement8(void)
{
	v60.amflag = 0;
	v60.amout = v60.reg[v60.modval & 0x1F] + (int8_t)OpRead8(v60.modadd + 1);

	return 2;
}

static uint32_t bam2Displacement8(void)
{
	v60.amflag = 0;
	v60.amout = v60.reg[v60.modval & 0x1F];
	v60.bamoffset = (int8_t)OpRead8(v60.modadd + 1);

	return 2;
}

static uint32_t am2Displacement16(void)
{
	v60.amflag = 0;
	v60.amout = v60.reg[v60.modval & 0x1F] + (int16_t)OpRead16(v60.modadd + 1);

	return 3;
}

static uint32_t bam2Displacement16(void)
{
	v60.amflag = 0;
	v60.amout = v60.reg[v60.modval & 0x1F];
	v60.bamoffset = (int16_t)OpRead16(v60.modadd + 1);

	return 3;
}

static uint32_t am2Displacement32(void)
{
	v60.amflag = 0;
	v60.amout = v60.reg[v60.modval & 0x1F] + OpRead32(v60.modadd + 1);

	return 5;
}

static uint32_t bam2Displacement32(void)
{
	v60.amflag = 0;
	v60.amout = v60.reg[v60.modval & 0x1F];
	v60.bamoffset = OpRead32(v60.modadd + 1);

	return 5;
}

static uint32_t am2DisplacementIndexed8(void)
{
	v60.amflag = 0;

	switch (v60.moddim)
	{
	case 0:
		v60.amout = v60.reg[v60.modval2 & 0x1F] + (int8_t)OpRead8(v60.modadd + 2) + v60.reg[v60.modval & 0x1F];
		break;
	case 1:
		v60.amout = v60.reg[v60.modval2 & 0x1F] + (int8_t)OpRead8(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 2;
		break;
	case 2:
		v60.amout = v60.reg[v60.modval2 & 0x1F] + (int8_t)OpRead8(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 4;
		break;
	case 3:
		v60.amout = v60.reg[v60.modval2 & 0x1F] + (int8_t)OpRead8(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 8;
		break;
	}

	return 3;
}

static uint32_t bam2DisplacementIndexed8(void)
{
	v60.amflag = 0;
	v60.amout = v60.reg[v60.modval2 & 0x1F] + (int8_t)OpRead8(v60.modadd + 2);
	v60.bamoffset = v60.reg[v60.modval & 0x1F];

	return 3;
}

static uint32_t am2DisplacementIndexed16(void)
{
	v60.amflag = 0;

	switch (v60.moddim)
	{
	case 0:
		v60.amout = v60.reg[v60.modval2 & 0x1F] + (int16_t)OpRead16(v60.modadd + 2) + v60.reg[v60.modval & 0x1F];
		break;
	case 1:
		v60.amout = v60.reg[v60.modval2 & 0x1F] + (int16_t)OpRead16(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 2;
		break;
	case 2:
		v60.amout = v60.reg[v60.modval2 & 0x1F] + (int16_t)OpRead16(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 4;
		break;
	case 3:
		v60.amout = v60.reg[v60.modval2 & 0x1F] + (int16_t)OpRead16(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 8;
		break;
	}

	return 4;
}

static uint32_t bam2DisplacementIndexed16(void)
{
	v60.amflag = 0;
	v60.amout = v60.reg[v60.modval2 & 0x1F] + (int16_t)OpRead16(v60.modadd + 2);
	v60.bamoffset = v60.reg[v60.modval & 0x1F];

	return 4;
}

static uint32_t am2DisplacementIndexed32(void)
{
	v60.amflag = 0;

	switch (v60.moddim)
	{
	case 0:
		v60.amout = v60.reg[v60.modval2 & 0x1F] + OpRead32(v60.modadd + 2) + v60.reg[v60.modval & 0x1F];
		break;
	case 1:
		v60.amout = v60.reg[v60.modval2 & 0x1F] + OpRead32(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 2;
		break;
	case 2:
		v60.amout = v60.reg[v60.modval2 & 0x1F] + OpRead32(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 4;
		break;
	case 3:
		v60.amout = v60.reg[v60.modval2 & 0x1F] + OpRead32(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 8;
		break;
	}

	return 6;
}

static uint32_t bam2DisplacementIndexed32(void)
{
	v60.amflag = 0;
	v60.amout = v60.reg[v60.modval2 & 0x1F] + OpRead32(v60.modadd + 2);
	v60.bamoffset = v60.reg[v60.modval & 0x1F];

	return 6;
}

static uint32_t am2PCDisplacement8(void)
{
	v60.amflag = 0;
	v60.amout = PC + (int8_t)OpRead8(v60.modadd + 1);

	return 2;
}

static uint32_t bam2PCDisplacement8(void)
{
	v60.amflag = 0;
	v60.amout = PC;
	v60.bamoffset = (int8_t)OpRead8(v60.modadd + 1);

	return 2;
}

static uint32_t am2PCDisplacement16(void)
{
	v60.amflag = 0;
	v60.amout = PC + (int16_t)OpRead16(v60.modadd + 1);

	return 3;
}

static uint32_t bam2PCDisplacement16(void)
{
	v60.amflag = 0;
	v60.amout = PC;
	v60.bamoffset = (int16_t)OpRead16(v60.modadd + 1);

	return 3;
}

static uint32_t am2PCDisplacement32(void)
{
	v60.amflag = 0;
	v60.amout = PC + OpRead32(v60.modadd + 1);

	return 5;
}

static uint32_t bam2PCDisplacement32(void)
{
	v60.amflag = 0;
	v60.amout = PC;
	v60.bamoffset = OpRead32(v60.modadd + 1);

	return 5;
}


static uint32_t am2PCDisplacementIndexed8(void)
{
	v60.amflag = 0;

	switch (v60.moddim)
	{
	case 0:
		v60.amout = PC + (int8_t)OpRead8(v60.modadd + 2) + v60.reg[v60.modval & 0x1F];
		break;
	case 1:
		v60.amout = PC + (int8_t)OpRead8(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 2;
		break;
	case 2:
		v60.amout = PC + (int8_t)OpRead8(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 4;
		break;
	case 3:
		v60.amout = PC + (int8_t)OpRead8(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 8;
		break;
	}

	return 3;
}

static uint32_t bam2PCDisplacementIndexed8(void)
{
	v60.amflag = 0;
	v60.amout = PC + (int8_t)OpRead8(v60.modadd + 2);
	v60.bamoffset = v60.reg[v60.modval & 0x1F];

	return 3;
}

static uint32_t am2PCDisplacementIndexed16(void)
{
	v60.amflag = 0;

	switch (v60.moddim)
	{
	case 0:
		v60.amout = PC + (int16_t)OpRead16(v60.modadd + 2) + v60.reg[v60.modval & 0x1F];
		break;
	case 1:
		v60.amout = PC + (int16_t)OpRead16(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 2;
		break;
	case 2:
		v60.amout = PC + (int16_t)OpRead16(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 4;
		break;
	case 3:
		v60.amout = PC + (int16_t)OpRead16(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 8;
		break;
	}

	return 4;
}

static uint32_t bam2PCDisplacementIndexed16(void)
{
	v60.amflag = 0;
	v60.amout = PC + (int16_t)OpRead16(v60.modadd + 2);
	v60.bamoffset = v60.reg[v60.modval & 0x1F];

	return 4;
}

static uint32_t am2PCDisplacementIndexed32(void)
{
	v60.amflag = 0;

	switch (v60.moddim)
	{
	case 0:
		v60.amout = PC + OpRead32(v60.modadd + 2) + v60.reg[v60.modval & 0x1F];
		break;
	case 1:
		v60.amout = PC + OpRead32(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 2;
		break;
	case 2:
		v60.amout = PC + OpRead32(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 4;
		break;
	case 3:
		v60.amout = PC + OpRead32(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 8;
		break;
	}

	return 6;
}

static uint32_t bam2PCDisplacementIndexed32(void)
{
	v60.amflag = 0;
	v60.amout = PC + OpRead32(v60.modadd + 2);
	v60.bamoffset = v60.reg[v60.modval & 0x1F];

	return 6;
}

static uint32_t am2DisplacementIndirect8(void)
{
	v60.amflag = 0;
	v60.amout = V60_READ32(v60.reg[v60.modval & 0x1F] + (int8_t)OpRead8(v60.modadd + 1));

	return 2;
}

static uint32_t bam2DisplacementIndirect8(void)
{
	v60.amflag = 0;
	v60.amout = V60_READ32(v60.reg[v60.modval & 0x1F] + (int8_t)OpRead8(v60.modadd + 1));
	v60.bamoffset = 0;
	return 2;
}

static uint32_t am2DisplacementIndirect16(void)
{
	v60.amflag = 0;
	v60.amout = V60_READ32(v60.reg[v60.modval & 0x1F] + (int16_t)OpRead16(v60.modadd + 1));

	return 3;
}

static uint32_t bam2DisplacementIndirect16(void)
{
	v60.amflag = 0;
	v60.amout = V60_READ32(v60.reg[v60.modval & 0x1F] + (int16_t)OpRead16(v60.modadd + 1));
	v60.bamoffset = 0;
	return 3;
}

static uint32_t am2DisplacementIndirect32(void)
{
	v60.amflag = 0;
	v60.amout = V60_READ32(v60.reg[v60.modval & 0x1F] + OpRead32(v60.modadd + 1));

	return 5;
}

static uint32_t bam2DisplacementIndirect32(void)
{
	v60.amflag = 0;
	v60.amout = V60_READ32(v60.reg[v60.modval & 0x1F] + OpRead32(v60.modadd + 1));
	v60.bamoffset = 0;

	return 5;
}

static uint32_t am2DisplacementIndirectIndexed8(void)
{
	v60.amflag = 0;

	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ32(v60.reg[v60.modval2 & 0x1F] + (int8_t)OpRead8(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F];
		break;
	case 1:
		v60.amout = V60_READ32(v60.reg[v60.modval2 & 0x1F] + (int8_t)OpRead8(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 2;
		break;
	case 2:
		v60.amout = V60_READ32(v60.reg[v60.modval2 & 0x1F] + (int8_t)OpRead8(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 4;
		break;
	case 3:
		v60.amout = V60_READ32(v60.reg[v60.modval2 & 0x1F] + (int8_t)OpRead8(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 8;
		break;
	}

	return 3;
}

static uint32_t bam2DisplacementIndirectIndexed8(void)
{
	v60.amflag = 0;
	v60.amout = V60_READ32(v60.reg[v60.modval2 & 0x1F] + (int8_t)OpRead8(v60.modadd + 2));
	v60.bamoffset = v60.reg[v60.modval & 0x1F];

	return 3;
}

static uint32_t am2DisplacementIndirectIndexed16(void)
{
	v60.amflag = 0;

	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ32(v60.reg[v60.modval2 & 0x1F] + (int16_t)OpRead16(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F];
		break;
	case 1:
		v60.amout = V60_READ32(v60.reg[v60.modval2 & 0x1F] + (int16_t)OpRead16(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 2;
		break;
	case 2:
		v60.amout = V60_READ32(v60.reg[v60.modval2 & 0x1F] + (int16_t)OpRead16(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 4;
		break;
	case 3:
		v60.amout = V60_READ32(v60.reg[v60.modval2 & 0x1F] + (int16_t)OpRead16(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 8;
		break;
	}

	return 4;
}

static uint32_t bam2DisplacementIndirectIndexed16(void)
{
	v60.amflag = 0;
	v60.amout = V60_READ32(v60.reg[v60.modval2 & 0x1F] + (int16_t)OpRead16(v60.modadd + 2));
	v60.bamoffset = v60.reg[v60.modval & 0x1F];

	return 4;
}

static uint32_t am2DisplacementIndirectIndexed32(void)
{
	v60.amflag = 0;

	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ32(v60.reg[v60.modval2 & 0x1F] + OpRead32(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F];
		break;
	case 1:
		v60.amout = V60_READ32(v60.reg[v60.modval2 & 0x1F] + OpRead32(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 2;
		break;
	case 2:
		v60.amout = V60_READ32(v60.reg[v60.modval2 & 0x1F] + OpRead32(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 4;
		break;
	case 3:
		v60.amout = V60_READ32(v60.reg[v60.modval2 & 0x1F] + OpRead32(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 8;
		break;
	}

	return 6;
}

static uint32_t bam2DisplacementIndirectIndexed32(void)
{
	v60.amflag = 0;
	v60.amout = V60_READ32(v60.reg[v60.modval2 & 0x1F] + OpRead32(v60.modadd + 2));
	v60.bamoffset = v60.reg[v60.modval & 0x1F];

	return 6;
}

static uint32_t am2PCDisplacementIndirect8(void)
{
	v60.amflag = 0;
	v60.amout = V60_READ32(PC + (int8_t)OpRead8(v60.modadd + 1));

	return 2;
}

static uint32_t bam2PCDisplacementIndirect8(void)
{
	v60.amflag = 0;
	v60.amout = V60_READ32(PC + (int8_t)OpRead8(v60.modadd + 1));
	v60.bamoffset = 0;

	return 2;
}

static uint32_t am2PCDisplacementIndirect16(void)
{
	v60.amflag = 0;
	v60.amout = V60_READ32(PC + (int16_t)OpRead16(v60.modadd + 1));

	return 3;
}

static uint32_t bam2PCDisplacementIndirect16(void)
{
	v60.amflag = 0;
	v60.amout = V60_READ32(PC + (int16_t)OpRead16(v60.modadd + 1));
	v60.bamoffset = 0;

	return 3;
}

static uint32_t am2PCDisplacementIndirect32(void)
{
	v60.amflag = 0;
	v60.amout = V60_READ32(PC + OpRead32(v60.modadd + 1));

	return 5;
}

static uint32_t bam2PCDisplacementIndirect32(void)
{
	v60.amflag = 0;
	v60.amout = V60_READ32(PC + OpRead32(v60.modadd + 1));
	v60.bamoffset = 0;

	return 5;
}

static uint32_t am2PCDisplacementIndirectIndexed8(void)
{
	v60.amflag = 0;

	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ32(PC + (int8_t)OpRead8(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F];
		break;
	case 1:
		v60.amout = V60_READ32(PC + (int8_t)OpRead8(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 2;
		break;
	case 2:
		v60.amout = V60_READ32(PC + (int8_t)OpRead8(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 4;
		break;
	case 3:
		v60.amout = V60_READ32(PC + (int8_t)OpRead8(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 8;
		break;
	}

	return 3;
}

static uint32_t bam2PCDisplacementIndirectIndexed8(void)
{
	v60.amflag = 0;
	v60.amout = V60_READ32(PC + (int8_t)OpRead8(v60.modadd + 2));
	v60.bamoffset = v60.reg[v60.modval & 0x1F];

	return 3;
}

static uint32_t am2PCDisplacementIndirectIndexed16(void)
{
	v60.amflag = 0;

	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ32(PC + (int16_t)OpRead16(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F];
		break;
	case 1:
		v60.amout = V60_READ32(PC + (int16_t)OpRead16(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 2;
		break;
	case 2:
		v60.amout = V60_READ32(PC + (int16_t)OpRead16(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 4;
		break;
	case 3:
		v60.amout = V60_READ32(PC + (int16_t)OpRead16(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 8;
		break;
	}

	return 4;
}


static uint32_t bam2PCDisplacementIndirectIndexed16(void)
{
	v60.amflag = 0;
	v60.amout = V60_READ32(PC + (int16_t)OpRead16(v60.modadd + 2));
	v60.bamoffset = v60.reg[v60.modval & 0x1F];

	return 4;
}


static uint32_t am2PCDisplacementIndirectIndexed32(void)
{
	v60.amflag = 0;

	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ32(PC + OpRead32(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F];
		break;
	case 1:
		v60.amout = V60_READ32(PC + OpRead32(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 2;
		break;
	case 2:
		v60.amout = V60_READ32(PC + OpRead32(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 4;
		break;
	case 3:
		v60.amout = V60_READ32(PC + OpRead32(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 8;
		break;
	}

	return 6;
}

static uint32_t bam2PCDisplacementIndirectIndexed32(void)
{
	v60.amflag = 0;
	v60.amout = V60_READ32(PC + OpRead32(v60.modadd + 2));
	v60.bamoffset = v60.reg[v60.modval & 0x1F];

	return 6;
}

static uint32_t am2DoubleDisplacement8(void)
{
	v60.amflag = 0;
	v60.amout = V60_READ32(v60.reg[v60.modval & 0x1F] + (int8_t)OpRead8(v60.modadd + 1)) + (int8_t)OpRead8(v60.modadd + 2);

	return 3;
}

static uint32_t bam2DoubleDisplacement8(void)
{
	v60.amflag = 0;
	v60.amout = V60_READ32(v60.reg[v60.modval & 0x1F] + (int8_t)OpRead8(v60.modadd + 1));
	v60.bamoffset = (int8_t)OpRead8(v60.modadd + 2);

	return 3;
}

static uint32_t am2DoubleDisplacement16(void)
{
	v60.amflag = 0;
	v60.amout = V60_READ32(v60.reg[v60.modval & 0x1F] + (int16_t)OpRead16(v60.modadd + 1)) + (int16_t)OpRead16(v60.modadd + 3);

	return 5;
}

static uint32_t bam2DoubleDisplacement16(void)
{
	v60.amflag = 0;
	v60.amout = V60_READ32(v60.reg[v60.modval & 0x1F] + (int16_t)OpRead16(v60.modadd + 1));
	v60.bamoffset = (int8_t)OpRead8(v60.modadd + 3);

	return 5;
}

static uint32_t am2DoubleDisplacement32(void)
{
	v60.amflag = 0;
	v60.amout = V60_READ32(v60.reg[v60.modval & 0x1F] + OpRead32(v60.modadd + 1)) + OpRead32(v60.modadd + 5);

	return 9;
}

static uint32_t bam2DoubleDisplacement32(void)
{
	v60.amflag = 0;
	v60.amout = V60_READ32(v60.reg[v60.modval & 0x1F] + OpRead32(v60.modadd + 1));
	v60.bamoffset = OpRead32(v60.modadd + 5);

	return 9;
}


static uint32_t am2PCDoubleDisplacement8(void)
{
	v60.amflag = 0;
	v60.amout = V60_READ32(PC + (int8_t)OpRead8(v60.modadd + 1)) + (int8_t)OpRead8(v60.modadd + 2);

	return 3;
}

static uint32_t bam2PCDoubleDisplacement8(void)
{
	v60.amflag = 0;
	v60.amout = V60_READ32(PC + (int8_t)OpRead8(v60.modadd + 1));
	v60.bamoffset = (int8_t)OpRead8(v60.modadd + 2);

	return 3;
}

static uint32_t am2PCDoubleDisplacement16(void)
{
	v60.amflag = 0;
	v60.amout = V60_READ32(PC + (int16_t)OpRead16(v60.modadd + 1)) + (int16_t)OpRead16(v60.modadd + 3);

	return 5;
}

static uint32_t bam2PCDoubleDisplacement16(void)
{
	v60.amflag = 0;
	v60.amout = V60_READ32(PC + (int16_t)OpRead16(v60.modadd + 1));
	v60.bamoffset = (int8_t)OpRead8(v60.modadd + 3);

	return 5;
}

static uint32_t am2PCDoubleDisplacement32(void)
{
	v60.amflag = 0;
	v60.amout = V60_READ32(PC + OpRead32(v60.modadd + 1)) + OpRead32(v60.modadd + 5);

	return 9;
}

static uint32_t bam2PCDoubleDisplacement32(void)
{
	v60.amflag = 0;
	v60.amout = V60_READ32(PC + OpRead32(v60.modadd + 1));
	v60.bamoffset = OpRead32(v60.modadd + 5);

	return 9;
}

static uint32_t am2DirectAddress(void)
{
	v60.amflag = 0;
	v60.amout = OpRead32(v60.modadd + 1);

	return 5;
}

static uint32_t bam2DirectAddress(void)
{
	v60.amflag = 0;
	v60.amout = OpRead32(v60.modadd + 1);
	v60.bamoffset = 0;

	return 5;
}

static uint32_t am2DirectAddressIndexed(void)
{
	v60.amflag = 0;

	switch (v60.moddim)
	{
	case 0:
		v60.amout = OpRead32(v60.modadd + 2) + v60.reg[v60.modval & 0x1F];
		break;
	case 1:
		v60.amout = OpRead32(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 2;
		break;
	case 2:
		v60.amout = OpRead32(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 4;
		break;
	case 3:
		v60.amout = OpRead32(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 8;
		break;
	}

	return 6;
}

static uint32_t bam2DirectAddressIndexed(void)
{
	v60.amflag = 0;
	v60.amout = OpRead32(v60.modadd + 2);
	v60.bamoffset = v60.reg[v60.modval & 0x1F];

	return 6;
}

static uint32_t am2DirectAddressDeferred(void)
{
	v60.amflag = 0;
	v60.amout = V60_READ32(OpRead32(v60.modadd + 1));

	return 5;
}

static uint32_t bam2DirectAddressDeferred(void)
{
	v60.amflag = 0;
	v60.amout = V60_READ32(OpRead32(v60.modadd + 1));
	v60.bamoffset = 0;

	return 5;
}

static uint32_t am2DirectAddressDeferredIndexed(void)
{
	v60.amflag = 0;

	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ32(OpRead32(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F];
		break;
	case 1:
		v60.amout = V60_READ32(OpRead32(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 2;
		break;
	case 2:
		v60.amout = V60_READ32(OpRead32(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 4;
		break;
	case 3:
		v60.amout = V60_READ32(OpRead32(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 8;
		break;
	}

	return 6;
}

static uint32_t bam2DirectAddressDeferredIndexed(void)
{
	v60.amflag = 0;
	v60.amout = V60_READ32(OpRead32(v60.modadd + 2));
	v60.bamoffset = v60.reg[v60.modval & 0x1F];

	return 6;
}

// An immediate where an address is read (LDPR's first operand, say) is its value, never a register:
// MAME after 0.289 (its "stale m_amflag" fix) clears amflag here. 0.289 and earlier left amflag as the
// last operand set it, so an immediate could be taken as a register's number, or index past the
// registers; LDPR checked for one form of immediate itself (tools/v60fuzz.c drops such a test, as MAME
// 0.285 does the old thing there).
static void am2NotRegister(void)
{
	if (v60.amflag) {
		V60_UB();
	}
	v60.amflag = 0;
}

static uint32_t am2Immediate(void)
{
	am2NotRegister();
	return am1Immediate();
}

static uint32_t am2ImmediateQuick(void)
{
	am2NotRegister();
	return am1ImmediateQuick();
}


// AM2 Tables (for ReadAMAddress)
// ******************************

// A reserved mode (MAME notes that a set of another board trips it). MAME leaves the operand as the last
// one set it; past the registers, it is taken as an address here (MAME would index past them).
static uint32_t am2Error1(void)
{
	V60_LOG("CPU - AM2 - 1 (PC=%06x)", PC);
	V60_UB();  // the operand is what the last one left in amout: state no instruction set
	if (v60.amflag && v60.amout >= V60_REGS) {
		v60.amflag = 0;
	}
	return 0;
}

static uint32_t am2Error2(void)
{
	V60_FATAL("CPU - AM2 - 2 (PC=%06x)\n", PC);
}

static uint32_t am2Error3(void)
{
	V60_FATAL("CPU - AM2 - 3 (PC=%06x)\n", PC);
}

static uint32_t am2Error4(void)
{
	V60_FATAL("CPU - AM2 - 4 (PC=%06x)\n", PC);
}

static uint32_t am2Error5(void)
{
	V60_FATAL("CPU - AM2 - 5 (PC=%06x)\n", PC);
}

static uint32_t bam2Error1(void)
{
	V60_FATAL("CPU - BAM2 - 1 (PC=%06x)\n", PC);
}

static uint32_t bam2Error2(void)
{
	V60_FATAL("CPU - BAM2 - 2 (PC=%06x)\n", PC);
}

static uint32_t bam2Error3(void)
{
	V60_FATAL("CPU - BAM2 - 3 (PC=%06x)\n", PC);
}

static uint32_t bam2Error4(void)
{
	V60_FATAL("CPU - BAM2 - 4 (PC=%06x)\n", PC);
}

static uint32_t bam2Error5(void)
{
	V60_FATAL("CPU - BAM2 - 5 (PC=%06x)\n", PC);
}

static uint32_t bam2Error6(void)
{
	V60_FATAL("CPU - BAM2 - 6 (PC=%06x)\n", PC);
}


static const am_func s_AMTable2_G7a[16] =
{
	am2PCDisplacementIndexed8,
	am2PCDisplacementIndexed16,
	am2PCDisplacementIndexed32,
	am2DirectAddressIndexed,
	am2Error5,
	am2Error5,
	am2Error5,
	am2Error5,
	am2PCDisplacementIndirectIndexed8,
	am2PCDisplacementIndirectIndexed16,
	am2PCDisplacementIndirectIndexed32,
	am2DirectAddressDeferredIndexed,
	am2Error5,
	am2Error5,
	am2Error5,
	am2Error5
};

static const am_func s_BAMTable2_G7a[16] =
{
	bam2PCDisplacementIndexed8,
	bam2PCDisplacementIndexed16,
	bam2PCDisplacementIndexed32,
	bam2DirectAddressIndexed,
	bam2Error5,
	bam2Error5,
	bam2Error5,
	bam2Error5,
	bam2PCDisplacementIndirectIndexed8,
	bam2PCDisplacementIndirectIndexed16,
	bam2PCDisplacementIndirectIndexed32,
	bam2DirectAddressDeferredIndexed,
	bam2Error5,
	bam2Error5,
	bam2Error5,
	bam2Error5
};

static uint32_t am2Group7a(void)
{
	if (!(v60.modval2 & 0x10))
		return am2Error4();

	return s_AMTable2_G7a[v60.modval2 & 0xF]();
}

static uint32_t bam2Group7a(void)
{
	if (!(v60.modval2 & 0x10))
		return bam2Error4();

	return s_BAMTable2_G7a[v60.modval2 & 0xF]();
}

static const am_func s_AMTable2_G7[32] =
{
	am2ImmediateQuick,
	am2ImmediateQuick,
	am2ImmediateQuick,
	am2ImmediateQuick,
	am2ImmediateQuick,
	am2ImmediateQuick,
	am2ImmediateQuick,
	am2ImmediateQuick,
	am2ImmediateQuick,
	am2ImmediateQuick,
	am2ImmediateQuick,
	am2ImmediateQuick,
	am2ImmediateQuick,
	am2ImmediateQuick,
	am2ImmediateQuick,
	am2ImmediateQuick,
	am2PCDisplacement8,
	am2PCDisplacement16,
	am2PCDisplacement32,
	am2DirectAddress,
	am2Immediate,
	am2Error2,
	am2Error2,
	am2Error2,
	am2PCDisplacementIndirect8,
	am2PCDisplacementIndirect16,
	am2PCDisplacementIndirect32,
	am2DirectAddressDeferred,
	am2PCDoubleDisplacement8,
	am2PCDoubleDisplacement16,
	am2PCDoubleDisplacement32,
	am2Error2
};

static const am_func s_BAMTable2_G7[32] =
{
	bam2Error6,
	bam2Error6,
	bam2Error6,
	bam2Error6,
	bam2Error6,
	bam2Error6,
	bam2Error6,
	bam2Error6,
	bam2Error6,
	bam2Error6,
	bam2Error6,
	bam2Error6,
	bam2Error6,
	bam2Error6,
	bam2Error6,
	bam2Error6,
	bam2PCDisplacement8,
	bam2PCDisplacement16,
	bam2PCDisplacement32,
	bam2DirectAddress,
	bam2Error6,
	bam2Error2,
	bam2Error2,
	bam2Error2,
	bam2PCDisplacementIndirect8,
	bam2PCDisplacementIndirect16,
	bam2PCDisplacementIndirect32,
	bam2DirectAddressDeferred,
	bam2PCDoubleDisplacement8,
	bam2PCDoubleDisplacement16,
	bam2PCDoubleDisplacement32,
	bam2Error2
};

static const am_func s_AMTable2_G6[8] =
{
	am2DisplacementIndexed8,
	am2DisplacementIndexed16,
	am2DisplacementIndexed32,
	am2RegisterIndirectIndexed,
	am2DisplacementIndirectIndexed8,
	am2DisplacementIndirectIndexed16,
	am2DisplacementIndirectIndexed32,
	am2Group7a
};

static const am_func s_BAMTable2_G6[8] =
{
	bam2DisplacementIndexed8,
	bam2DisplacementIndexed16,
	bam2DisplacementIndexed32,
	bam2RegisterIndirectIndexed,
	bam2DisplacementIndirectIndexed8,
	bam2DisplacementIndirectIndexed16,
	bam2DisplacementIndirectIndexed32,
	bam2Group7a
};




static uint32_t am2Group6(void)
{
	v60.modval2 = OpRead8(v60.modadd + 1);
	return s_AMTable2_G6[v60.modval2 >> 5]();
}
static uint32_t bam2Group6(void)
{
	v60.modval2 = OpRead8(v60.modadd + 1);
	return s_BAMTable2_G6[v60.modval2 >> 5]();
}

static uint32_t am2Group7(void)
{
	return s_AMTable2_G7[v60.modval & 0x1F]();
}
static uint32_t bam2Group7(void)
{
	return s_BAMTable2_G7[v60.modval & 0x1F]();
}


static const am_func s_AMTable2[2][8] =
{
	{
		am2Displacement8,
		am2Displacement16,
		am2Displacement32,
		am2RegisterIndirect,
		am2DisplacementIndirect8,
		am2DisplacementIndirect16,
		am2DisplacementIndirect32,
		am2Group7
	},

	{
		am2DoubleDisplacement8,
		am2DoubleDisplacement16,
		am2DoubleDisplacement32,
		am2Register,
		am2Autoincrement,
		am2Autodecrement,
		am2Group6,
		am2Error1
	}
};

static const am_func s_BAMTable2[2][8] =
{
	{
		bam2Displacement8,
		bam2Displacement16,
		bam2Displacement32,
		bam2RegisterIndirect,
		bam2DisplacementIndirect8,
		bam2DisplacementIndirect16,
		bam2DisplacementIndirect32,
		bam2Group7
	},

	{
		bam2DoubleDisplacement8,
		bam2DoubleDisplacement16,
		bam2DoubleDisplacement32,
		bam2Error6,
		bam2Autoincrement,
		bam2Autodecrement,
		bam2Group6,
		bam2Error1
	}
};
