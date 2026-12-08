/* Copyright (c) Farfetch'd, R. Belmont
 * Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Ported from MAME 0.289's src/devices/cpu/v60/op7a.hxx (BSD-3-Clause, copyright Farfetch'd and
 * R. Belmont); see LICENSES/BSD-3-Clause-MAME.txt. Part of v60.inc, which includes it. */
/*
 * CMPC: What happens to _S flag if the strings are identical?
 *   I suppose that it will be cleared. And is it set or cleared
 *   when the first one is a substring of the second? I suppose
 *   cleared (since _S should be (src > dst))
 * MOVC: Why MOVCS does not exist in downward version?
 * SHCHDB / SHCHDH: R27 is filled with the offset from the start or from the end?
 *
 * Strange stuff:
 *   SCHC opcodes does *not* modify _Z flag as stated in V60 manual:
 *   they do the opposite (set if not found, reset if found)
 */

#define F7AEND()  \
	return v60.amlength1 + v60.amlength2 + 4;

#define F7BEND()  \
	return v60.amlength1 + v60.amlength2 + 3;

#define F7CEND()  \
	return v60.amlength1 + v60.amlength2 + 3;

#define F7BCREATEBITMASK(x) \
	x = ((1u << ((x) & 31)) - 1)

#define F7CCREATEBITMASK(x) \
	x = ((1u << ((x) & 31)) - 1)

static void F7aDecodeOperands(am_func DecodeOp1, uint8_t dim1, am_func DecodeOp2, uint8_t dim2)
{
	uint8_t appb;
	// Decode first operand
	v60.moddim = dim1;
	v60.modm = v60.subop & 0x40;
	v60.modadd = PC + 2;
	v60.amlength1 = DecodeOp1();
	v60.flag1 = v60.amflag;
	v60.op1 = v60.amout;

	// Decode length
	appb = OpRead8(PC + 2 + v60.amlength1);
	if (appb & 0x80)
		v60.lenop1 = v60.reg[appb & 0x1F];
	else
		v60.lenop1 = appb;

	// Decode second operand
	v60.moddim = dim2;
	v60.modm = v60.subop & 0x20;
	v60.modadd = PC + 3 + v60.amlength1;
	v60.amlength2 = DecodeOp2();
	v60.flag2 = v60.amflag;
	v60.op2 = v60.amout;

	// Decode length
	appb = OpRead8(PC + 3 + v60.amlength1 + v60.amlength2);
	if (appb & 0x80)
		v60.lenop2 = v60.reg[appb & 0x1F];
	else
		v60.lenop2 = appb;
}

static void F7bDecodeFirstOperand(am_func DecodeOp1, uint8_t dim1)
{
	uint8_t appb;
	// Decode first operand
	v60.moddim = dim1;
	v60.modm = v60.subop & 0x40;
	v60.modadd = PC + 2;
	v60.amlength1 = DecodeOp1();
	v60.flag1 = v60.amflag;
	v60.op1 = v60.amout;

	// Decode ext
	appb = OpRead8(PC + 2 + v60.amlength1);
	if (appb & 0x80)
		v60.lenop1 = v60.reg[appb & 0x1F];
	else
		v60.lenop1 = appb;
}


static void F7bWriteSecondOperand(uint8_t dim2)
{
	v60.moddim = dim2;
	v60.modm = v60.subop & 0x20;
	v60.modadd = PC + 3 + v60.amlength1;
	v60.amlength2 = WriteAM();
}


static void F7bDecodeOperands(am_func DecodeOp1, uint8_t dim1, am_func DecodeOp2, uint8_t dim2)
{
	// Decode first operand
	F7bDecodeFirstOperand(DecodeOp1, dim1);
	v60.bamoffset1 = v60.bamoffset;

	// Decode second operand
	v60.moddim = dim2;
	v60.modm = v60.subop & 0x20;
	v60.modadd = PC + 3 + v60.amlength1;
	v60.amlength2 = DecodeOp2();
	v60.flag2 = v60.amflag;
	v60.op2 = v60.amout;
	v60.bamoffset2 = v60.bamoffset;
}

static void F7cDecodeOperands(am_func DecodeOp1, uint8_t dim1, am_func DecodeOp2, uint8_t dim2)
{
	uint8_t appb;
	// Decode first operand
	v60.moddim = dim1;
	v60.modm = v60.subop & 0x40;
	v60.modadd = PC + 2;
	v60.amlength1 = DecodeOp1();
	v60.flag1 = v60.amflag;
	v60.op1 = v60.amout;

	// Decode second operand
	v60.moddim = dim2;
	v60.modm = v60.subop & 0x20;
	v60.modadd = PC + 2 + v60.amlength1;
	v60.amlength2 = DecodeOp2();
	v60.flag2 = v60.amflag;
	v60.op2 = v60.amout;

	// Decode ext
	appb = OpRead8(PC + 2 + v60.amlength1 + v60.amlength2);
	if (appb & 0x80)
		v60.lenop1 = v60.reg[appb & 0x1F];
	else
		v60.lenop1 = appb;
}

