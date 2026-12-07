/* Copyright (c) Farfetch'd, R. Belmont
 * Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Ported from MAME 0.289's src/devices/cpu/v60/am1.hxx (BSD-3-Clause, copyright Farfetch'd and
 * R. Belmont); see LICENSES/BSD-3-Clause-MAME.txt. Part of v60.inc, which includes it. */
// AM1 Functions (for ReadAM)
// **************************

static uint32_t am1Register(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = (uint8_t)v60.reg[v60.modval & 0x1F];
		break;
	case 1:
		v60.amout = (uint16_t)v60.reg[v60.modval & 0x1F];
		break;
	case 2:
		v60.amout = v60.reg[v60.modval & 0x1F];
		break;
	}

	return 1;
}

static uint32_t am1RegisterIndirect(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(v60.reg[v60.modval & 0x1F]);
		break;
	case 1:
		v60.amout = V60_READ16(v60.reg[v60.modval & 0x1F]);
		break;
	case 2:
		v60.amout = V60_READ32(v60.reg[v60.modval & 0x1F]);
		break;
	}

	return 1;
}

static uint32_t bam1RegisterIndirect(void)
{
	v60.bamoffset = 0;
	v60.amout = V60_READ32(v60.reg[v60.modval & 0x1F]);
	return 1;
}

static uint32_t am1RegisterIndirectIndexed(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(v60.reg[v60.modval2 & 0x1F] + v60.reg[v60.modval & 0x1F]);
		break;
	case 1:
		v60.amout = V60_READ16(v60.reg[v60.modval2 & 0x1F] + v60.reg[v60.modval & 0x1F] * 2);
		break;
	case 2:
		v60.amout = V60_READ32(v60.reg[v60.modval2 & 0x1F] + v60.reg[v60.modval & 0x1F] * 4);
		break;
	}

	return 2;
}

static uint32_t bam1RegisterIndirectIndexed(void)
{
	v60.bamoffset = v60.reg[v60.modval & 0x1F];
	v60.amout = V60_READ32(v60.reg[v60.modval2 & 0x1F] + v60.bamoffset / 8);
	v60.bamoffset&=7;
	return 2;
}

static uint32_t am1Autoincrement(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(v60.reg[v60.modval & 0x1F]);
		v60.reg[v60.modval & 0x1F]++;
		break;
	case 1:
		v60.amout = V60_READ16(v60.reg[v60.modval & 0x1F]);
		v60.reg[v60.modval & 0x1F] +=2;
		break;
	case 2:
		v60.amout = V60_READ32(v60.reg[v60.modval & 0x1F]);
		v60.reg[v60.modval & 0x1F] +=4;
		break;
	}

	return 1;
}

static uint32_t bam1Autoincrement(void)
{
	v60.bamoffset = 0;
	v60.amout = V60_READ32(v60.reg[v60.modval & 0x1F]);
	switch (v60.moddim)
	{
	case 10:
		v60.reg[v60.modval & 0x1F] +=1;
		break;
	case 11:
		v60.reg[v60.modval & 0x1F] +=4;
		break;
	default:
		V60_FATAL("CPU - BAM1 - 7\n");
		break;
	}
	return 1;
}

static uint32_t am1Autodecrement(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.reg[v60.modval & 0x1F]--;
		v60.amout = V60_READ8(v60.reg[v60.modval & 0x1F]);
		break;
	case 1:
		v60.reg[v60.modval & 0x1F]-=2;
		v60.amout = V60_READ16(v60.reg[v60.modval & 0x1F]);
		break;
	case 2:
		v60.reg[v60.modval & 0x1F]-=4;
		v60.amout = V60_READ32(v60.reg[v60.modval & 0x1F]);
		break;
	}

	return 1;
}

static uint32_t bam1Autodecrement(void)
{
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
		V60_FATAL("CPU - BAM1 - 7\n");
		break;
	}
	v60.amout = V60_READ32(v60.reg[v60.modval & 0x1F]);
	return 1;
}

static uint32_t am1Displacement8(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(v60.reg[v60.modval & 0x1F] + (int8_t)OpRead8(v60.modadd + 1));
		break;
	case 1:
		v60.amout = V60_READ16(v60.reg[v60.modval & 0x1F] + (int8_t)OpRead8(v60.modadd + 1));
		break;
	case 2:
		v60.amout = V60_READ32(v60.reg[v60.modval & 0x1F] + (int8_t)OpRead8(v60.modadd + 1));
		break;
	}

	return 2;
}

static uint32_t bam1Displacement8(void)
{
	v60.bamoffset = V60_READ8(v60.modadd + 1);
	v60.amout = V60_READ32(v60.reg[v60.modval & 0x1F] + v60.bamoffset / 8);
	v60.bamoffset&=7;
	return 2;
}


