/* Copyright (c) Farfetch'd, R. Belmont
 * Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Ported from MAME 0.289's src/devices/cpu/v60/op12.hxx (BSD-3-Clause, copyright Farfetch'd and
 * R. Belmont); see LICENSES/BSD-3-Clause-MAME.txt. Part of v60.inc, which includes it. */
/*
 * DIVX: the second operand should be treated as dword instead of word
 * GETATE, GETPTE and GETRA should not be used
 * UPDPSW: _CY and _OV must be cleared or unchanged? I suppose
 *   cleared, like TEST being done on the mask operand.
 * MOVT: I cannot understand exactly what happens to the result
 *   when an overflow occurs
 *
 * Unimplemented opcodes:
 * ROTC, UPDATE, UPDPTE
 */


/*
 *  Macro to access data in operands decoded with ReadAMAddress()
 */

#define F12LOADOPBYTE(num)                          \
	if (v60.flag##num)                                \
		appb = (uint8_t)v60.reg[v60.op##num];         \
	else                                                \
		appb = V60_READ8(v60.op##num);

#define F12LOADOPHALF(num)                          \
	if (v60.flag##num)                                \
		apph = (uint16_t)v60.reg[v60.op##num];        \
	else                                                \
		apph = V60_READ16(v60.op##num);

#define F12LOADOPWORD(num)                          \
	if (v60.flag##num)                                \
		appw = v60.reg[v60.op##num];                \
	else                                                \
		appw = V60_READ32(v60.op##num);

#define F12STOREOPBYTE(num)                         \
	if (v60.flag##num)                                \
		SETREG8(v60.reg[v60.op##num], appb);        \
	else                                                \
		V60_WRITE8(v60.op##num, appb);

#define F12STOREOPHALF(num)                         \
	if (v60.flag##num)                                \
		SETREG16(v60.reg[v60.op##num], apph);       \
	else                                                \
		V60_WRITE16(v60.op##num, apph);

#define F12STOREOPWORD(num)                         \
	if (v60.flag##num)                                \
		v60.reg[v60.op##num] = appw;                \
	else                                                \
		V60_WRITE32(v60.op##num, appw);

#define F12LOADOP1BYTE()  F12LOADOPBYTE(1)
#define F12LOADOP1HALF()  F12LOADOPHALF(1)
#define F12LOADOP1WORD()  F12LOADOPWORD(1)

#define F12LOADOP2BYTE()  F12LOADOPBYTE(2)
#define F12LOADOP2HALF()  F12LOADOPHALF(2)
#define F12LOADOP2WORD()  F12LOADOPWORD(2)

#define F12STOREOP1BYTE()  F12STOREOPBYTE(1)
#define F12STOREOP1HALF()  F12STOREOPHALF(1)
#define F12STOREOP1WORD()  F12STOREOPWORD(1)

#define F12STOREOP2BYTE()  F12STOREOPBYTE(2)
#define F12STOREOP2HALF()  F12STOREOPHALF(2)
#define F12STOREOP2WORD()  F12STOREOPWORD(2)

#define F12END()                                  \
	return v60.amlength1 + v60.amlength2 + 2;


// Decode the first operand of the instruction and prepare
// writing to the second operand.
static void F12DecodeFirstOperand(am_func DecodeOp1, uint8_t dim1)
{
	v60.instflags = OpRead8(PC + 1);

	// Check if F1 or F2
	if (v60.instflags & 0x80)
	{
		v60.moddim = dim1;
		v60.modm = v60.instflags & 0x40;
		v60.modadd = PC + 2;
		v60.amlength1 = DecodeOp1();
		v60.op1 = v60.amout;
		v60.flag1 = v60.amflag;
	}
	else
	{
		// Check D flag
		if (v60.instflags & 0x20)
		{
			v60.moddim = dim1;
			v60.modm = v60.instflags & 0x40;
			v60.modadd = PC + 2;
			v60.amlength1 = DecodeOp1();
			v60.op1 = v60.amout;
			v60.flag1 = v60.amflag;
		}
		else
		{
			if (DecodeOp1 == ReadAM)
			{
				switch (dim1)
				{
				case 0:
					v60.op1 = (uint8_t)v60.reg[v60.instflags & 0x1F];
					break;
				case 1:
					v60.op1 = (uint16_t)v60.reg[v60.instflags & 0x1F];
					break;
				case 2:
					v60.op1 = v60.reg[v60.instflags & 0x1F];
					break;
				}

				v60.flag1 = 0;
			}
			else
			{
				v60.flag1 = 1;
				v60.op1 = v60.instflags & 0x1F;
			}

			v60.amlength1 = 0;
		}
	}
}

static void F12WriteSecondOperand(uint8_t dim2)
{
	v60.moddim = dim2;

	// Check if F1 or F2
	if (v60.instflags & 0x80)
	{
		v60.modm = v60.instflags & 0x20;
		v60.modadd = PC + 2 + v60.amlength1;
		v60.moddim = dim2;
		v60.amlength2 = WriteAM();
	}
	else
	{
		// Check D flag
		if (v60.instflags & 0x20)
		{
			switch (dim2)
			{
			case 0:
				SETREG8(v60.reg[v60.instflags & 0x1F], v60.modwritevalb);
				break;
			case 1:
				SETREG16(v60.reg[v60.instflags & 0x1F], v60.modwritevalh);
				break;
			case 2:
				v60.reg[v60.instflags & 0x1F] = v60.modwritevalw;
				break;
			}

			v60.amlength2 = 0;
		}
		else
		{
			v60.modm = v60.instflags & 0x40;
			v60.modadd = PC + 2;
			v60.moddim = dim2;
			v60.amlength2 = WriteAM();
		}
	}
}



// Decode both format 1 / 2 operands
static void F12DecodeOperands(am_func DecodeOp1, uint8_t dim1, am_func DecodeOp2, uint8_t dim2)
{
	uint8_t _if12 = OpRead8(PC + 1);

	// Check if F1 or F2
	if (_if12 & 0x80)
	{
		v60.moddim = dim1;
		v60.modm = _if12 & 0x40;
		v60.modadd = PC + 2;
		v60.amlength1 = DecodeOp1();
		v60.op1 = v60.amout;
		v60.flag1 = v60.amflag;

		v60.moddim = dim2;
		v60.modm = _if12 & 0x20;
		v60.modadd = PC + 2 + v60.amlength1;
		v60.amlength2 = DecodeOp2();
		v60.op2 = v60.amout;
		v60.flag2 = v60.amflag;
	}
	else
	{
		// Check D flag
		if (_if12 & 0x20)
		{
			if (DecodeOp2 == ReadAMAddress)
			{
				v60.op2 = _if12 & 0x1F;
				v60.flag2 = 1;
			}
			else
			{
				switch (dim2)
				{
				case 0:
					v60.op2 = (uint8_t)v60.reg[_if12 & 0x1F];
					break;
				case 1:
					v60.op2 = (uint16_t)v60.reg[_if12 & 0x1F];
					break;
				case 2:
					v60.op2 = v60.reg[_if12 & 0x1F];
					break;
				}
			}

			v60.amlength2 = 0;

			v60.moddim = dim1;
			v60.modm = _if12 & 0x40;
			v60.modadd = PC + 2;
			v60.amlength1 = DecodeOp1();
			v60.op1 = v60.amout;
			v60.flag1 = v60.amflag;
		}
		else
		{
			if (DecodeOp1 == ReadAMAddress)
			{
				v60.op1 = _if12 & 0x1F;
				v60.flag1 = 1;
			}
			else
			{
				switch (dim1)
				{
				case 0:
					v60.op1 = (uint8_t)v60.reg[_if12 & 0x1F];
					break;
				case 1:
					v60.op1 = (uint16_t)v60.reg[_if12 & 0x1F];
					break;
				case 2:
					v60.op1 = v60.reg[_if12 & 0x1F];
					break;
				}
			}
			v60.amlength1 = 0;

			v60.moddim = dim2;
			v60.modm = _if12 & 0x40;
			v60.modadd = PC + 2 + v60.amlength1;
			v60.amlength2 = DecodeOp2();
			v60.op2 = v60.amout;
			v60.flag2 = v60.amflag;
		}
	}
}

static uint32_t opADDB(void) /* TRUSTED (C too!)*/
{
	uint8_t appb;
	F12DecodeOperands(ReadAM, 0,ReadAMAddress, 0);

	F12LOADOP2BYTE();

	ADDB(appb, (uint8_t)v60.op1, 0);

	F12STOREOP2BYTE();
	F12END();
}

static uint32_t opADDH(void) /* TRUSTED (C too!)*/
{
	uint16_t apph;
	F12DecodeOperands(ReadAM, 1,ReadAMAddress, 1);

	F12LOADOP2HALF();

	ADDW(apph, (uint16_t)v60.op1, 0);

	F12STOREOP2HALF();
	F12END();
}

static uint32_t opADDW(void) /* TRUSTED (C too!) */
{
	uint32_t appw;
	F12DecodeOperands(ReadAM, 2,ReadAMAddress, 2);

	F12LOADOP2WORD();

	ADDL(appw, (uint32_t)v60.op1, 0);

	F12STOREOP2WORD();
	F12END();
}

static uint32_t opADDCB(void)
{
	uint8_t appb;
	F12DecodeOperands(ReadAM, 0,ReadAMAddress, 0);

	F12LOADOP2BYTE();

	ADDB(appb, (uint8_t)v60.op1, _CY?1:0);

	F12STOREOP2BYTE();
	F12END();
}

static uint32_t opADDCH(void)
{
	uint16_t apph;
	F12DecodeOperands(ReadAM, 1,ReadAMAddress, 1);

	F12LOADOP2HALF();

	ADDW(apph, (uint16_t)v60.op1, _CY?1:0);

	F12STOREOP2HALF();
	F12END();
}

static uint32_t opADDCW(void)
{
	uint32_t appw;
	F12DecodeOperands(ReadAM, 2,ReadAMAddress, 2);

	F12LOADOP2WORD();

	ADDL(appw, (uint32_t)v60.op1, _CY?1:0);

	F12STOREOP2WORD();
	F12END();
}

static uint32_t opANDB(void) /* TRUSTED */
{
	uint8_t appb;
	F12DecodeOperands(ReadAM, 0,ReadAMAddress, 0);

	F12LOADOP2BYTE();

	appb &= v60.op1;
	_OV = 0;
	_S = ((appb & 0x80) != 0);
	_Z = (appb == 0);

	F12STOREOP2BYTE();
	F12END();
}

static uint32_t opANDH(void) /* TRUSTED */
{
	uint16_t apph;
	F12DecodeOperands(ReadAM, 1,ReadAMAddress, 1);

	F12LOADOP2HALF();

	apph &= v60.op1;
	_OV = 0;
	_S = ((apph & 0x8000) != 0);
	_Z = (apph == 0);

	F12STOREOP2HALF();
	F12END();
}

static uint32_t opANDW(void) /* TRUSTED */
{
	uint32_t appw;
	F12DecodeOperands(ReadAM, 2,ReadAMAddress, 2);

	F12LOADOP2WORD();

	appw &= v60.op1;
	_OV = 0;
	_S = ((appw & 0x80000000) != 0);
	_Z = (appw == 0);

	F12STOREOP2WORD();
	F12END();
}

static uint32_t opCALL(void) /* TRUSTED */
{
	F12DecodeOperands(ReadAMAddress, 0,ReadAMAddress, 2);

	SP -= 4;
	V60_WRITE32(SP, AP);
	AP = v60.op2;

	SP -= 4;
	V60_WRITE32(SP, PC + v60.amlength1 + v60.amlength2 + 2);
	PC = v60.op1;

	return 0;
}

static uint32_t opCHKAR(void)
{
	F12DecodeOperands(ReadAM, 0,ReadAM, 0);

	// No MMU and memory permissions yet @@@
	_Z = 1;
	_CY = 0;
	_S = 0;

	F12END();
}

static uint32_t opCHKAW(void)
{
	F12DecodeOperands(ReadAM, 0,ReadAM, 0);

	// No MMU and memory permissions yet @@@
	_Z = 1;
	_CY = 0;
	_S = 0;

	F12END();
}

static uint32_t opCHKAE(void)
{
	F12DecodeOperands(ReadAM, 0,ReadAM, 0);

	// No MMU and memory permissions yet @@@
	_Z = 1;
	_CY = 0;
	_S = 0;

	F12END();
}

static uint32_t opCHLVL(void)
{
	uint32_t oldPSW;

	F12DecodeOperands(ReadAM, 0,ReadAM, 0);

	if (v60.op1 > 3)
	{
		V60_FATAL("Illegal data field on opCHLVL, PC=%x\n", PC);
	}

	oldPSW = v60_update_psw_for_exception(0, v60.op1);

	SP -= 4;
	V60_WRITE32(SP, v60.op2);

	SP -= 4;
	V60_WRITE32(SP, EXCEPTION_CODE_AND_SIZE(0x1800 + v60.op1 * 0x100, 8));

	SP -= 4;
	V60_WRITE32(SP, oldPSW);

	SP -= 4;
	V60_WRITE32(SP, PC + v60.amlength1 + v60.amlength2 + 2);

	PC = GETINTVECT(24 + v60.op1);

	return 0;
}

static uint32_t opCLR1(void) /* TRUSTED */
{
	uint32_t appw;
	F12DecodeOperands(ReadAM, 2,ReadAMAddress, 2);

	F12LOADOP2WORD();

	_CY = ((appw & (1u << (v60.op1 & 31))) != 0);
	_Z = !(_CY);

	appw &= ~(1u << (v60.op1 & 31));

	F12STOREOP2WORD();
	F12END();
}

static uint32_t opCMPB(void) /* TRUSTED (C too!) */
{
	uint8_t appb;
	F12DecodeOperands(ReadAM, 0,ReadAM, 0);

	appb = (uint8_t)v60.op2;
	SUBB(appb, (uint8_t)v60.op1, 0);

	F12END();
}

static uint32_t opCMPH(void) /* TRUSTED (C too!) */
{
	uint16_t apph;
	F12DecodeOperands(ReadAM, 1,ReadAM, 1);

	apph = (uint16_t)v60.op2;
	SUBW(apph, (uint16_t)v60.op1, 0);

	F12END();
}


static uint32_t opCMPW(void) /* TRUSTED (C too!)*/
{
	F12DecodeOperands(ReadAM, 2,ReadAM, 2);

	SUBL(v60.op2, (uint32_t)v60.op1, 0);

	F12END();
}

static uint32_t opDIVB(void) /* TRUSTED */
{
	uint8_t appb;
	F12DecodeOperands(ReadAM, 0,ReadAMAddress, 0);

	F12LOADOP2BYTE();

	_OV = ((appb == 0x80) && (v60.op1 == 0xFF));
	if (v60.op1 && !_OV)
		appb= (int8_t)appb / (int8_t)v60.op1;
	_Z = (appb == 0);
	_S = ((appb & 0x80) != 0);

	F12STOREOP2BYTE();
	F12END();
}

static uint32_t opDIVH(void) /* TRUSTED */
{
	uint16_t apph;
	F12DecodeOperands(ReadAM, 1,ReadAMAddress, 1);

	F12LOADOP2HALF();

	_OV = ((apph == 0x8000) && (v60.op1 == 0xFFFF));
	if (v60.op1 && !_OV)
		apph = (int16_t)apph / (int16_t)v60.op1;
	_Z = (apph == 0);
	_S = ((apph & 0x8000) != 0);

	F12STOREOP2HALF();
	F12END();
}

static uint32_t opDIVW(void) /* TRUSTED */
{
	uint32_t appw;
	F12DecodeOperands(ReadAM, 2,ReadAMAddress, 2);

	F12LOADOP2WORD();

	_OV = ((appw == 0x80000000) && (v60.op1 == 0xFFFFFFFF));
	if (v60.op1 && !_OV)
		appw = (int32_t)appw / (int32_t)v60.op1;
	_Z = (appw == 0);
	_S = ((appw & 0x80000000) != 0);

	F12STOREOP2WORD();
	F12END();
}

static uint32_t opDIVX(void)
{
	int32_t a, b;
	int64_t dv;

	F12DecodeOperands(ReadAM, 2,ReadAMAddress, 3);

	if (v60.flag2)
		dv = ((uint64_t)v60.reg[(v60.op2 & 0x1F) + 1] << 32) | v60.reg[v60.op2 & 0x1F];
	else
		dv = V60_READ64(v60.op2);

	a = div_64x32_rem(dv, v60.op1, &b);

	_S = ((a & 0x80000000) != 0);
	_Z = (a == 0);

	if (v60.flag2)
	{
		v60.reg[v60.op2 & 0x1F] = a;
		v60.reg[(v60.op2 & 0x1F) + 1] = b;
	}
	else
	{
		V60_WRITE32(v60.op2, a);
		V60_WRITE32(v60.op2 + 4, b);
	}

	F12END();
}

static uint32_t opDIVUX(void)
{
	uint32_t a, b;
	uint64_t dv;

	F12DecodeOperands(ReadAM, 2,ReadAMAddress, 3);

	if (v60.flag2)
		dv = ((uint64_t)v60.reg[(v60.op2 & 0x1F) + 1] << 32) | v60.reg[v60.op2 & 0x1F];
	else
		dv = V60_READ64(v60.op2);

	a = divu_64x32_rem(dv, v60.op1, &b);

	_S = ((a & 0x80000000) != 0);
	_Z = (a == 0);

	if (v60.flag2)
	{
		v60.reg[v60.op2 & 0x1F] = a;
		v60.reg[(v60.op2 & 0x1F) + 1] = b;
	}
	else
	{
		V60_WRITE32(v60.op2, a);
		V60_WRITE32(v60.op2 + 4, b);
	}

	F12END();
}


static uint32_t opDIVUB(void) /* TRUSTED */
{
	uint8_t appb;
	F12DecodeOperands(ReadAM, 0,ReadAMAddress, 0);

	F12LOADOP2BYTE();

	_OV = 0;
	if (v60.op1)  appb /= (uint8_t)v60.op1;
	_Z = (appb == 0);
	_S = ((appb & 0x80) != 0);

	F12STOREOP2BYTE();
	F12END();
}

static uint32_t opDIVUH(void) /* TRUSTED */
{
	uint16_t apph;
	F12DecodeOperands(ReadAM, 1,ReadAMAddress, 1);

	F12LOADOP2HALF();

	_OV = 0;
	if (v60.op1)  apph /= (uint16_t)v60.op1;
	_Z = (apph == 0);
	_S = ((apph & 0x8000) != 0);

	F12STOREOP2HALF();
	F12END();
}

static uint32_t opDIVUW(void) /* TRUSTED */
{
	uint32_t appw;
	F12DecodeOperands(ReadAM, 2,ReadAMAddress, 2);

	F12LOADOP2WORD();

	_OV = 0;
	if (v60.op1)  appw /= v60.op1;
	_Z = (appw == 0);
	_S = ((appw & 0x80000000) != 0);

	F12STOREOP2WORD();
	F12END();
}

static uint32_t opINB(void)
{
	F12DecodeFirstOperand(ReadAMAddress, 0);
	v60.modwritevalb = V60_IN8(v60.op1);

	if ( v60.stall_io )
	{
		v60.stall_io = 0;
		return 0;
	}

	F12WriteSecondOperand(0);
	F12END();
}

static uint32_t opINH(void)
{
	F12DecodeFirstOperand(ReadAMAddress, 1);
	v60.modwritevalh = V60_IN16(v60.op1);

	if ( v60.stall_io )
	{
		v60.stall_io = 0;
		return 0;
	}

	F12WriteSecondOperand(1);
	F12END();
}

static uint32_t opINW(void)
{
	F12DecodeFirstOperand(ReadAMAddress, 2);
	v60.modwritevalw = V60_IN32(v60.op1);

	if ( v60.stall_io )
	{
		v60.stall_io = 0;
		return 0;
	}

	F12WriteSecondOperand(2);
	F12END();
}

static uint32_t opLDPR(void)
{
	F12DecodeOperands(ReadAMAddress, 2,ReadAM, 2);
	if (v60.op2 <= 28)
	{
		if (v60.flag1)  // an immediate leaves it clear (am2Immediate)
			v60.reg[v60.op2 + 36] = v60.reg[v60.op1];
		else
			v60.reg[v60.op2 + 36] = v60.op1;
	}
	else
	{
		V60_FATAL("Invalid operand on LDPR PC=%x\n", PC);
	}
	F12END();
}

static uint32_t opLDTASK(void)
{
	int i;
	F12DecodeOperands(ReadAMAddress, 2,ReadAM, 2);

	v60WritePSW(v60ReadPSW() & 0xefffffff);

	TR = v60.op2;

	TKCW = V60_READ32(v60.op2);
	v60.op2 += 4;
	if(SYCW & 0x100) {
		L0SP = V60_READ32(v60.op2);
		v60.op2 += 4;
	}
	if(SYCW & 0x200) {
		L1SP = V60_READ32(v60.op2);
		v60.op2 += 4;
	}
	if(SYCW & 0x400) {
		L2SP = V60_READ32(v60.op2);
		v60.op2 += 4;
	}
	if(SYCW & 0x800) {
		L3SP = V60_READ32(v60.op2);
		v60.op2 += 4;
	}

	v60ReloadStack();

	// 31 registers supported, _not_ 32
	for(i = 0; i < 31; i++)
		if(v60.op1 & (1 << i)) {
			v60.reg[i] = V60_READ32(v60.op2);
			v60.op2 += 4;
		}

	// #### Ignore the virtual addressing crap.

	F12END();
}

static uint32_t opMOVD(void) /* TRUSTED */
{
	uint64_t d;

	F12DecodeOperands(ReadAMAddress, 3,ReadAMAddress, 3);

	if (v60.flag1)
		d = ((uint64_t)v60.reg[(v60.op1 & 0x1F) + 1] << 32) | v60.reg[v60.op1 & 0x1F];
	else
		d = V60_READ64(v60.op1);

	if (v60.flag2)
	{
		v60.reg[v60.op2 & 0x1F] = (uint32_t)d;
		v60.reg[(v60.op2 & 0x1F) + 1] = (uint32_t)(d >> 32);
	}
	else
		V60_WRITE64(v60.op2, d);

	F12END();
}

static uint32_t opMOVB(void) /* TRUSTED */
{
	F12DecodeFirstOperand(ReadAM, 0);
	v60.modwritevalb = (uint8_t)v60.op1;
	F12WriteSecondOperand(0);
	F12END();
}

static uint32_t opMOVH(void) /* TRUSTED */
{
	F12DecodeFirstOperand(ReadAM, 1);
	v60.modwritevalh = (uint16_t)v60.op1;
	F12WriteSecondOperand(1);
	F12END();
}

static uint32_t opMOVW(void) /* TRUSTED */
{
	F12DecodeFirstOperand(ReadAM, 2);
	v60.modwritevalw = v60.op1;
	F12WriteSecondOperand(2);
	F12END();
}

static uint32_t opMOVEAB(void) /* TRUSTED */
{
	F12DecodeFirstOperand(ReadAMAddress, 0);
	v60.modwritevalw = v60.op1;
	F12WriteSecondOperand(2);
	F12END();
}

static uint32_t opMOVEAH(void) /* TRUSTED */
{
	F12DecodeFirstOperand(ReadAMAddress, 1);
	v60.modwritevalw = v60.op1;
	F12WriteSecondOperand(2);
	F12END();
}

static uint32_t opMOVEAW(void) /* TRUSTED */
{
	F12DecodeFirstOperand(ReadAMAddress, 2);
	v60.modwritevalw = v60.op1;
	F12WriteSecondOperand(2);
	F12END();
}

static uint32_t opMOVSBH(void) /* TRUSTED */
{
	F12DecodeFirstOperand(ReadAM, 0);
	v60.modwritevalh = (int8_t)(v60.op1 & 0xFF);
	F12WriteSecondOperand(1);
	F12END();
}

static uint32_t opMOVSBW(void) /* TRUSTED */
{
	F12DecodeFirstOperand(ReadAM, 0);
	v60.modwritevalw = (int8_t)(v60.op1 & 0xFF);
	F12WriteSecondOperand(2);
	F12END();
}

static uint32_t opMOVSHW(void) /* TRUSTED */
{
	F12DecodeFirstOperand(ReadAM, 1);
	v60.modwritevalw = (int16_t)(v60.op1 & 0xFFFF);
	F12WriteSecondOperand(2);
	F12END();
}

static uint32_t opMOVTHB(void)
{
	F12DecodeFirstOperand(ReadAM, 1);
	v60.modwritevalb = (uint8_t)(v60.op1 & 0xFF);

	// Check for overflow: the truncated bits must match the sign
	//  of the result, otherwise overflow
	if (((v60.modwritevalb & 0x80) == 0x80 && ((v60.op1 & 0xFF00) == 0xFF00)) ||
			((v60.modwritevalb & 0x80) == 0 && ((v60.op1 & 0xFF00) == 0x0000)))
		_OV = 0;
	else
		_OV = 1;

	F12WriteSecondOperand(0);
	F12END();
}

static uint32_t opMOVTWB(void)
{
	F12DecodeFirstOperand(ReadAM, 2);
	v60.modwritevalb = (uint8_t)(v60.op1 & 0xFF);

	// Check for overflow: the truncated bits must match the sign
	//  of the result, otherwise overflow
	if (((v60.modwritevalb & 0x80) == 0x80 && ((v60.op1 & 0xFFFFFF00) == 0xFFFFFF00)) ||
			((v60.modwritevalb & 0x80) == 0 && ((v60.op1 & 0xFFFFFF00) == 0x00000000)))
		_OV = 0;
	else
		_OV = 1;

	F12WriteSecondOperand(0);
	F12END();
}

static uint32_t opMOVTWH(void)
{
	F12DecodeFirstOperand(ReadAM, 2);
	v60.modwritevalh = (uint16_t)(v60.op1 & 0xFFFF);

	// Check for overflow: the truncated bits must match the sign
	//  of the result, otherwise overflow
	if (((v60.modwritevalh & 0x8000) == 0x8000 && ((v60.op1 & 0xFFFF0000) == 0xFFFF0000)) ||
			((v60.modwritevalh & 0x8000) == 0 && ((v60.op1 & 0xFFFF0000) == 0x00000000)))
		_OV = 0;
	else
		_OV = 1;

	F12WriteSecondOperand(1);
	F12END();
}


static uint32_t opMOVZBH(void) /* TRUSTED */
{
	F12DecodeFirstOperand(ReadAM, 0);
	v60.modwritevalh = (uint16_t)v60.op1;
	F12WriteSecondOperand(1);
	F12END();
}

static uint32_t opMOVZBW(void) /* TRUSTED */
{
	F12DecodeFirstOperand(ReadAM, 0);
	v60.modwritevalw = v60.op1;
	F12WriteSecondOperand(2);
	F12END();
}

static uint32_t opMOVZHW(void) /* TRUSTED */
{
	F12DecodeFirstOperand(ReadAM, 1);
	v60.modwritevalw = v60.op1;
	F12WriteSecondOperand(2);
	F12END();
}

static uint32_t opMULB(void)
{
	uint8_t appb;
	uint32_t tmp;
	F12DecodeOperands(ReadAM, 0,ReadAMAddress, 0);

	F12LOADOP2BYTE();

	tmp = (int8_t)appb * (int32_t)(int8_t)v60.op1;
	appb = tmp;
	_Z = (appb == 0);
	_S = ((appb & 0x80) != 0);
	// Overflow when the product doesn't fit (MAME 0.289 tests the high bits, so a negative product overflowed).
	_OV = ((int32_t)tmp != (int8_t)appb);

	F12STOREOP2BYTE();
	F12END();
}

static uint32_t opMULH(void)
{
	uint16_t apph;
	uint32_t tmp;
	F12DecodeOperands(ReadAM, 1,ReadAMAddress, 1);

	F12LOADOP2HALF();

	tmp = (int16_t)apph * (int32_t)(int16_t)v60.op1;
	apph = tmp;
	_Z = (apph == 0);
	_S = ((apph & 0x8000) != 0);
	_OV = ((int32_t)tmp != (int16_t)apph);

	F12STOREOP2HALF();
	F12END();
}

static uint32_t opMULW(void)
{
	uint32_t appw;
	uint64_t tmp;
	F12DecodeOperands(ReadAM, 2,ReadAMAddress, 2);

	F12LOADOP2WORD();

	tmp = mul_32x32(appw, v60.op1);
	appw = tmp;
	_Z = (appw == 0);
	_S = ((appw & 0x80000000) != 0);
	_OV = ((int64_t)tmp != (int32_t)appw);

	F12STOREOP2WORD();
	F12END();
}

static uint32_t opMULUB(void)
{
	uint8_t appb;
	uint32_t tmp;
	F12DecodeOperands(ReadAM, 0,ReadAMAddress, 0);

	F12LOADOP2BYTE();

	tmp = appb * (uint8_t)v60.op1;
	appb = tmp;
	_Z = (appb == 0);
	_S = ((appb & 0x80) != 0);
	_OV = ((tmp >> 8) != 0);

	F12STOREOP2BYTE();
	F12END();
}

static uint32_t opMULUH(void)
{
	uint16_t apph;
	uint32_t tmp;
	F12DecodeOperands(ReadAM, 1,ReadAMAddress, 1);

	F12LOADOP2HALF();

	tmp = (uint32_t)apph * (uint16_t)v60.op1;
	apph = tmp;
	_Z = (apph == 0);
	_S = ((apph & 0x8000) != 0);
	_OV = ((tmp >> 16) != 0);

	F12STOREOP2HALF();
	F12END();
}

static uint32_t opMULUW(void)
{
	uint32_t appw;
	uint64_t tmp;
	F12DecodeOperands(ReadAM, 2,ReadAMAddress, 2);

	F12LOADOP2WORD();

	tmp = mulu_32x32(appw, v60.op1);
	appw = tmp;
	_Z = (appw == 0);
	_S = ((appw & 0x80000000) != 0);
	_OV = ((tmp >> 32) != 0);

	F12STOREOP2WORD();
	F12END();
}

static uint32_t opNEGB(void) /* TRUSTED  (C too!)*/
{
	F12DecodeFirstOperand(ReadAM, 0);

	v60.modwritevalb = 0;
	SUBB(v60.modwritevalb, (int8_t)v60.op1, 0);
	_CY = v60.modwritevalb ? 1 : 0;

	F12WriteSecondOperand(0);
	F12END();
}

static uint32_t opNEGH(void) /* TRUSTED  (C too!)*/
{
	F12DecodeFirstOperand(ReadAM, 1);

	v60.modwritevalh = 0;
	SUBW(v60.modwritevalh, (int16_t)v60.op1, 0);
	_CY = v60.modwritevalh ? 1 : 0;

	F12WriteSecondOperand(1);
	F12END();
}

static uint32_t opNEGW(void) /* TRUSTED  (C too!)*/
{
	F12DecodeFirstOperand(ReadAM, 2);

	v60.modwritevalw = 0;
	SUBL(v60.modwritevalw, (int32_t)v60.op1, 0);
	_CY = v60.modwritevalw ? 1 : 0;

	F12WriteSecondOperand(2);
	F12END();
}

static uint32_t opNOTB(void) /* TRUSTED */
{
	F12DecodeFirstOperand(ReadAM, 0);
	v60.modwritevalb=~v60.op1;

	_OV = 0;
	_S = ((v60.modwritevalb & 0x80) != 0);
	_Z = (v60.modwritevalb == 0);

	F12WriteSecondOperand(0);
	F12END();
}

static uint32_t opNOTH(void) /* TRUSTED */
{
	F12DecodeFirstOperand(ReadAM, 1);
	v60.modwritevalh=~v60.op1;

	_OV = 0;
	_S = ((v60.modwritevalh & 0x8000) != 0);
	_Z = (v60.modwritevalh == 0);

	F12WriteSecondOperand(1);
	F12END();
}

static uint32_t opNOTW(void) /* TRUSTED */
{
	F12DecodeFirstOperand(ReadAM, 2);
	v60.modwritevalw=~v60.op1;

	_OV = 0;
	_S = ((v60.modwritevalw & 0x80000000) != 0);
	_Z = (v60.modwritevalw == 0);

	F12WriteSecondOperand(2);
	F12END();
}

static uint32_t opNOT1(void) /* TRUSTED */
{
	uint32_t appw;
	F12DecodeOperands(ReadAM, 2,ReadAMAddress, 2);

	F12LOADOP2WORD();

	_CY = ((appw & (1u << (v60.op1 & 31))) != 0);
	_Z = !(_CY);

	if (_CY)
		appw &= ~(1u << (v60.op1 & 31));
	else
		appw |= (1u << (v60.op1 & 31));

	F12STOREOP2WORD();
	F12END();
}

static uint32_t opORB(void) /* TRUSTED  (C too!)*/
{
	uint8_t appb;
	F12DecodeOperands(ReadAM, 0,ReadAMAddress, 0);

	F12LOADOP2BYTE();

	ORB(appb, (uint8_t)v60.op1);

	F12STOREOP2BYTE();
	F12END();
}

static uint32_t opORH(void) /* TRUSTED (C too!)*/
{
	uint16_t apph;
	F12DecodeOperands(ReadAM, 1,ReadAMAddress, 1);

	F12LOADOP2HALF();

	ORW(apph, (uint16_t)v60.op1);

	F12STOREOP2HALF();
	F12END();
}

static uint32_t opORW(void) /* TRUSTED (C too!) */
{
	uint32_t appw;
	F12DecodeOperands(ReadAM, 2,ReadAMAddress, 2);

	F12LOADOP2WORD();

	ORL(appw, (uint32_t)v60.op1);

	F12STOREOP2WORD();
	F12END();
}

static uint32_t opOUTB(void)
{
	F12DecodeOperands(ReadAM, 0,ReadAMAddress, 2);
	V60_OUT8(v60.op2,(uint8_t)v60.op1);
	F12END();
}

static uint32_t opOUTH(void)
{
	F12DecodeOperands(ReadAM, 1,ReadAMAddress, 2);
	V60_OUT16(v60.op2,(uint16_t)v60.op1);
	F12END();
}

static uint32_t opOUTW(void)
{
	F12DecodeOperands(ReadAM, 2,ReadAMAddress, 2);
	V60_OUT32(v60.op2, v60.op1);
	F12END();
}

static uint32_t opREMB(void)
{
	uint8_t appb;
	F12DecodeOperands(ReadAM, 0,ReadAMAddress, 0);

	F12LOADOP2BYTE();

	_OV = 0;
	if (v60.op1)
		appb= (int8_t)appb % (int8_t)v60.op1;
	_Z = (appb == 0);
	_S = ((appb & 0x80) != 0);

	F12STOREOP2BYTE();
	F12END();
}

static uint32_t opREMH(void)
{
	uint16_t apph;
	F12DecodeOperands(ReadAM, 1,ReadAMAddress, 1);

	F12LOADOP2HALF();

	_OV = 0;
	if (v60.op1)
		apph = (int16_t)apph % (int16_t)v60.op1;
	_Z = (apph == 0);
	_S = ((apph & 0x8000) != 0);

	F12STOREOP2HALF();
	F12END();
}

static uint32_t opREMW(void)
{
	uint32_t appw;
	F12DecodeOperands(ReadAM, 2,ReadAMAddress, 2);

	F12LOADOP2WORD();

	_OV = 0;
	if (v60.op1 == 0xFFFFFFFF)
	{
		// The remainder is 0 (MAME's % traps on 0x80000000 % -1, as the host's divide does).
		if (appw == 0x80000000)
			V60_UB();
		appw = 0;
	}
	else if (v60.op1)
		appw = (int32_t)appw % (int32_t)v60.op1;
	_Z = (appw == 0);
	_S = ((appw & 0x80000000) != 0);

	F12STOREOP2WORD();
	F12END();
}

static uint32_t opREMUB(void)
{
	uint8_t appb;
	F12DecodeOperands(ReadAM, 0,ReadAMAddress, 0);

	F12LOADOP2BYTE();

	_OV = 0;
	if (v60.op1)
		appb %= (uint8_t)v60.op1;
	_Z = (appb == 0);
	_S = ((appb & 0x80) != 0);

	F12STOREOP2BYTE();
	F12END();
}

static uint32_t opREMUH(void)
{
	uint16_t apph;
	F12DecodeOperands(ReadAM, 1,ReadAMAddress, 1);

	F12LOADOP2HALF();

	_OV = 0;
	if (v60.op1)
		apph %= (uint16_t)v60.op1;
	_Z = (apph == 0);
	_S = ((apph & 0x8000) != 0);

	F12STOREOP2HALF();
	F12END();
}

static uint32_t opREMUW(void)
{
	uint32_t appw;
	F12DecodeOperands(ReadAM, 2,ReadAMAddress, 2);

	F12LOADOP2WORD();

	_OV = 0;
	if (v60.op1)
		appw %= v60.op1;
	_Z = (appw == 0);
	_S = ((appw & 0x80000000) != 0);

	F12STOREOP2WORD();
	F12END();
}

static uint32_t opROTB(void) /* TRUSTED */
{
	uint8_t appb;
	int8_t i, count;

	F12DecodeOperands(ReadAM, 0,ReadAMAddress, 0);

	F12LOADOP2BYTE();

	count = (int8_t)(v60.op1 & 0xFF);
	if (count > 0)
	{
		for (i = 0;i < count;i++)
			appb = (appb << 1) | ((appb & 0x80) >> 7);

		_CY = (appb & 0x1) != 0;
	}
	else if (count < 0)
	{
		count=-count;
		for (i = 0;i < count;i++)
			appb = (appb >> 1) | ((appb & 0x1) << 7);

		_CY = (appb & 0x80) != 0;
	}
	else
		_CY = 0;

	_OV = 0;
	_S = (appb & 0x80) != 0;
	_Z = (appb == 0);

	F12STOREOP2BYTE();
	F12END();
}

static uint32_t opROTH(void) /* TRUSTED */
{
	uint16_t apph;
	int8_t i, count;

	F12DecodeOperands(ReadAM, 0,ReadAMAddress, 1);

	F12LOADOP2HALF();

	count = (int8_t)(v60.op1 & 0xFF);
	if (count > 0)
	{
		for (i = 0;i < count;i++)
			apph = (apph << 1) | ((apph & 0x8000) >> 15);

		_CY = (apph & 0x1) != 0;
	}
	else if (count < 0)
	{
		count=-count;
		for (i = 0;i < count;i++)
			apph = (apph >> 1) | ((apph & 0x1) << 15);

		_CY = (apph & 0x8000) != 0;
	}
	else
		_CY = 0;

	_OV = 0;
	_S = (apph & 0x8000) != 0;
	_Z = (apph == 0);

	F12STOREOP2HALF();
	F12END();
}

static uint32_t opROTW(void) /* TRUSTED */
{
	uint32_t appw;
	int8_t i, count;

	F12DecodeOperands(ReadAM, 0,ReadAMAddress, 2);

	F12LOADOP2WORD();

	count = (int8_t)(v60.op1 & 0xFF);
	if (count > 0)
	{
		for (i = 0;i < count;i++)
			appw = (appw << 1) | ((appw & 0x80000000) >> 31);

		_CY = (appw & 0x1) != 0;
	}
	else if (count < 0)
	{
		count=-count;
		for (i = 0;i < count;i++)
			appw = (appw >> 1) | ((appw & 0x1) << 31);

		_CY = (appw & 0x80000000) != 0;
	}
	else
		_CY = 0;

	_OV = 0;
	_S = (appw & 0x80000000) != 0;
	_Z = (appw == 0);

	F12STOREOP2WORD();
	F12END();
}

static uint32_t opROTCB(void) /* TRUSTED */
{
	uint8_t appb;
	int8_t i, cy, count;

	F12DecodeOperands(ReadAM, 0,ReadAMAddress, 0);

	F12LOADOP2BYTE();
	NORMALIZEFLAGS();

	count = (int8_t)(v60.op1 & 0xFF);
	if (count > 0)
	{
		for (i = 0;i < count;i++)
		{
			cy = _CY;
			_CY = (uint8_t)((appb & 0x80) >> 7);
			appb = (appb << 1) | cy;
		}
	}
	else if (count < 0)
	{
		count=-count;
		for (i = 0;i < count;i++)
		{
			cy = _CY;
			_CY = (appb & 1);
			appb = (appb >> 1) | (cy << 7);
		}
	}
	else
		_CY = 0;

	_OV = 0;
	_S = (appb & 0x80) != 0;
	_Z = (appb == 0);

	F12STOREOP2BYTE();
	F12END();
}

static uint32_t opROTCH(void) /* TRUSTED */
{
	uint16_t apph;
	int8_t i, cy, count;

	F12DecodeOperands(ReadAM, 0,ReadAMAddress, 1);

	F12LOADOP2HALF();
	NORMALIZEFLAGS();

	count = (int8_t)(v60.op1 & 0xFF);
	if (count > 0)
	{
		for (i = 0;i < count;i++)
		{
			cy = _CY;
			_CY = (uint8_t)((apph & 0x8000) >> 15);
			apph = (apph << 1) | cy;
		}
	}
	else if (count < 0)
	{
		count=-count;
		for (i = 0;i < count;i++)
		{
			cy = _CY;
			_CY = (uint8_t)(apph & 1);
			apph = (apph >> 1) | ((uint16_t)cy << 15);
		}
	}
	else
		_CY = 0;

	_OV = 0;
	_S = (apph & 0x8000) != 0;
	_Z = (apph == 0);

	F12STOREOP2HALF();
	F12END();
}

static uint32_t opROTCW(void) /* TRUSTED */
{
	uint32_t appw;
	int8_t i, cy, count;

	F12DecodeOperands(ReadAM, 0,ReadAMAddress, 2);

	F12LOADOP2WORD();
	NORMALIZEFLAGS();

	count = (int8_t)(v60.op1 & 0xFF);
	if (count > 0)
	{
		for (i = 0;i < count;i++)
		{
			cy = _CY;
			_CY = (uint8_t)((appw & 0x80000000) >> 31);
			appw = (appw << 1) | cy;
		}
	}
	else if (count < 0)
	{
		count=-count;
		for (i = 0;i < count;i++)
		{
			cy = _CY;
			_CY = (uint8_t)(appw & 1);
			appw = (appw >> 1) | ((uint32_t)cy << 31);
		}
	}
	else
		_CY = 0;

	_OV = 0;
	_S = (appw & 0x80000000) != 0;
	_Z = (appw == 0);

	F12STOREOP2WORD();
	F12END();
}

static uint32_t opRVBIT(void)
{
	F12DecodeFirstOperand(ReadAM, 0);

	v60.modwritevalb = v60Bitrev8((uint8_t) v60.op1);

	F12WriteSecondOperand(0);
	F12END();
}

static uint32_t opRVBYT(void) /* TRUSTED */
{
	F12DecodeFirstOperand(ReadAM, 2);

	v60.modwritevalw = swapendian_int32(v60.op1);

	F12WriteSecondOperand(2);
	F12END();
}

static uint32_t opSET1(void) /* TRUSTED */
{
	uint32_t appw;
	F12DecodeOperands(ReadAM, 2,ReadAMAddress, 2);

	F12LOADOP2WORD();

	_CY = ((appw & (1u << (v60.op1 & 31))) != 0);
	_Z = !(_CY);

	appw |= (1u << (v60.op1 & 31));

	F12STOREOP2WORD();
	F12END();
}


static uint32_t opSETF(void)
{
	F12DecodeFirstOperand(ReadAM, 0);

	// Normalize the flags
	NORMALIZEFLAGS();

	switch (v60.op1 & 0xF)
	{
	case 0:
		if (!_OV) v60.modwritevalb = 0;
		else v60.modwritevalb = 1;
		break;
	case 1:
		if (_OV) v60.modwritevalb = 0;
		else v60.modwritevalb = 1;
		break;
	case 2:
		if (!_CY) v60.modwritevalb = 0;
		else v60.modwritevalb = 1;
		break;
	case 3:
		if (_CY) v60.modwritevalb = 0;
		else v60.modwritevalb = 1;
		break;
	case 4:
		if (!_Z) v60.modwritevalb = 0;
		else v60.modwritevalb = 1;
		break;
	case 5:
		if (_Z) v60.modwritevalb = 0;
		else v60.modwritevalb = 1;
		break;
	case 6:
		if (!(_CY | _Z)) v60.modwritevalb = 0;
		else v60.modwritevalb = 1;
		break;
	case 7:
		if ((_CY | _Z)) v60.modwritevalb = 0;
		else v60.modwritevalb = 1;
		break;
	case 8:
		if (!_S) v60.modwritevalb = 0;
		else v60.modwritevalb = 1;
		break;
	case 9:
		if (_S) v60.modwritevalb = 0;
		else v60.modwritevalb = 1;
		break;
	case 10:
		v60.modwritevalb = 1;
		break;
	case 11:
		v60.modwritevalb = 0;
		break;
	case 12:
		if (!(_S^_OV)) v60.modwritevalb = 0;
		else v60.modwritevalb = 1;
		break;
	case 13:
		if ((_S^_OV)) v60.modwritevalb = 0;
		else v60.modwritevalb = 1;
		break;
	case 14:
		if (!((_S^_OV)|_Z)) v60.modwritevalb = 0;
		else v60.modwritevalb = 1;
		break;
	case 15:
		if (((_S^_OV)|_Z)) v60.modwritevalb = 0;
		else v60.modwritevalb = 1;
		break;
	}

	F12WriteSecondOperand(0);

	F12END();
}

/*
#define SHIFTLEFT_OY(val, count, bitsize) \
{\
    uint32_t tmp = ((val) >> (bitsize - 1)) & 1; \
    tmp <<= count; \
    tmp -= 1; \
    tmp <<= (bitsize - (count)); \
    _OV = (((val) & tmp) != tmp); \
    _CY = (((val) & (1 << (count - 1))) != 0); \
}
*/

// During the shift, the overflow is set if the sign bit changes at any point during the shift
// OV for SHA's left shifts: the manual has it set when the sign changes at any time during the shift,
// that is when the top count + 1 bits aren't all the same (or, shifting everything out, when the value
// isn't 0). MAME 0.289 compares only the top count bits, missing the one that becomes the sign.
#define SHIFTLEFT_OV(val, count, bitsize) \
{\
	uint64_t const ovFull = ((uint64_t) 1 << (bitsize)) - 1; \
	uint64_t const ovVal = (uint64_t) (val) & ovFull; \
	if ((count) >= (bitsize)) \
		_OV = ovVal != 0; \
	else { \
		uint64_t const ovTop = ovFull & ~(ovFull >> ((count) + 1)); \
		_OV = (ovVal & ovTop) != 0 && (ovVal & ovTop) != ovTop; \
	} \
}

// CY for SHA: the last bit shifted out, which past the operand's size is a 0 going left and the sign
// going right (MAME 0.289 shifts by the count as it is there).
#define SHIFTLEFT_CY(val, count, bitsize) \
	_CY = (uint8_t)((count) > (bitsize) ? 0 : ((val) >> ((bitsize) - (count))) & 1);



#define SHIFTARITHMETICRIGHT_OV(val, count, bitsize) \
	_OV = 0;

#define SHIFTARITHMETICRIGHT_CY(val, count, bitsize) \
	_CY = (uint8_t)(((val) >> ((count) > (bitsize) ? (bitsize) - 1 : (count) - 1)) & 1);



static uint32_t opSHAB(void)
{
	uint8_t appb;
	int count;  // -128 to 127 (an int, so that -(-128) is 128)

	F12DecodeOperands(ReadAM, 0,ReadAMAddress, 0);

	F12LOADOP2BYTE();

	count = (int8_t)(v60.op1 & 0xFF);

	// Special case: destination unchanged, flags set
	if (count == 0)
	{
		_CY = _OV = 0;
		SetSZPF_Byte(appb);
	}
	else if (count > 0)
	{
		SHIFTLEFT_OV(appb, count, 8);

		// @@@ Undefined what happens to CY when count >= bitsize
		SHIFTLEFT_CY(appb, count, 8);

		// do the actual shift...
		if (count >= 8)
			appb = 0;
		else
			appb <<= count;

		// and set zero and sign
		SetSZPF_Byte(appb);
	}
	else
	{
		count = -count;

		SHIFTARITHMETICRIGHT_OV(appb, count, 8);
		SHIFTARITHMETICRIGHT_CY(appb, count, 8);

		if (count >= 8)
			appb = (appb & 0x80) ? 0xFF : 0;
		else
			appb = ((int8_t)appb) >> count;

		SetSZPF_Byte(appb);
	}

//  V60_LOG("SHAB: %x _CY: %d _Z: %d _OV: %d _S: %d\n", appb, _CY, _Z, _OV, _S);

	F12STOREOP2BYTE();
	F12END();
}

static uint32_t opSHAH(void)
{
	uint16_t apph;
	int count;  // -128 to 127 (an int, so that -(-128) is 128)

	F12DecodeOperands(ReadAM, 0,ReadAMAddress, 1);

	F12LOADOP2HALF();

	count = (int8_t)(v60.op1 & 0xFF);

	// Special case: destination unchanged, flags set
	if (count == 0)
	{
		_CY = _OV = 0;
		SetSZPF_Word(apph);
	}
	else if (count > 0)
	{
		SHIFTLEFT_OV(apph, count, 16);

		// @@@ Undefined what happens to CY when count >= bitsize
		SHIFTLEFT_CY(apph, count, 16);

		// do the actual shift...
		if (count >= 16)
			apph = 0;
		else
			apph <<= count;

		// and set zero and sign
		SetSZPF_Word(apph);
	}
	else
	{
		count = -count;

		SHIFTARITHMETICRIGHT_OV(apph, count, 16);
		SHIFTARITHMETICRIGHT_CY(apph, count, 16);

		if (count >= 16)
			apph = (apph & 0x8000) ? 0xFFFF : 0;
		else
			apph = ((int16_t)apph) >> count;

		SetSZPF_Word(apph);
	}

//  V60_LOG("SHAH: %x >> %d = %x _CY: %d _Z: %d _OV: %d _S: %d\n", oldval, count, apph, _CY, _Z, _OV, _S);

	F12STOREOP2HALF();
	F12END();
}

static uint32_t opSHAW(void)
{
	uint32_t appw;
	int count;  // -128 to 127 (an int, so that -(-128) is 128)

	F12DecodeOperands(ReadAM, 0,ReadAMAddress, 2);

	F12LOADOP2WORD();

	count = (int8_t)(v60.op1 & 0xFF);

	// Special case: destination unchanged, flags set
	if (count == 0)
	{
		_CY = _OV = 0;
		SetSZPF_Long(appw);
	}
	else if (count > 0)
	{
		SHIFTLEFT_OV(appw, count, 32);

		// @@@ Undefined what happens to CY when count >= bitsize
		SHIFTLEFT_CY(appw, count, 32);

		// do the actual shift...
		if (count >= 32)
			appw = 0;
		else
			appw <<= count;

		// and set zero and sign
		SetSZPF_Long(appw);
	}
	else
	{
		count = -count;

		SHIFTARITHMETICRIGHT_OV(appw, count, 32);
		SHIFTARITHMETICRIGHT_CY(appw, count, 32);

		if (count >= 32)
			appw = (appw & 0x80000000) ? 0xFFFFFFFF : 0;
		else
			appw = ((int32_t)appw) >> count;

		SetSZPF_Long(appw);
	}

//  V60_LOG("SHAW: %x >> %d = %x _CY: %d _Z: %d _OV: %d _S: %d\n", oldval, count, appw, _CY, _Z, _OV, _S);

	F12STOREOP2WORD();
	F12END();
}


// SHL's shift, as the manual has it: a positive count shifts left and a negative one right, with
// zeros shifted in; CY is the last bit shifted out (cleared for a count of 0) and OV is cleared. A
// count past the operand's size leaves 0. (MAME 0.289 shifts by the count as it is, which for a word
// and a count of 32 or more gives what the host does with such a shift, not 0.)
static uint32_t v60ShiftLogical(uint32_t value, int count, int bits)
{
	uint32_t const mask = bits == 32 ? 0xffffffff : (1u << bits) - 1;
	value &= mask;
	_OV = 0;
	if (count == 0)
	{
		_CY = 0;
		return value;
	}
	if (count > 0)
	{
		_CY = (uint8_t)(count <= bits ? (value >> (bits - count)) & 1 : 0);
		return count < bits ? (value << count) & mask : 0;
	}
	count = -count;
	_CY = (uint8_t)(count <= bits ? (value >> (count - 1)) & 1 : 0);
	return count < bits ? value >> count : 0;
}

static uint32_t opSHLB(void) /* TRUSTED */
{
	uint8_t appb;

	F12DecodeOperands(ReadAM, 0,ReadAMAddress, 0);

	F12LOADOP2BYTE();

	appb = (uint8_t)v60ShiftLogical(appb, (int8_t)(v60.op1 & 0xFF), 8);
	SetSZPF_Byte(appb);

	F12STOREOP2BYTE();
	F12END();
}

static uint32_t opSHLH(void) /* TRUSTED */
{
	uint16_t apph;

	F12DecodeOperands(ReadAM, 0,ReadAMAddress, 1);

	F12LOADOP2HALF();

	apph = (uint16_t)v60ShiftLogical(apph, (int8_t)(v60.op1 & 0xFF), 16);
	SetSZPF_Word(apph);

	F12STOREOP2HALF();
	F12END();
}

static uint32_t opSHLW(void) /* TRUSTED */
{
	uint32_t appw;

	F12DecodeOperands(ReadAM, 0,ReadAMAddress, 2);

	F12LOADOP2WORD();

	appw = v60ShiftLogical(appw, (int8_t)(v60.op1 & 0xFF), 32);
	SetSZPF_Long(appw);

	F12STOREOP2WORD();
	F12END();
}

static uint32_t opSTPR(void)
{
	F12DecodeFirstOperand(ReadAM, 2);
	if (v60.op1 <= 28)
		v60.modwritevalw = v60.reg[v60.op1 + 36];
	else
	{
		V60_FATAL("Invalid operand on STPR PC=%x\n", PC);
	}
	F12WriteSecondOperand(2);
	F12END();
}


static uint32_t opSUBB(void) /* TRUSTED (C too!) */
{
	uint8_t appb;
	F12DecodeOperands(ReadAM, 0,ReadAMAddress, 0);

	F12LOADOP2BYTE();

	SUBB(appb, (uint8_t)v60.op1, 0);

	F12STOREOP2BYTE();
	F12END();
}

static uint32_t opSUBH(void) /* TRUSTED (C too!) */
{
	uint16_t apph;
	F12DecodeOperands(ReadAM, 1,ReadAMAddress, 1);

	F12LOADOP2HALF();

	SUBW(apph, (uint16_t)v60.op1, 0);

	F12STOREOP2HALF();
	F12END();
}

static uint32_t opSUBW(void) /* TRUSTED (C too!) */
{
	uint32_t appw;
	F12DecodeOperands(ReadAM, 2,ReadAMAddress, 2);

	F12LOADOP2WORD();

	SUBL(appw, (uint32_t)v60.op1, 0);

	F12STOREOP2WORD();
	F12END();
}


static uint32_t opSUBCB(void)
{
	uint8_t appb;
	F12DecodeOperands(ReadAM, 0,ReadAMAddress, 0);

	F12LOADOP2BYTE();

	SUBB(appb, (uint8_t)v60.op1, _CY?1:0);

	F12STOREOP2BYTE();
	F12END();
}

static uint32_t opSUBCH(void)
{
	uint16_t apph;
	F12DecodeOperands(ReadAM, 1,ReadAMAddress, 1);

	F12LOADOP2HALF();

	SUBW(apph, (uint16_t)v60.op1, _CY?1:0);

	F12STOREOP2HALF();
	F12END();
}

static uint32_t opSUBCW(void)
{
	uint32_t appw;
	F12DecodeOperands(ReadAM, 2,ReadAMAddress, 2);

	F12LOADOP2WORD();

	SUBL(appw, (uint32_t)v60.op1, _CY?1:0);

	F12STOREOP2WORD();
	F12END();
}

static uint32_t opTEST1(void)
{
	F12DecodeOperands(ReadAM, 2,ReadAM, 2);

	_CY = ((v60.op2 & (1u << (v60.op1 & 31))) != 0);
	_Z = !(_CY);

	F12END();
}

static uint32_t opUPDPSWW(void)
{
	F12DecodeOperands(ReadAM, 2,ReadAM, 2);

	/* can only modify condition code and control fields */
	v60.op2 &= 0xFFFFFF;
	v60.op1 &= 0xFFFFFF;
	v60WritePSW((v60ReadPSW() & (~v60.op2)) | (v60.op1 & v60.op2));

	F12END();
}

static uint32_t opUPDPSWH(void)
{
	F12DecodeOperands(ReadAM, 2,ReadAM, 2);

	/* can only modify condition code fields */
	v60.op2 &= 0xFFFF;
	v60.op1 &= 0xFFFF;
	v60WritePSW((v60ReadPSW() & (~v60.op2)) | (v60.op1 & v60.op2));

	F12END();
}

static uint32_t opXCHB(void) /* TRUSTED */
{
	uint8_t appb, temp;

	F12DecodeOperands(ReadAMAddress, 0,ReadAMAddress, 0);

	F12LOADOP1BYTE();
	temp = appb;
	F12LOADOP2BYTE();
	F12STOREOP1BYTE();
	appb = temp;
	F12STOREOP2BYTE();

	F12END()
}

static uint32_t opXCHH(void) /* TRUSTED */
{
	uint16_t apph, temp;

	F12DecodeOperands(ReadAMAddress, 1,ReadAMAddress, 1);

	F12LOADOP1HALF();
	temp = apph;
	F12LOADOP2HALF();
	F12STOREOP1HALF();
	apph = temp;
	F12STOREOP2HALF();

	F12END()
}

static uint32_t opXCHW(void) /* TRUSTED */
{
	uint32_t appw, temp;

	F12DecodeOperands(ReadAMAddress, 2,ReadAMAddress, 2);

	F12LOADOP1WORD();
	temp = appw;
	F12LOADOP2WORD();
	F12STOREOP1WORD();
	appw = temp;
	F12STOREOP2WORD();

	F12END()
}

static uint32_t opXORB(void) /* TRUSTED (C too!) */
{
	uint8_t appb;
	F12DecodeOperands(ReadAM, 0,ReadAMAddress, 0);

	F12LOADOP2BYTE();

	XORB(appb, (uint8_t)v60.op1);

	F12STOREOP2BYTE();
	F12END();
}

static uint32_t opXORH(void) /* TRUSTED (C too!) */
{
	uint16_t apph;
	F12DecodeOperands(ReadAM, 1,ReadAMAddress, 1);

	F12LOADOP2HALF();

	XORW(apph, (uint16_t)v60.op1);

	F12STOREOP2HALF();
	F12END();
}

static uint32_t opXORW(void) /* TRUSTED (C too!) */
{
	uint32_t appw;
	F12DecodeOperands(ReadAM, 2,ReadAMAddress, 2);

	F12LOADOP2WORD();

	XORL(appw, (uint32_t)v60.op1);

	F12STOREOP2WORD();
	F12END();
}

static uint32_t opMULX(void)
{
	int32_t a, b;
	int64_t res;

	F12DecodeOperands(ReadAM, 2,ReadAMAddress, 3);

	if (v60.flag2)
	{
		a = v60.reg[v60.op2 & 0x1F];
	}
	else
	{
		a = V60_READ32(v60.op2);
	}

	res = mul_32x32(a, v60.op1);

	b = (int32_t)((res >> 32)&0xffffffff);
	a = (int32_t)(res & 0xffffffff);

	_S = ((b & 0x80000000) != 0);
	_Z = (a == 0 && b == 0);

	if (v60.flag2)
	{
		v60.reg[v60.op2 & 0x1F] = a;
		v60.reg[(v60.op2 & 0x1F) + 1] = b;
	}
	else
		V60_WRITE64(v60.op2, res);

	F12END();
}

static uint32_t opMULUX(void)
{
	int32_t a, b;
	uint64_t res;

	F12DecodeOperands(ReadAM, 2,ReadAMAddress, 3);

	if (v60.flag2)
	{
		a = v60.reg[v60.op2 & 0x1F];
	}
	else
	{
		a = V60_READ32(v60.op2);
	}

	res = mulu_32x32(a, v60.op1);
	b = (int32_t)((res >> 32)&0xffffffff);
	a = (int32_t)(res & 0xffffffff);

	_S = ((b & 0x80000000) != 0);
	_Z = (a == 0 && b == 0);

	if (v60.flag2)
	{
		v60.reg[v60.op2 & 0x1F] = a;
		v60.reg[(v60.op2 & 0x1F) + 1] = b;
	}
	else
		V60_WRITE64(v60.op2, res);

	F12END();
}