#define F7CLOADOP1BYTE(appb) \
	if (v60.flag1) \
		appb = (uint8_t)(v60.reg[v60.op1]&0xFF); \
	else \
		appb = V60_READ8(v60.op1);

#define F7CLOADOP2BYTE(appb) \
	if (v60.flag2) \
		appb = (uint8_t)(v60.reg[v60.op2]&0xFF); \
	else \
		appb = V60_READ8(v60.op2);


#define F7CSTOREOP2BYTE() \
	if (v60.flag2) \
		SETREG8(v60.reg[v60.op2], appb); \
	else \
		V60_WRITE8(v60.op2, appb);

#define F7CSTOREOP2HALF() \
	if (v60.flag2) \
		SETREG16(v60.reg[v60.op2], apph); \
	else \
		V60_WRITE16(v60.op2, apph);

static uint32_t opCMPSTRB(uint8_t bFill, uint8_t bStop)
{
	uint32_t i, dest;
	uint8_t c1, c2;

	F7aDecodeOperands(ReadAMAddress, 0,ReadAMAddress, 0);

	// Filling
	if (bFill)
	{
		if (v60.lenop1 < v60.lenop2)
		{
			for (i = v60.lenop1; i < v60.lenop2; i++)
				V60_WRITE8(v60.op1 + i,(uint8_t)R26);
		}
		else if (v60.lenop2 < v60.lenop1)
		{
			for (i = v60.lenop2; i < v60.lenop1; i++)
				V60_WRITE8(v60.op2 + i,(uint8_t)R26);
		}
	}

	dest = (v60.lenop1 < v60.lenop2 ? v60.lenop1 : v60.lenop2);

	_Z = 0;
	_S = 0;
	if (bStop) _CY = 1;

	for (i = 0; i < dest; i++)
	{
		c1 = V60_READ8(v60.op1 + i);
		c2 = V60_READ8(v60.op2 + i);

		if (c1 > c2)
		{
			_S = 1;   break;
		}
		else if (c2 > c1)
		{
			_S = 0;   break;
		}

		if (bStop)
			if (c1 == (uint8_t)R26 || c2 == (uint8_t)R26)
			{
				_CY = 0;
				break;
			}
	}

	R28 = v60.lenop1 + i;
	R27 = v60.lenop2 + i;

	if (i == dest)
	{
		if (v60.lenop1 > v60.lenop2)
			_S = 1;
		else if (v60.lenop2 > v60.lenop1)
			_S = 0;
		else
			_Z = 1;
	}

	F7AEND();
}

static uint32_t opCMPSTRH(uint8_t bFill, uint8_t bStop)
{
	uint32_t i, dest;
	uint16_t c1, c2;

	F7aDecodeOperands(ReadAMAddress, 0,ReadAMAddress, 0);

	// Filling
	if (bFill)
	{
		if (v60.lenop1 < v60.lenop2)
		{
			for (i = v60.lenop1; i < v60.lenop2; i++)
				V60_WRITE16(v60.op1 + (uint32_t)i * 2,(uint16_t)R26);
		}
		else if (v60.lenop2 < v60.lenop1)
		{
			for (i = v60.lenop2; i < v60.lenop1; i++)
				V60_WRITE16(v60.op2 + (uint32_t)i * 2,(uint16_t)R26);
		}
	}

	dest = (v60.lenop1 < v60.lenop2 ? v60.lenop1 : v60.lenop2);

	_Z = 0;
	_S = 0;
	if (bStop) _CY = 1;

	for (i = 0; i < dest; i++)
	{
		c1 = V60_READ16(v60.op1 + (uint32_t)i * 2);
		c2 = V60_READ16(v60.op2 + (uint32_t)i * 2);

		if (c1 > c2)
		{
			_S = 1;   break;
		}
		else if (c2 > c1)
		{
			_S = 0;   break;
		}

		if (bStop)
			if (c1 == (uint16_t)R26 || c2 == (uint16_t)R26)
			{
				_CY = 0;
				break;
			}
	}

	R28 = v60.lenop1 + (uint32_t)i * 2;
	R27 = v60.lenop2 + (uint32_t)i * 2;

	if (i == dest)
	{
		if (v60.lenop1 > v60.lenop2)
			_S = 1;
		else if (v60.lenop2 > v60.lenop1)
			_S = 0;
		else
			_Z = 1;
	}

	F7AEND();
}