static uint32_t am1Displacement16(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(v60.reg[v60.modval & 0x1F] + (int16_t)OpRead16(v60.modadd + 1));
		break;
	case 1:
		v60.amout = V60_READ16(v60.reg[v60.modval & 0x1F] + (int16_t)OpRead16(v60.modadd + 1));
		break;
	case 2:
		v60.amout = V60_READ32(v60.reg[v60.modval & 0x1F] + (int16_t)OpRead16(v60.modadd + 1));
		break;
	}

	return 3;
}

static uint32_t bam1Displacement16(void)
{
	v60.bamoffset = OpRead16(v60.modadd + 1);
	v60.amout = V60_READ32(v60.reg[v60.modval & 0x1F] + v60.bamoffset / 8);
	v60.bamoffset&=7;
	return 3;
}

static uint32_t am1Displacement32(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(v60.reg[v60.modval & 0x1F] + OpRead32(v60.modadd + 1));
		break;
	case 1:
		v60.amout = V60_READ16(v60.reg[v60.modval & 0x1F] + OpRead32(v60.modadd + 1));
		break;
	case 2:
		v60.amout = V60_READ32(v60.reg[v60.modval & 0x1F] + OpRead32(v60.modadd + 1));
		break;
	}

	return 5;
}

static uint32_t bam1Displacement32(void)
{
	v60.bamoffset = OpRead32(v60.modadd + 1);
	v60.amout = V60_READ32(v60.reg[v60.modval & 0x1F] + v60.bamoffset / 8);
	v60.bamoffset&=7;
	return 5;
}

static uint32_t am1DisplacementIndexed8(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(v60.reg[v60.modval2 & 0x1F] + (int8_t)OpRead8(v60.modadd + 2) + v60.reg[v60.modval & 0x1F]);
		break;
	case 1:
		v60.amout = V60_READ16(v60.reg[v60.modval2 & 0x1F] + (int8_t)OpRead8(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 2);
		break;
	case 2:
		v60.amout = V60_READ32(v60.reg[v60.modval2 & 0x1F] + (int8_t)OpRead8(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 4);
		break;
	}

	return 3;
}

static uint32_t bam1DisplacementIndexed8(void)
{
	v60.bamoffset = v60.reg[v60.modval & 0x1F];
	v60.amout = V60_READ32(v60.reg[v60.modval2 & 0x1F] + (int8_t)OpRead8(v60.modadd + 2) + v60.bamoffset / 8);
	v60.bamoffset&=7;
	return 3;
}

static uint32_t am1DisplacementIndexed16(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(v60.reg[v60.modval2 & 0x1F] + (int16_t)OpRead16(v60.modadd + 2) + v60.reg[v60.modval & 0x1F]);
		break;
	case 1:
		v60.amout = V60_READ16(v60.reg[v60.modval2 & 0x1F] + (int16_t)OpRead16(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 2);
		break;
	case 2:
		v60.amout = V60_READ32(v60.reg[v60.modval2 & 0x1F] + (int16_t)OpRead16(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 4);
		break;
	}

	return 4;
}

static uint32_t bam1DisplacementIndexed16(void)
{
	v60.bamoffset = v60.reg[v60.modval & 0x1F];
	v60.amout = V60_READ32(v60.reg[v60.modval2 & 0x1F] + (int16_t)OpRead16(v60.modadd + 2) + v60.bamoffset / 8);
	v60.bamoffset&=7;
	return 4;
}

static uint32_t am1DisplacementIndexed32(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(v60.reg[v60.modval2 & 0x1F] + OpRead32(v60.modadd + 2) + v60.reg[v60.modval & 0x1F]);
		break;
	case 1:
		v60.amout = V60_READ16(v60.reg[v60.modval2 & 0x1F] + OpRead32(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 2);
		break;
	case 2:
		v60.amout = V60_READ32(v60.reg[v60.modval2 & 0x1F] + OpRead32(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 4);
		break;
	}

	return 6;
}

static uint32_t bam1DisplacementIndexed32(void)
{
	v60.bamoffset = v60.reg[v60.modval & 0x1F];
	v60.amout = V60_READ32(v60.reg[v60.modval2 & 0x1F] + OpRead32(v60.modadd + 2) + v60.bamoffset / 8);
	v60.bamoffset&=7;
	return 6;
}


static uint32_t am1PCDisplacement8(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(PC + (int8_t)OpRead8(v60.modadd + 1));
		break;
	case 1:
		v60.amout = V60_READ16(PC + (int8_t)OpRead8(v60.modadd + 1));
		break;
	case 2:
		v60.amout = V60_READ32(PC + (int8_t)OpRead8(v60.modadd + 1));
		break;
	}

	return 2;
}

static uint32_t bam1PCDisplacement8(void)
{
	v60.bamoffset = OpRead8(v60.modadd + 1);
	v60.amout = V60_READ32(PC + v60.bamoffset / 8);
	v60.bamoffset&=7;
	return 2;
}

static uint32_t am1PCDisplacement16(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(PC + (int16_t)OpRead16(v60.modadd + 1));
		break;
	case 1:
		v60.amout = V60_READ16(PC + (int16_t)OpRead16(v60.modadd + 1));
		break;
	case 2:
		v60.amout = V60_READ32(PC + (int16_t)OpRead16(v60.modadd + 1));
		break;
	}

	return 3;
}

static uint32_t bam1PCDisplacement16(void)
{
	v60.bamoffset = OpRead16(v60.modadd + 1);
	v60.amout = V60_READ32(PC + v60.bamoffset / 8);
	v60.bamoffset&=7;
	return 3;
}

static uint32_t am1PCDisplacement32(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(PC + OpRead32(v60.modadd + 1));
		break;
	case 1:
		v60.amout = V60_READ16(PC + OpRead32(v60.modadd + 1));
		break;
	case 2:
		v60.amout = V60_READ32(PC + OpRead32(v60.modadd + 1));
		break;
	}

	return 5;
}

static uint32_t bam1PCDisplacement32(void)
{
	v60.bamoffset = OpRead32(v60.modadd + 1);
	v60.amout = V60_READ32(PC + v60.bamoffset / 8);
	v60.bamoffset&=7;
	return 5;
}

static uint32_t am1PCDisplacementIndexed8(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(PC + (int8_t)OpRead8(v60.modadd + 2) + v60.reg[v60.modval & 0x1F]);
		break;
	case 1:
		v60.amout = V60_READ16(PC + (int8_t)OpRead8(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 2);
		break;
	case 2:
		v60.amout = V60_READ32(PC + (int8_t)OpRead8(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 4);
		break;
	}

	return 3;
}

static uint32_t bam1PCDisplacementIndexed8(void)
{
	v60.bamoffset = v60.reg[v60.modval & 0x1F];
	v60.amout = V60_READ32(PC + (int8_t)OpRead8(v60.modadd + 2) + v60.bamoffset / 8);
	v60.bamoffset&=7;
	return 3;
}


static uint32_t am1PCDisplacementIndexed16(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(PC + (int16_t)OpRead16(v60.modadd + 2) + v60.reg[v60.modval & 0x1F]);
		break;
	case 1:
		v60.amout = V60_READ16(PC + (int16_t)OpRead16(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 2);
		break;
	case 2:
		v60.amout = V60_READ32(PC + (int16_t)OpRead16(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 4);
		break;
	}

	return 4;
}

static uint32_t bam1PCDisplacementIndexed16(void)
{
	v60.bamoffset = v60.reg[v60.modval & 0x1F];
	v60.amout = V60_READ32(PC + (int16_t)OpRead16(v60.modadd + 2) + v60.bamoffset / 8);
	v60.bamoffset&=7;
	return 4;
}

static uint32_t am1PCDisplacementIndexed32(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(PC + OpRead32(v60.modadd + 2) + v60.reg[v60.modval & 0x1F]);
		break;
	case 1:
		v60.amout = V60_READ16(PC + OpRead32(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 2);
		break;
	case 2:
		v60.amout = V60_READ32(PC + OpRead32(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 4);
		break;
	}

	return 6;
}

static uint32_t bam1PCDisplacementIndexed32(void)
{
	v60.bamoffset = v60.reg[v60.modval & 0x1F];
	v60.amout = V60_READ32(PC + OpRead32(v60.modadd + 2) + v60.bamoffset / 8);
	v60.bamoffset&=7;
	return 6;
}

static uint32_t am1DisplacementIndirect8(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(V60_READ32(v60.reg[v60.modval & 0x1F] + (int8_t)OpRead8(v60.modadd + 1)));
		break;
	case 1:
		v60.amout = V60_READ16(V60_READ32(v60.reg[v60.modval & 0x1F] + (int8_t)OpRead8(v60.modadd + 1)));
		break;
	case 2:
		v60.amout = V60_READ32(V60_READ32(v60.reg[v60.modval & 0x1F] + (int8_t)OpRead8(v60.modadd + 1)));
		break;
	}

	return 2;
}

static uint32_t bam1DisplacementIndirect8(void)
{
	v60.bamoffset = 0;
	v60.amout = V60_READ32(V60_READ32(v60.reg[v60.modval & 0x1F] + (int8_t)OpRead8(v60.modadd + 1)));
	return 2;
}

static uint32_t am1DisplacementIndirect16(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(V60_READ32(v60.reg[v60.modval & 0x1F] + (int16_t)OpRead16(v60.modadd + 1)));
		break;
	case 1:
		v60.amout = V60_READ16(V60_READ32(v60.reg[v60.modval & 0x1F] + (int16_t)OpRead16(v60.modadd + 1)));
		break;
	case 2:
		v60.amout = V60_READ32(V60_READ32(v60.reg[v60.modval & 0x1F] + (int16_t)OpRead16(v60.modadd + 1)));
		break;
	}

	return 3;
}

static uint32_t bam1DisplacementIndirect16(void)
{
	v60.bamoffset = 0;
	v60.amout = V60_READ32(V60_READ32(v60.reg[v60.modval & 0x1F] + (int16_t)OpRead16(v60.modadd + 1)));
	return 3;
}

static uint32_t am1DisplacementIndirect32(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(V60_READ32(v60.reg[v60.modval & 0x1F] + OpRead32(v60.modadd + 1)));
		break;
	case 1:
		v60.amout = V60_READ16(V60_READ32(v60.reg[v60.modval & 0x1F] + OpRead32(v60.modadd + 1)));
		break;
	case 2:
		v60.amout = V60_READ32(V60_READ32(v60.reg[v60.modval & 0x1F] + OpRead32(v60.modadd + 1)));
		break;
	}

	return 5;
}