static uint32_t opMOVSTRUB(uint8_t bFill, uint8_t bStop) /* TRUSTED (0, 0) (1, 0) */
{
	uint32_t i, dest;
	uint8_t c1;

//  if (bStop)
//  {
//      int a = 1;
//  }

	F7aDecodeOperands(ReadAMAddress, 0,ReadAMAddress, 0);

	dest = (v60.lenop1 < v60.lenop2 ? v60.lenop1 : v60.lenop2);

	for (i = 0; i < dest; i++)
	{
		V60_WRITE8(v60.op2 + i,(c1 = V60_READ8(v60.op1 + i)));

		if (bStop && c1 == (uint8_t)R26)
			break;
	}

	R28 = v60.op1 + i;
	R27 = v60.op2 + i;

	if (bFill && v60.lenop1 < v60.lenop2)
	{
		for (;i < v60.lenop2; i++)
			V60_WRITE8(v60.op2 + i,(uint8_t)R26);

		R27 = v60.op2 + i;
	}


	F7AEND();
}

static uint32_t opMOVSTRDB(uint8_t bFill, uint8_t bStop)
{
	uint32_t i, dest;
	uint8_t c1;

	F7aDecodeOperands(ReadAMAddress, 0,ReadAMAddress, 0);

	dest = (v60.lenop1 < v60.lenop2 ? v60.lenop1 : v60.lenop2);

	for (i = 0; i < dest; i++)
	{
		V60_WRITE8(v60.op2 + (dest - i - 1),(c1 = V60_READ8(v60.op1 + (dest - i - 1))));

		if (bStop && c1 == (uint8_t)R26)
			break;
	}

	R28 = v60.op1 + (v60.lenop1 - i - 1);
	R27 = v60.op2 + (v60.lenop2 - i - 1);

	if (bFill && v60.lenop1 < v60.lenop2)
	{
		for (;i < v60.lenop2; i++)
			V60_WRITE8(v60.op2 + dest + (v60.lenop2 - i - 1),(uint8_t)R26);

		R27 = v60.op2 + (v60.lenop2 - i - 1);
	}


	F7AEND();
}


static uint32_t opMOVSTRUH(uint8_t bFill, uint8_t bStop) /* TRUSTED (0, 0) (1, 0) */
{
	uint32_t i, dest;
	uint16_t c1;

//  if (bStop)
//  {   int a = 1; }

	F7aDecodeOperands(ReadAMAddress, 1,ReadAMAddress, 1);

	dest = (v60.lenop1 < v60.lenop2 ? v60.lenop1 : v60.lenop2);

	for (i = 0; i < dest; i++)
	{
		V60_WRITE16(v60.op2 + (uint32_t)i * 2,(c1 = V60_READ16(v60.op1 + (uint32_t)i * 2)));

		if (bStop && c1 == (uint16_t)R26)
			break;
	}

	R28 = v60.op1 + (uint32_t)i * 2;
	R27 = v60.op2 + (uint32_t)i * 2;

	if (bFill && v60.lenop1 < v60.lenop2)
	{
		for (;i < v60.lenop2; i++)
			V60_WRITE16(v60.op2 + (uint32_t)i * 2,(uint16_t)R26);

		R27 = v60.op2 + (uint32_t)i * 2;
	}

	F7AEND();
}

static uint32_t opMOVSTRDH(uint8_t bFill, uint8_t bStop)
{
	uint32_t i, dest;
	uint16_t c1;

//  if (bFill | bStop)
//  { int a = 1; }

	F7aDecodeOperands(ReadAMAddress, 1,ReadAMAddress, 1);

//  if (v60.lenop1 != v60.lenop2)
//  { int a = 1; }

	dest = (v60.lenop1 < v60.lenop2 ? v60.lenop1 : v60.lenop2);

	for (i = 0; i < dest; i++)
	{
		V60_WRITE16(v60.op2 + (dest - i - 1) * 2,(c1 = V60_READ16(v60.op1 + (dest - i - 1) * 2)));

		if (bStop && c1 == (uint16_t)R26)
			break;
	}

	R28 = v60.op1 + (v60.lenop1 - i - 1) * 2;
	R27 = v60.op2 + (v60.lenop2 - i - 1) * 2;

	if (bFill && v60.lenop1 < v60.lenop2)
	{
		for (;i < v60.lenop2; i++)
			V60_WRITE16(v60.op2 + (v60.lenop2 - i - 1) * 2,(uint16_t)R26);

		R27 = v60.op2 + (v60.lenop2 - i - 1) * 2;
	}

	F7AEND();
}

static uint32_t opSEARCHUB(uint8_t bSearch)
{
	uint8_t appb;
	uint32_t i;

	F7bDecodeOperands(ReadAMAddress, 0,ReadAM, 0);

	for (i = 0; i < v60.lenop1; i++)
	{
		appb = (V60_READ8(v60.op1 + i) == (uint8_t)v60.op2);
		if ((bSearch && appb) || (!bSearch && !appb))
			break;
	}

	R28 = v60.op1 + i;
	R27 = i;

	// This is the opposite as stated in V60 manual...
	if (i != v60.lenop1)
		_Z = 0;
	else
		_Z = 1;

	F7BEND();
}

static uint32_t opSEARCHUH(uint8_t bSearch)
{
	uint8_t appb;
	uint32_t i;

	F7bDecodeOperands(ReadAMAddress, 1,ReadAM, 1);

	for (i = 0; i < v60.lenop1; i++)
	{
		appb = (V60_READ16(v60.op1 + (uint32_t)i * 2) == (uint16_t)v60.op2);
		if ((bSearch && appb) || (!bSearch && !appb))
			break;
	}

	R28 = v60.op1 + (uint32_t)i * 2;
	R27 = i;

	if (i != v60.lenop1)
		_Z = 0;
	else
		_Z = 1;

	F7BEND();
}

static uint32_t opSEARCHDB(uint8_t bSearch)
{
	uint8_t appb;
	int32_t i;

	F7bDecodeOperands(ReadAMAddress, 0,ReadAM, 0);

	for (i = v60.lenop1; i >= 0; i--)
	{
		appb = (V60_READ8(v60.op1 + i) == (uint8_t)v60.op2);
		if ((bSearch && appb) || (!bSearch && !appb))
			break;
	}

	R28 = v60.op1 + i;
	R27 = i;

	// This is the opposite as stated in V60 manual...
	if ((uint32_t)i != v60.lenop1)
		_Z = 0;
	else
		_Z = 1;

	F7BEND();
}

static uint32_t opSEARCHDH(uint8_t bSearch)
{
	uint8_t appb;
	int32_t i;

	F7bDecodeOperands(ReadAMAddress, 1,ReadAM, 1);

	for (i = v60.lenop1 - 1; i >= 0; i--)
	{
		appb = (V60_READ16(v60.op1 + (uint32_t)i * 2) == (uint16_t)v60.op2);
		if ((bSearch && appb) || (!bSearch && !appb))
			break;
	}

	R28 = v60.op1 + (uint32_t)i * 2;
	R27 = i;

	if ((uint32_t)i != v60.lenop1)
		_Z = 0;
	else
		_Z = 1;

	F7BEND();
}


static uint32_t opSCHCUB(void) { return opSEARCHUB(1); }
static uint32_t opSCHCUH(void) { return opSEARCHUH(1); }
static uint32_t opSCHCDB(void) { return opSEARCHDB(1); }
static uint32_t opSCHCDH(void) { return opSEARCHDH(1); }
static uint32_t opSKPCUB(void) { return opSEARCHUB(0); }
static uint32_t opSKPCUH(void) { return opSEARCHUH(0); }
static uint32_t opSKPCDB(void) { return opSEARCHDB(0); }
static uint32_t opSKPCDH(void) { return opSEARCHDH(0); }

static uint32_t opCMPCB(void) { return opCMPSTRB(0, 0); }
static uint32_t opCMPCH(void) { return opCMPSTRH(0, 0); }
static uint32_t opCMPCFB(void) { return opCMPSTRB(1, 0); }
static uint32_t opCMPCFH(void) { return opCMPSTRH(1, 0); }
static uint32_t opCMPCSB(void) { return opCMPSTRB(0, 1); }
static uint32_t opCMPCSH(void) { return opCMPSTRH(0, 1); }

static uint32_t opMOVCUB(void) { return opMOVSTRUB(0, 0); }
static uint32_t opMOVCUH(void) { return opMOVSTRUH(0, 0); }
static uint32_t opMOVCFUB(void) { return opMOVSTRUB(1, 0); }
static uint32_t opMOVCFUH(void) { return opMOVSTRUH(1, 0); }
static uint32_t opMOVCSUB(void) { return opMOVSTRUB(0, 1); }
static uint32_t opMOVCSUH(void) { return opMOVSTRUH(0, 1); }