static uint32_t bam1DisplacementIndirect32(void)
{
	v60.bamoffset = 0;
	v60.amout = V60_READ32(V60_READ32(v60.reg[v60.modval & 0x1F] + OpRead32(v60.modadd + 1)));
	return 5;
}

static uint32_t am1DisplacementIndirectIndexed8(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(V60_READ32(v60.reg[v60.modval2 & 0x1F] + (int8_t)OpRead8(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F]);
		break;
	case 1:
		v60.amout = V60_READ16(V60_READ32(v60.reg[v60.modval2 & 0x1F] + (int8_t)OpRead8(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 2);
		break;
	case 2:
		v60.amout = V60_READ32(V60_READ32(v60.reg[v60.modval2 & 0x1F] + (int8_t)OpRead8(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 4);
		break;
	}

	return 3;
}

static uint32_t bam1DisplacementIndirectIndexed8(void)
{
	v60.bamoffset = v60.reg[v60.modval & 0x1F];
	v60.amout = V60_READ32(V60_READ32(v60.reg[v60.modval2 & 0x1F] + (int8_t)OpRead8(v60.modadd + 2)) + v60.bamoffset / 8);
	v60.bamoffset&=7;
	return 3;
}

static uint32_t am1DisplacementIndirectIndexed16(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(V60_READ32(v60.reg[v60.modval2 & 0x1F] + (int16_t)OpRead16(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F]);
		break;
	case 1:
		v60.amout = V60_READ16(V60_READ32(v60.reg[v60.modval2 & 0x1F] + (int16_t)OpRead16(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 2);
		break;
	case 2:
		v60.amout = V60_READ32(V60_READ32(v60.reg[v60.modval2 & 0x1F] + (int16_t)OpRead16(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 4);
		break;
	}

	return 4;
}

static uint32_t bam1DisplacementIndirectIndexed16(void)
{
	v60.bamoffset = v60.reg[v60.modval & 0x1F];
	v60.amout = V60_READ32(V60_READ32(v60.reg[v60.modval2 & 0x1F] + (int16_t)OpRead16(v60.modadd + 2)) + v60.bamoffset / 8);
	v60.bamoffset&=7;
	return 4;
}

static uint32_t am1DisplacementIndirectIndexed32(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(V60_READ32(v60.reg[v60.modval2 & 0x1F] + OpRead32(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F]);
		break;
	case 1:
		v60.amout = V60_READ16(V60_READ32(v60.reg[v60.modval2 & 0x1F] + OpRead32(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 2);
		break;
	case 2:
		v60.amout = V60_READ32(V60_READ32(v60.reg[v60.modval2 & 0x1F] + OpRead32(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 4);
		break;
	}

	return 6;
}

static uint32_t bam1DisplacementIndirectIndexed32(void)
{
	v60.bamoffset = v60.reg[v60.modval & 0x1F];
	v60.amout = V60_READ32(V60_READ32(v60.reg[v60.modval2 & 0x1F] + OpRead32(v60.modadd + 2)) + v60.bamoffset / 8);
	v60.bamoffset&=7;
	return 6;
}

static uint32_t am1PCDisplacementIndirect8(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(V60_READ32(PC + (int8_t)OpRead8(v60.modadd + 1)));
		break;
	case 1:
		v60.amout = V60_READ16(V60_READ32(PC + (int8_t)OpRead8(v60.modadd + 1)));
		break;
	case 2:
		v60.amout = V60_READ32(V60_READ32(PC + (int8_t)OpRead8(v60.modadd + 1)));
		break;
	}

	return 2;
}

static uint32_t bam1PCDisplacementIndirect8(void)
{
	v60.bamoffset = 0;
	v60.amout = V60_READ32(V60_READ32(PC + (int8_t)OpRead8(v60.modadd + 1)));
	return 2;
}

static uint32_t am1PCDisplacementIndirect16(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(V60_READ32(PC + (int16_t)OpRead16(v60.modadd + 1)));
		break;
	case 1:
		v60.amout = V60_READ16(V60_READ32(PC + (int16_t)OpRead16(v60.modadd + 1)));
		break;
	case 2:
		v60.amout = V60_READ32(V60_READ32(PC + (int16_t)OpRead16(v60.modadd + 1)));
		break;
	}

	return 3;
}

static uint32_t bam1PCDisplacementIndirect16(void)
{
	v60.bamoffset = 0;
	v60.amout = V60_READ32(V60_READ32(PC + (int16_t)OpRead16(v60.modadd + 1)));
	return 3;
}

static uint32_t am1PCDisplacementIndirect32(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(V60_READ32(PC + OpRead32(v60.modadd + 1)));
		break;
	case 1:
		v60.amout = V60_READ16(V60_READ32(PC + OpRead32(v60.modadd + 1)));
		break;
	case 2:
		v60.amout = V60_READ32(V60_READ32(PC + OpRead32(v60.modadd + 1)));
		break;
	}

	return 5;
}

static uint32_t bam1PCDisplacementIndirect32(void)
{
	v60.bamoffset = 0;
	v60.amout = V60_READ32(V60_READ32(PC + OpRead32(v60.modadd + 1)));
	return 5;
}

static uint32_t am1PCDisplacementIndirectIndexed8(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(V60_READ32(PC + (int8_t)OpRead8(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F]);
		break;
	case 1:
		v60.amout = V60_READ16(V60_READ32(PC + (int8_t)OpRead8(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 2);
		break;
	case 2:
		v60.amout = V60_READ32(V60_READ32(PC + (int8_t)OpRead8(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 4);
		break;
	}

	return 3;
}

static uint32_t bam1PCDisplacementIndirectIndexed8(void)
{
	v60.bamoffset = v60.reg[v60.modval & 0x1F];
	v60.amout = V60_READ32(V60_READ32(PC + (int8_t)OpRead8(v60.modadd + 2)) + v60.bamoffset / 8);
	v60.bamoffset&=7;
	return 3;
}

static uint32_t am1PCDisplacementIndirectIndexed16(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(V60_READ32(PC + (int16_t)OpRead16(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F]);
		break;
	case 1:
		v60.amout = V60_READ16(V60_READ32(PC + (int16_t)OpRead16(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 2);
		break;
	case 2:
		v60.amout = V60_READ32(V60_READ32(PC + (int16_t)OpRead16(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 4);
		break;
	}

	return 4;
}

static uint32_t bam1PCDisplacementIndirectIndexed16(void)
{
	v60.bamoffset = v60.reg[v60.modval & 0x1F];
	v60.amout = V60_READ32(V60_READ32(PC + (int16_t)OpRead16(v60.modadd + 2)) + v60.bamoffset / 8);
	v60.bamoffset&=7;
	return 4;
}

static uint32_t am1PCDisplacementIndirectIndexed32(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(V60_READ32(PC + OpRead32(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F]);
		break;
	case 1:
		v60.amout = V60_READ16(V60_READ32(PC + OpRead32(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 2);
		break;
	case 2:
		v60.amout = V60_READ32(V60_READ32(PC + OpRead32(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 4);
		break;
	}

	return 6;
}

static uint32_t bam1PCDisplacementIndirectIndexed32(void)
{
	v60.bamoffset = v60.reg[v60.modval & 0x1F];
	v60.amout = V60_READ32(V60_READ32(PC + OpRead32(v60.modadd + 2)) + v60.bamoffset / 8);
	v60.bamoffset&=7;
	return 6;
}

static uint32_t am1DoubleDisplacement8(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(V60_READ32(v60.reg[v60.modval & 0x1F] + (int8_t)OpRead8(v60.modadd + 1)) + (int8_t)OpRead8(v60.modadd + 2));
		break;

	case 1:
		v60.amout = V60_READ16(V60_READ32(v60.reg[v60.modval & 0x1F] + (int8_t)OpRead8(v60.modadd + 1)) + (int8_t)OpRead8(v60.modadd + 2));
		break;

	case 2:
		v60.amout = V60_READ32(V60_READ32(v60.reg[v60.modval & 0x1F] + (int8_t)OpRead8(v60.modadd + 1)) + (int8_t)OpRead8(v60.modadd + 2));
		break;
	}

	return 3;
}

static uint32_t bam1DoubleDisplacement8(void)
{
	v60.bamoffset = OpRead8(v60.modadd + 2);
	v60.amout = V60_READ32(V60_READ32(v60.reg[v60.modval & 0x1F] + (int8_t)OpRead8(v60.modadd + 1)) + v60.bamoffset / 8);
	v60.bamoffset&=7;
	return 3;
}

static uint32_t am1DoubleDisplacement16(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(V60_READ32(v60.reg[v60.modval & 0x1F] + (int16_t)OpRead16(v60.modadd + 1)) + (int16_t)OpRead16(v60.modadd + 3));
		break;

	case 1:
		v60.amout = V60_READ16(V60_READ32(v60.reg[v60.modval & 0x1F] + (int16_t)OpRead16(v60.modadd + 1)) + (int16_t)OpRead16(v60.modadd + 3));
		break;

	case 2:
		v60.amout = V60_READ32(V60_READ32(v60.reg[v60.modval & 0x1F] + (int16_t)OpRead16(v60.modadd + 1)) + (int16_t)OpRead16(v60.modadd + 3));
		break;
	}

	return 5;
}

static uint32_t bam1DoubleDisplacement16(void)
{
	v60.bamoffset = OpRead16(v60.modadd + 3);
	v60.amout = V60_READ32(V60_READ32(v60.reg[v60.modval & 0x1F] + (int16_t)OpRead16(v60.modadd + 1)) + v60.bamoffset / 8);
	v60.bamoffset&=7;
	return 5;
}

static uint32_t am1DoubleDisplacement32(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(V60_READ32(v60.reg[v60.modval & 0x1F] + OpRead32(v60.modadd + 1)) + OpRead32(v60.modadd + 5));
		break;

	case 1:
		v60.amout = V60_READ16(V60_READ32(v60.reg[v60.modval & 0x1F] + OpRead32(v60.modadd + 1)) + OpRead32(v60.modadd + 5));
		break;

	case 2:
		v60.amout = V60_READ32(V60_READ32(v60.reg[v60.modval & 0x1F] + OpRead32(v60.modadd + 1)) + OpRead32(v60.modadd + 5));
		break;
	}

	return 9;
}

static uint32_t bam1DoubleDisplacement32(void)
{
	v60.bamoffset = OpRead32(v60.modadd + 5);
	v60.amout = V60_READ32(V60_READ32(v60.reg[v60.modval & 0x1F] + OpRead32(v60.modadd + 1)) + v60.bamoffset / 8);
	v60.bamoffset&=7;
	return 9;
}

static uint32_t am1PCDoubleDisplacement8(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(V60_READ32(PC + (int8_t)OpRead8(v60.modadd + 1)) + (int8_t)OpRead8(v60.modadd + 2));
		break;

	case 1:
		v60.amout = V60_READ16(V60_READ32(PC + (int8_t)OpRead8(v60.modadd + 1)) + (int8_t)OpRead8(v60.modadd + 2));
		break;

	case 2:
		v60.amout = V60_READ32(V60_READ32(PC + (int8_t)OpRead8(v60.modadd + 1)) + (int8_t)OpRead8(v60.modadd + 2));
		break;
	}

	return 3;
}

static uint32_t bam1PCDoubleDisplacement8(void)
{
	v60.bamoffset = OpRead8(v60.modadd + 2);
	v60.amout = V60_READ32(V60_READ32(PC + (int8_t)OpRead8(v60.modadd + 1)) + v60.bamoffset / 8);
	v60.bamoffset&=7;
	return 3;
}

static uint32_t am1PCDoubleDisplacement16(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(V60_READ32(PC + (int16_t)OpRead16(v60.modadd + 1)) + (int16_t)OpRead16(v60.modadd + 3));
		break;

	case 1:
		v60.amout = V60_READ16(V60_READ32(PC + (int16_t)OpRead16(v60.modadd + 1)) + (int16_t)OpRead16(v60.modadd + 3));
		break;

	case 2:
		v60.amout = V60_READ32(V60_READ32(PC + (int16_t)OpRead16(v60.modadd + 1)) + (int16_t)OpRead16(v60.modadd + 3));
		break;
	}

	return 5;
}

static uint32_t bam1PCDoubleDisplacement16(void)
{
	v60.bamoffset = OpRead16(v60.modadd + 3);
	v60.amout = V60_READ32(V60_READ32(PC + (int16_t)OpRead16(v60.modadd + 1)) + v60.bamoffset / 8);
	v60.bamoffset&=7;
	return 5;
}


static uint32_t am1PCDoubleDisplacement32(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(V60_READ32(PC + OpRead32(v60.modadd + 1)) + OpRead32(v60.modadd + 5));
		break;

	case 1:
		v60.amout = V60_READ16(V60_READ32(PC + OpRead32(v60.modadd + 1)) + OpRead32(v60.modadd + 5));
		break;

	case 2:
		v60.amout = V60_READ32(V60_READ32(PC + OpRead32(v60.modadd + 1)) + OpRead32(v60.modadd + 5));
		break;
	}

	return 9;
}

static uint32_t bam1PCDoubleDisplacement32(void)
{
	v60.bamoffset = OpRead32(v60.modadd + 5);
	v60.amout = V60_READ32(V60_READ32(PC + OpRead32(v60.modadd + 1)) + v60.bamoffset / 8);
	v60.bamoffset&=7;
	return 9;
}

static uint32_t am1DirectAddress(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(OpRead32(v60.modadd + 1));
		break;

	case 1:
		v60.amout = V60_READ16(OpRead32(v60.modadd + 1));
		break;

	case 2:
		v60.amout = V60_READ32(OpRead32(v60.modadd + 1));
		break;
	}

	return 5;
}

static uint32_t bam1DirectAddress(void)
{
	v60.bamoffset = 0;
	v60.amout = V60_READ32(OpRead32(v60.modadd + 1));
	return 5;
}

static uint32_t am1DirectAddressIndexed(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(OpRead32(v60.modadd + 2) + v60.reg[v60.modval & 0x1F]);
		break;

	case 1:
		v60.amout = V60_READ16(OpRead32(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 2);
		break;

	case 2:
		v60.amout = V60_READ32(OpRead32(v60.modadd + 2) + v60.reg[v60.modval & 0x1F] * 4);
		break;
	}

	return 6;
}

static uint32_t bam1DirectAddressIndexed(void)
{
	v60.bamoffset = v60.reg[v60.modval & 0x1F];
	v60.amout = V60_READ32(OpRead32(v60.modadd + 2) + v60.bamoffset / 8);
	v60.bamoffset&=7;
	return 6;
}

static uint32_t am1DirectAddressDeferred(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(V60_READ32(OpRead32(v60.modadd + 1)));
		break;

	case 1:
		v60.amout = V60_READ16(V60_READ32(OpRead32(v60.modadd + 1)));
		break;

	case 2:
		v60.amout = V60_READ32(V60_READ32(OpRead32(v60.modadd + 1)));
		break;
	}

	return 5;
}

static uint32_t bam1DirectAddressDeferred(void)
{
	v60.bamoffset = 0;
	v60.amout = V60_READ32(V60_READ32(OpRead32(v60.modadd + 1)));
	return 5;
}

static uint32_t am1DirectAddressDeferredIndexed(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = V60_READ8(V60_READ32(OpRead32(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F]);
		break;

	case 1:
		v60.amout = V60_READ16(V60_READ32(OpRead32(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 2);
		break;

	case 2:
		v60.amout = V60_READ32(V60_READ32(OpRead32(v60.modadd + 2)) + v60.reg[v60.modval & 0x1F] * 4);
		break;
	}

	return 6;
}

static uint32_t bam1DirectAddressDeferredIndexed(void)
{
	v60.bamoffset = v60.reg[v60.modval & 0x1F];
	v60.amout = V60_READ32(V60_READ32(OpRead32(v60.modadd + 2)) + v60.bamoffset / 8);
	v60.bamoffset&=7;
	return 6;
}

static uint32_t am1Immediate(void)
{
	switch (v60.moddim)
	{
	case 0:
		v60.amout = OpRead8(v60.modadd + 1);
		return 2;

	case 1:
		v60.amout = OpRead16(v60.modadd + 1);
		return 3;

	case 2:
		v60.amout = OpRead32(v60.modadd + 1);
		return 5;
	}

	// It should not be here!  Written to avoid warning
	assert(0);
	return 1;
}

static uint32_t am1ImmediateQuick(void)
{
	v60.amout = v60.modval & 0xF;
	return 1;
}




// AM1 Tables (for ReadAM)
// ***********************

static uint32_t am1Error1(void)
{
	V60_FATAL("CPU - AM1 - 1 (PC=%06x)\n", PC);
}

static uint32_t bam1Error1(void)
{
	V60_FATAL("CPU - BAM1 - 1 (PC=%06x)\n", PC);
}

static uint32_t am1Error2(void)
{
	V60_FATAL("CPU - AM1 - 2 (PC=%06x)\n", PC);
}

static uint32_t bam1Error2(void)
{
	V60_FATAL("CPU - BAM1 - 2 (PC=%06x)\n", PC);
}

static uint32_t am1Error3(void)
{
	V60_FATAL("CPU - AM1 - 3 (PC=%06x)\n", PC);
}

static uint32_t bam1Error3(void)
{
	V60_FATAL("CPU - BAM1 - 3 (PC=%06x)\n", PC);
}

static uint32_t am1Error4(void)
{
	V60_FATAL("CPU - AM1 - 4 (PC=%06x)\n", PC);
}

static uint32_t bam1Error4(void)
{
	V60_FATAL("CPU - BAM1 - 4 (PC=%06x)\n", PC);
}

static uint32_t am1Error5(void)
{
	V60_FATAL("CPU - AM1 - 5 (PC=%06x)\n", PC);
}

static uint32_t bam1Error5(void)
{
	V60_FATAL("CPU - BAM1 - 5 (PC=%06x)\n", PC);
}

static uint32_t bam1Error6(void)
{
	V60_FATAL("CPU - BAM1 - 6 (PC=%06x)\n", PC);
}

static const am_func s_AMTable1_G7a[16] =
{
	am1PCDisplacementIndexed8,
	am1PCDisplacementIndexed16,
	am1PCDisplacementIndexed32,
	am1DirectAddressIndexed,
	am1Error5,
	am1Error5,
	am1Error5,
	am1Error5,
	am1PCDisplacementIndirectIndexed8,
	am1PCDisplacementIndirectIndexed16,
	am1PCDisplacementIndirectIndexed32,
	am1DirectAddressDeferredIndexed,
	am1Error5,
	am1Error5,
	am1Error5,
	am1Error5
};

static const am_func s_BAMTable1_G7a[16] =
{
	bam1PCDisplacementIndexed8,
	bam1PCDisplacementIndexed16,
	bam1PCDisplacementIndexed32,
	bam1DirectAddressIndexed,
	bam1Error5,
	bam1Error5,
	bam1Error5,
	bam1Error5,
	bam1PCDisplacementIndirectIndexed8,
	bam1PCDisplacementIndirectIndexed16,
	bam1PCDisplacementIndirectIndexed32,
	bam1DirectAddressDeferredIndexed,
	bam1Error5,
	bam1Error5,
	bam1Error5,
	bam1Error5
};


static uint32_t am1Group7a(void)
{
	if (!(v60.modval2 & 0x10))
		return am1Error4();

	return s_AMTable1_G7a[v60.modval2 & 0xF]();
}

static uint32_t bam1Group7a(void)
{
	if (!(v60.modval2 & 0x10))
		return bam1Error4();

	return s_BAMTable1_G7a[v60.modval2 & 0xF]();
}

static const am_func s_AMTable1_G7[32] =
{
	am1ImmediateQuick,
	am1ImmediateQuick,
	am1ImmediateQuick,
	am1ImmediateQuick,
	am1ImmediateQuick,
	am1ImmediateQuick,
	am1ImmediateQuick,
	am1ImmediateQuick,
	am1ImmediateQuick,
	am1ImmediateQuick,
	am1ImmediateQuick,
	am1ImmediateQuick,
	am1ImmediateQuick,
	am1ImmediateQuick,
	am1ImmediateQuick,
	am1ImmediateQuick,
	am1PCDisplacement8,
	am1PCDisplacement16,
	am1PCDisplacement32,
	am1DirectAddress,
	am1Immediate,
	am1Error2,
	am1Error2,
	am1Error2,
	am1PCDisplacementIndirect8,
	am1PCDisplacementIndirect16,
	am1PCDisplacementIndirect32,
	am1DirectAddressDeferred,
	am1PCDoubleDisplacement8,
	am1PCDoubleDisplacement16,
	am1PCDoubleDisplacement32,
	am1Error2
};

static const am_func s_BAMTable1_G7[32] =
{
	bam1Error6,
	bam1Error6,
	bam1Error6,
	bam1Error6,
	bam1Error6,
	bam1Error6,
	bam1Error6,
	bam1Error6,
	bam1Error6,
	bam1Error6,
	bam1Error6,
	bam1Error6,
	bam1Error6,
	bam1Error6,
	bam1Error6,
	bam1Error6,
	bam1PCDisplacement8,
	bam1PCDisplacement16,
	bam1PCDisplacement32,
	bam1DirectAddress,
	bam1Error6,
	bam1Error2,
	bam1Error2,
	bam1Error2,
	bam1PCDisplacementIndirect8,
	bam1PCDisplacementIndirect16,
	bam1PCDisplacementIndirect32,
	bam1DirectAddressDeferred,
	bam1PCDoubleDisplacement8,
	bam1PCDoubleDisplacement16,
	bam1PCDoubleDisplacement32,
	bam1Error2
};



static const am_func s_AMTable1_G6[8] =
{
	am1DisplacementIndexed8,
	am1DisplacementIndexed16,
	am1DisplacementIndexed32,
	am1RegisterIndirectIndexed,
	am1DisplacementIndirectIndexed8,
	am1DisplacementIndirectIndexed16,
	am1DisplacementIndirectIndexed32,
	am1Group7a
};

static const am_func s_BAMTable1_G6[8] =
{
	bam1DisplacementIndexed8,
	bam1DisplacementIndexed16,
	bam1DisplacementIndexed32,
	bam1RegisterIndirectIndexed,
	bam1DisplacementIndirectIndexed8,
	bam1DisplacementIndirectIndexed16,
	bam1DisplacementIndirectIndexed32,
	bam1Group7a
};


static uint32_t am1Group6(void)
{
	v60.modval2 = OpRead8(v60.modadd + 1);
	return s_AMTable1_G6[v60.modval2 >> 5]();
}

static uint32_t bam1Group6(void)
{
	v60.modval2 = OpRead8(v60.modadd + 1);
	return s_BAMTable1_G6[v60.modval2 >> 5]();
}


static uint32_t am1Group7(void)
{
	return s_AMTable1_G7[v60.modval & 0x1F]();
}

static uint32_t bam1Group7(void)
{
	return s_BAMTable1_G7[v60.modval & 0x1F]();
}

static const am_func s_AMTable1[2][8] =
{
	{
		am1Displacement8,
		am1Displacement16,
		am1Displacement32,
		am1RegisterIndirect,
		am1DisplacementIndirect8,
		am1DisplacementIndirect16,
		am1DisplacementIndirect32,
		am1Group7
	},

	{
		am1DoubleDisplacement8,
		am1DoubleDisplacement16,
		am1DoubleDisplacement32,
		am1Register,
		am1Autoincrement,
		am1Autodecrement,
		am1Group6,
		am1Error1
	}
};


static const am_func s_BAMTable1[2][8] =
{
	{
		bam1Displacement8,
		bam1Displacement16,
		bam1Displacement32,
		bam1RegisterIndirect,
		bam1DisplacementIndirect8,
		bam1DisplacementIndirect16,
		bam1DisplacementIndirect32,
		bam1Group7
	},

	{
		bam1DoubleDisplacement8,
		bam1DoubleDisplacement16,
		bam1DoubleDisplacement32,
		bam1Error6,
		bam1Autoincrement,
		bam1Autodecrement,
		bam1Group6,
		bam1Error1
	}
};