static uint32_t opMOVCDB(void) { return opMOVSTRDB(0, 0); }
static uint32_t opMOVCDH(void) { return opMOVSTRDH(0, 0); }
static uint32_t opMOVCFDB(void) { return opMOVSTRDB(1, 0); }
static uint32_t opMOVCFDH(void) { return opMOVSTRDH(1, 0); }

static uint32_t opEXTBFZ(void) /* TRUSTED */
{
	F7bDecodeFirstOperand(BitReadAM, 11);

	F7BCREATEBITMASK(v60.lenop1);

	v60.modwritevalw = (v60.op1 >> (v60.bamoffset & 31)) & v60.lenop1;

	F7bWriteSecondOperand(2);

	F7BEND();
}

static uint32_t opEXTBFS(void) /* TRUSTED */
{
	F7bDecodeFirstOperand(BitReadAM, 11);

	F7BCREATEBITMASK(v60.lenop1);

	v60.modwritevalw = (v60.op1 >> (v60.bamoffset & 31)) & v60.lenop1;
	if (v60.modwritevalw & ((v60.lenop1 + 1) >> 1))
		v60.modwritevalw |= ~v60.lenop1;

	F7bWriteSecondOperand(2);

	F7BEND();
}

static uint32_t opEXTBFL(void)
{
	uint32_t appw;

	F7bDecodeFirstOperand(BitReadAM, 11);

	appw = v60.lenop1;
	F7BCREATEBITMASK(v60.lenop1);

	v60.modwritevalw = (v60.op1 >> (v60.bamoffset & 31)) & v60.lenop1;
	v60.modwritevalw <<= (32 - appw) & 31;

	F7bWriteSecondOperand(2);

	F7BEND();
}

static uint32_t opSCHBS(uint32_t bSearch1)
{
	uint32_t i, data;
	uint32_t offset;

	F7bDecodeFirstOperand(BitReadAMAddress, 10);

	// Read first uint8_t
	v60.op1 += v60.bamoffset / 8;
	data = V60_READ8(v60.op1);
	offset = v60.bamoffset & 7;

	// Scan bitstring
	for (i = 0; i < v60.lenop1; i++)
	{
		// Update the work register
		R28 = v60.op1;

		// There is a 0 / 1 at current offset?
		if ((bSearch1 && (data&(1 << offset))) ||
			(!bSearch1 && !(data&(1 << offset))))
			break;

		// Next bit please
		offset++;
		if (offset == 8)
		{
			// Next uint8_t please
			offset = 0;
			v60.op1++;
			data = V60_READ8(v60.op1);
		}
	}

	// Set zero if bit not found
	_Z = (i == v60.lenop1);

	// Write to destination the final offset
	v60.modwritevalw = i;
	F7bWriteSecondOperand(2);

	F7BEND();
}

static uint32_t opSCH0BSU(void) { return opSCHBS(0); }
static uint32_t opSCH1BSU(void) { return opSCHBS(1); }

static uint32_t opINSBFR(void)
{
	uint32_t appw;
	F7cDecodeOperands(ReadAM, 2,BitReadAMAddress, 11);

	F7CCREATEBITMASK(v60.lenop1);

	v60.op2 += v60.bamoffset / 8;
	appw = V60_READ32(v60.op2);
	v60.bamoffset &= 7;

	appw &= ~(v60.lenop1 << v60.bamoffset);
	appw |=  (v60.lenop1 & v60.op1) << v60.bamoffset;

	V60_WRITE32(v60.op2, appw);

	F7CEND();
}

static uint32_t opINSBFL(void)
{
	uint32_t appw;
	F7cDecodeOperands(ReadAM, 2,BitReadAMAddress, 11);

	v60.op1 >>= ((32 - v60.lenop1) & 31);

	F7CCREATEBITMASK(v60.lenop1);

	v60.op2 += v60.bamoffset / 8;
	appw = V60_READ32(v60.op2);
	v60.bamoffset &= 7;

	appw &= ~(v60.lenop1 << v60.bamoffset);
	appw |=  (v60.lenop1 & v60.op1) << v60.bamoffset;

	V60_WRITE32(v60.op2, appw);

	F7CEND();
}

static uint32_t opMOVBSD(void)
{
	uint32_t i;
	uint8_t srcdata, dstdata;

	F7bDecodeOperands(BitReadAMAddress, 10, BitReadAMAddress, 10);

//  if (v60.lenop1 != 1)
//  { int a = 1; }

	v60.bamoffset1 += v60.lenop1 - 1;
	v60.bamoffset2 += v60.lenop1 - 1;

	v60.op1 += v60.bamoffset1 / 8;
	v60.op2 += v60.bamoffset2 / 8;

	v60.bamoffset1 &= 7;
	v60.bamoffset2 &= 7;

	srcdata = V60_READ8(v60.op1);
	dstdata = V60_READ8(v60.op2);

	for (i = 0; i < v60.lenop1; i++)
	{
		// Update work registers
		R28 = v60.op1;
		R27 = v60.op2;

		dstdata &= ~(1 << v60.bamoffset2);
		dstdata |= ((srcdata >> v60.bamoffset1) & 1) << v60.bamoffset2;

		if (v60.bamoffset1 == 0)
		{
			v60.bamoffset1 = 8;
			v60.op1--;
			srcdata = V60_READ8(v60.op1);
		}
		if (v60.bamoffset2 == 0)
		{
			V60_WRITE8(v60.op2, dstdata);
			v60.bamoffset2 = 8;
			v60.op2--;
			dstdata = V60_READ8(v60.op2);
		}

		v60.bamoffset1--;
		v60.bamoffset2--;
	}

	// Flush of the final data
	if (v60.bamoffset2 != 7)
		V60_WRITE8(v60.op2, dstdata);

	F7BEND();
}

static uint32_t opMOVBSU(void)
{
	uint32_t i;
	uint8_t srcdata, dstdata;

	F7bDecodeOperands(BitReadAMAddress, 10, BitReadAMAddress, 10);

	v60.op1 += v60.bamoffset1 / 8;
	v60.op2 += v60.bamoffset2 / 8;

	v60.bamoffset1 &= 7;
	v60.bamoffset2 &= 7;

	srcdata = V60_READ8(v60.op1);
	dstdata = V60_READ8(v60.op2);

	for (i = 0; i < v60.lenop1; i++)
	{
		// Update work registers
		R28 = v60.op1;
		R27 = v60.op2;

		dstdata &= ~(1 << v60.bamoffset2);
		dstdata |= ((srcdata >> v60.bamoffset1) & 1) << v60.bamoffset2;

		v60.bamoffset1++;
		v60.bamoffset2++;
		if (v60.bamoffset1 == 8)
		{
			v60.bamoffset1 = 0;
			v60.op1++;
			srcdata = V60_READ8(v60.op1);
		}
		if (v60.bamoffset2 == 8)
		{
			V60_WRITE8(v60.op2, dstdata);
			v60.bamoffset2 = 0;
			v60.op2++;
			dstdata = V60_READ8(v60.op2);
		}
	}

	// Flush of the final data
	if (v60.bamoffset2 != 0)
		V60_WRITE8(v60.op2, dstdata);

	F7BEND();
}

static uint32_t opADDDC(void)
{
	uint8_t appb;
	uint8_t src, dst;

	F7cDecodeOperands(ReadAM, 0, ReadAMAddress, 0);

	if (v60.lenop1 != 0)
	{
		V60_LOG("ADDDC %x (pat: %x)\n", v60.op1, v60.lenop1);
	}

	F7CLOADOP2BYTE(appb);

	src = (uint8_t)(v60.op1 >> 4) * 10 + (uint8_t)(v60.op1 & 0xF);
	dst = (appb >> 4) * 10 + (appb & 0xF);

	appb = src + dst + (_CY?1:0);

	if (appb >= 100)
	{
		appb -= 100;
		_CY = 1;
	}
	else
		_CY = 0;

	// compute z flag:
	// cleared if result non-zero or carry generated
	// unchanged otherwise
	if (appb != 0 || _CY)
		_Z = 0;

	appb = ((appb / 10) * 16) | (appb % 10);

	F7CSTOREOP2BYTE();
	F7CEND();
}

static uint32_t opSUBDC(void)
{
	int8_t appb;
	uint32_t src, dst;

	F7cDecodeOperands(ReadAM, 0, ReadAMAddress, 0);

	if (v60.lenop1 != 0)
	{
		V60_LOG("SUBDC %x (pat: %x)\n", v60.op1, v60.lenop1);
	}

	F7CLOADOP2BYTE(appb);

	src = (uint32_t)(v60.op1 >> 4) * 10 + (uint32_t)(v60.op1 & 0xF);
	dst = ((appb & 0xF0) >> 4) * 10 + (appb & 0xF);

	// Note that this APPB must be SIGNED!
	appb = (int32_t)dst - (int32_t)src - (_CY?1:0);

	if (appb < 0)
	{
		appb += 100;
		_CY = 1;
	}
	else
		_CY = 0;

	// compute z flag:
	// cleared if result non-zero or carry generated
	// unchanged otherwise
	if (appb != 0 || _CY)
		_Z = 0;

	appb = ((appb / 10) * 16) | (appb % 10);

	F7CSTOREOP2BYTE();
	F7CEND();
}

static uint32_t opSUBRDC(void)
{
	int8_t appb;
	uint32_t src, dst;

	F7cDecodeOperands(ReadAM, 0, ReadAMAddress, 0);

	if (v60.lenop1 != 0)
	{
		V60_LOG("SUBRDC %x (pat: %x)\n", v60.op1, v60.lenop1);
	}

	F7CLOADOP2BYTE(appb);

	src = (uint32_t)(v60.op1 >> 4) * 10 + (uint32_t)(v60.op1 & 0xF);
	dst = ((appb & 0xF0) >> 4) * 10 + (appb & 0xF);

	// Note that this APPB must be SIGNED!
	appb = (int32_t)src - (int32_t)dst - (_CY?1:0);

	if (appb < 0)
	{
		appb += 100;
		_CY = 1;
	}
	else
		_CY = 0;

	// compute z flag:
	// cleared if result non-zero or carry generated
	// unchanged otherwise
	if (appb != 0 || _CY)
		_Z = 0;

	appb = ((appb / 10) * 16) | (appb % 10);

	F7CSTOREOP2BYTE();
	F7CEND();
}

static uint32_t opCVTDPZ(void)
{
	uint16_t apph;

	F7cDecodeOperands(ReadAM, 0, ReadAMAddress, 1);

	apph = (uint16_t)(((v60.op1 >> 4) & 0xF) | ((v60.op1 & 0xF) << 8));
	apph |= (v60.lenop1);
	apph |= (v60.lenop1 << 8);

	// Z flag is unchanged if src is zero, cleared otherwise
	if (v60.op1 != 0) _Z = 0;

	F7CSTOREOP2HALF();
	F7CEND();
}

static uint32_t opCVTDZP(void)
{
	uint8_t appb;
	F7cDecodeOperands(ReadAM, 1, ReadAMAddress, 0);

	if ((v60.op1 & 0xF0) != (v60.lenop1 & 0xF0) || ((v60.op1 >> 8) & 0xF0) != (v60.lenop1 & 0xF0))
	{
		// Decimal exception
		V60_LOG("CVTD.ZP Decimal exception #1!\n");
	}

	if ((v60.op1 & 0xF) > 9 || ((v60.op1 >> 8) & 0xF) > 9)
	{
		// Decimal exception
		V60_LOG("CVTD.ZP Decimal exception #2!\n");
	}

	appb = (uint8_t)(((v60.op1 >> 8) & 0xF) | ((v60.op1 & 0xF) << 4));
	if (appb != 0) _Z = 0;

	F7CSTOREOP2BYTE();
	F7CEND();
}

static uint32_t op58UNHANDLED(void)
{
	V60_FATAL("Unhandled 58 opcode at PC: /%06x\n", PC);
}

static uint32_t op5AUNHANDLED(void)
{
	V60_FATAL("Unhandled 5A opcode at PC: /%06x\n", PC);
}

static uint32_t op5BUNHANDLED(void)
{
	V60_FATAL("Unhandled 5B opcode at PC: /%06x\n", PC);
}

static uint32_t op5DUNHANDLED(void)
{
	V60_FATAL("Unhandled 5D opcode at PC: /%06x\n", PC);
}

static uint32_t op59UNHANDLED(void)
{
	V60_FATAL("Unhandled 59 opcode at PC: /%06x\n", PC);
}

static const am_func s_Op59Table[32] =
{
	opADDDC,
	opSUBDC,
	opSUBRDC,
	op59UNHANDLED,
	op59UNHANDLED,
	op59UNHANDLED,
	op59UNHANDLED,
	op59UNHANDLED,
	op59UNHANDLED,
	op59UNHANDLED,
	op59UNHANDLED,
	op59UNHANDLED,
	op59UNHANDLED,
	op59UNHANDLED,
	op59UNHANDLED,
	op59UNHANDLED,
	opCVTDPZ,
	op59UNHANDLED,
	op59UNHANDLED,
	op59UNHANDLED,
	op59UNHANDLED,
	op59UNHANDLED,
	op59UNHANDLED,
	op59UNHANDLED,
	opCVTDZP,
	op59UNHANDLED,
	op59UNHANDLED,
	op59UNHANDLED,
	op59UNHANDLED,
	op59UNHANDLED,
	op59UNHANDLED,
	op59UNHANDLED
};


static const am_func s_Op5BTable[32] =
{
	opSCH0BSU,
	op5BUNHANDLED,
	opSCH1BSU,
		op5BUNHANDLED,
	op5BUNHANDLED,
	op5BUNHANDLED,
	op5BUNHANDLED,
	op5BUNHANDLED,
	opMOVBSU,
	opMOVBSD,
	op5BUNHANDLED,
	op5BUNHANDLED,
	op5BUNHANDLED,
	op5BUNHANDLED,
	op5BUNHANDLED,
	op5BUNHANDLED,
	op5BUNHANDLED,
	op5BUNHANDLED,
	op5BUNHANDLED,
	op5BUNHANDLED,
	op5BUNHANDLED,
	op5BUNHANDLED,
	op5BUNHANDLED,
	op5BUNHANDLED,
	op5BUNHANDLED,
	op5BUNHANDLED,
	op5BUNHANDLED,
	op5BUNHANDLED,
	op5BUNHANDLED,
	op5BUNHANDLED,
	op5BUNHANDLED,
	op5BUNHANDLED
};


static const am_func s_Op5DTable[32] =
{
	op5DUNHANDLED,
	op5DUNHANDLED,
	op5DUNHANDLED,
	op5DUNHANDLED,
	op5DUNHANDLED,
	op5DUNHANDLED,
	op5DUNHANDLED,
	op5DUNHANDLED,
	opEXTBFS,
	opEXTBFZ,
	opEXTBFL,
	op5DUNHANDLED,
	op5DUNHANDLED,
	op5DUNHANDLED,
	op5DUNHANDLED,
	op5DUNHANDLED,
	op5DUNHANDLED,
	op5DUNHANDLED,
	op5DUNHANDLED,
	op5DUNHANDLED,
	op5DUNHANDLED,
	op5DUNHANDLED,
	op5DUNHANDLED,
	op5DUNHANDLED,
	opINSBFR,
	opINSBFL,
	op5DUNHANDLED,
	op5DUNHANDLED,
	op5DUNHANDLED,
	op5DUNHANDLED,
	op5DUNHANDLED,
	op5DUNHANDLED
};

static const am_func s_Op58Table[32] =
{
	opCMPCB,
	opCMPCFB,
	opCMPCSB,
	op58UNHANDLED,
	op58UNHANDLED,
	op58UNHANDLED,
	op58UNHANDLED,
	op58UNHANDLED,
	opMOVCUB,
	opMOVCDB,
	opMOVCFUB,
	opMOVCFDB,
	opMOVCSUB,
	op58UNHANDLED,
	op58UNHANDLED,
	op58UNHANDLED,
	op58UNHANDLED,
	op58UNHANDLED,
	op58UNHANDLED,
	op58UNHANDLED,
	op58UNHANDLED,
	op58UNHANDLED,
	op58UNHANDLED,
	op58UNHANDLED,
	opSCHCUB,
	opSCHCDB,
	opSKPCUB,
	opSKPCDB,
	op58UNHANDLED,
	op58UNHANDLED,
	op58UNHANDLED,
	op58UNHANDLED
};

static const am_func s_Op5ATable[32] =
{
	opCMPCH,
	opCMPCFH,
	opCMPCSH,
	op5AUNHANDLED,
	op5AUNHANDLED,
	op5AUNHANDLED,
	op5AUNHANDLED,
	op5AUNHANDLED,
	opMOVCUH,
	opMOVCDH,
	opMOVCFUH,
	opMOVCFDH,
	opMOVCSUH,
	op5AUNHANDLED,
	op5AUNHANDLED,
	op5AUNHANDLED,
	op5AUNHANDLED,
	op5AUNHANDLED,
	op5AUNHANDLED,
	op5AUNHANDLED,
	op5AUNHANDLED,
	op5AUNHANDLED,
	op5AUNHANDLED,
	op5AUNHANDLED,
	opSCHCUH,
	opSCHCDH,
	opSKPCUH,
	opSKPCDH,
	op5AUNHANDLED,
	op5AUNHANDLED,
	op5AUNHANDLED,
	op5AUNHANDLED
};

static uint32_t op58(void)
{
	v60.subop = OpRead8(PC + 1);

	return s_Op58Table[v60.subop & 0x1F]();
}

static uint32_t op5A(void)
{
	v60.subop = OpRead8(PC + 1);

	return s_Op5ATable[v60.subop & 0x1F]();
}

static uint32_t op5B(void)
{
	v60.subop = OpRead8(PC + 1);

	return s_Op5BTable[v60.subop & 0x1F]();
}

static uint32_t op5D(void)
{
	v60.subop = OpRead8(PC + 1);

	return s_Op5DTable[v60.subop & 0x1F]();
}

static uint32_t op59(void)
{
	v60.subop = OpRead8(PC + 1);

	return s_Op59Table[v60.subop & 0x1F]();
}
