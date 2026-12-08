/* Copyright (c) Farfetch'd, R. Belmont
 * Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Ported from MAME 0.289's src/devices/cpu/v60/op2.hxx (BSD-3-Clause, copyright Farfetch'd and
 * R. Belmont); see LICENSES/BSD-3-Clause-MAME.txt. Part of v60.inc, which includes it. */

#define F2END() \
	return 2 + v60.amlength1 + v60.amlength2;

#define F2LOADOPFLOAT(num)                              \
	if (v60.flag##num)                                    \
		appf = u2f(v60.reg[v60.op##num]);               \
	else                                                    \
		appf = u2f(V60_READ32(v60.op##num));

#define F2STOREOPFLOAT(num)                              \
	if (v60.flag##num)                                    \
		v60.reg[v60.op##num] = f2u(appf);               \
	else                                                    \
		V60_WRITE32(v60.op##num, f2u(appf));

static void F2DecodeFirstOperand(am_func DecodeOp1, uint8_t dim1)
{
	v60.moddim = dim1;
	v60.modm = v60.instflags & 0x40;
	v60.modadd = PC + 2;
	v60.amlength1 = DecodeOp1();
	v60.op1 = v60.amout;
	v60.flag1 = v60.amflag;
}

static void F2DecodeSecondOperand(am_func DecodeOp2, uint8_t dim2)
{
	v60.moddim = dim2;
	v60.modm = v60.instflags & 0x20;
	v60.modadd = PC + 2 + v60.amlength1;
	v60.amlength2 = DecodeOp2();
	v60.op2 = v60.amout;
	v60.flag2 = v60.amflag;
}

static void F2WriteSecondOperand(uint8_t dim2)
{
	v60.moddim = dim2;
	v60.modm = v60.instflags & 0x20;
	v60.modadd = PC + 2 + v60.amlength1;
	v60.amlength2 = WriteAM();
}

static uint32_t opCVTWS(void)
{
	float val;

	F2DecodeFirstOperand(ReadAM, 2);

	// Convert to float
	val = (float)(int32_t)v60.op1;
	v60.modwritevalw = f2u(val);

	_OV = 0;
	_CY = (val < 0.0f);
	_S = ((v60.modwritevalw & 0x80000000) != 0);
	_Z = (val == 0.0f);

	F2WriteSecondOperand(2);
	F2END();
}

static uint32_t opCVTSW(void)
{
	float val;

	F2DecodeFirstOperand(ReadAM, 2);

	// Apply RDI rounding control
	val = u2f(v60.op1);
	switch (TKCW & 7)
	{
	case 0: val = roundf(val); break;
	case 1: val = floorf(val); break;
	case 2: val = ceilf(val); break;
	default: val = truncf(val); break;
	}

	// Convert to uint32_t
	v60.modwritevalw = (uint32_t)(int64_t)val;

	_S = ((v60.modwritevalw & 0x80000000) != 0);
	_OV = (_S && val >= 0.0f) || (!_S && val <= -1.0f);
	_Z = (v60.modwritevalw == 0);

	F2WriteSecondOperand(2);
	F2END();
}

static uint32_t opMOVFS(void)
{
	F2DecodeFirstOperand(ReadAM, 2);
	v60.modwritevalw = v60.op1;
	F2WriteSecondOperand(2);
	F2END();
}

static uint32_t opNEGFS(void)
{
	float appf;

	F2DecodeFirstOperand(ReadAM, 2);
	F2DecodeSecondOperand(ReadAMAddress, 2);

	appf = -u2f(v60.op1);

	_OV = 0;
	_CY = (appf < 0.0f);
	_S = ((f2u(appf) & 0x80000000) != 0);
	_Z = (appf == 0.0f);

	F2STOREOPFLOAT(2);
	F2END()
}

static uint32_t opABSFS(void)
{
	float appf;

	F2DecodeFirstOperand(ReadAM, 2);
	F2DecodeSecondOperand(ReadAMAddress, 2);

	appf = u2f(v60.op1);

	if (appf < 0)
		appf = -appf;

	_OV = 0;
	_CY = 0;
	_S = ((f2u(appf) & 0x80000000) != 0);
	_Z = (appf == 0.0f);

	F2STOREOPFLOAT(2);
	F2END()
}

static uint32_t opADDFS(void)
{
	uint32_t appw;
	float appf;

	F2DecodeFirstOperand(ReadAM, 2);
	F2DecodeSecondOperand(ReadAMAddress, 2);

	F2LOADOPFLOAT(2);

	appf += u2f(v60.op1);

	appw = f2u(appf);
	_OV = _CY = 0;
	_S = ((appw & 0x80000000) != 0);
	_Z = (appw == 0);

	F2STOREOPFLOAT(2);
	F2END()
}

static uint32_t opSUBFS(void)
{
	uint32_t appw;
	float appf;

	F2DecodeFirstOperand(ReadAM, 2);
	F2DecodeSecondOperand(ReadAMAddress, 2);

	F2LOADOPFLOAT(2);

	appf -= u2f(v60.op1);

	appw = f2u(appf);
	_OV = _CY = 0;
	_S = ((appw & 0x80000000) != 0);
	_Z = (appw == 0);

	F2STOREOPFLOAT(2);
	F2END()
}

static uint32_t opMULFS(void)
{
	uint32_t appw;
	float appf;

	F2DecodeFirstOperand(ReadAM, 2);
	F2DecodeSecondOperand(ReadAMAddress, 2);

	F2LOADOPFLOAT(2);

	appf *= u2f(v60.op1);

	appw = f2u(appf);
	_OV = _CY = 0;
	_S = ((appw & 0x80000000) != 0);
	_Z = (appw == 0);

	F2STOREOPFLOAT(2);
	F2END()
}

static uint32_t opDIVFS(void)
{
	uint32_t appw;
	float appf;

	F2DecodeFirstOperand(ReadAM, 2);
	F2DecodeSecondOperand(ReadAMAddress, 2);

	F2LOADOPFLOAT(2);

	appf /= u2f(v60.op1);

	appw = f2u(appf);
	_OV = _CY = 0;
	_S = ((appw & 0x80000000) != 0);
	_Z = (appw == 0);

	F2STOREOPFLOAT(2);
	F2END()
}

static uint32_t opSCLFS(void)
{
	uint32_t appw;
	float appf;

	F2DecodeFirstOperand(ReadAM, 1);
	F2DecodeSecondOperand(ReadAMAddress, 2);

	F2LOADOPFLOAT(2);

	if ((int16_t)v60.op1 < 0)
		appf /= (int32_t)(1u << ((uint32_t)-(int16_t)v60.op1 & 31));
	else
		appf *= (int32_t)(1u << (v60.op1 & 31));

	appw = f2u(appf);
	_OV = _CY = 0;
	_S = ((appw & 0x80000000) != 0);
	_Z = (appw == 0);

	F2STOREOPFLOAT(2);
	F2END()
}

static uint32_t opCMPF(void)
{
	float appf;

	F2DecodeFirstOperand(ReadAM, 2);
	F2DecodeSecondOperand(ReadAM, 2);

	appf = u2f(v60.op2) - u2f(v60.op1);

	_Z = (appf == 0);
	_S = (appf < 0);
	_OV = 0;
	_CY = 0;

	F2END();
}

static uint32_t op5FUNHANDLED(void)
{
	V60_FATAL("Unhandled 5F opcode at %08x\n", PC);
}

static uint32_t op5CUNHANDLED(void)
{
	V60_FATAL("Unhandled 5C opcode at %08x\n", PC);
}

static const am_func s_Op5FTable[32] =
{
	opCVTWS,
	opCVTSW,
	op5FUNHANDLED,
	op5FUNHANDLED,
	op5FUNHANDLED,
	op5FUNHANDLED,
	op5FUNHANDLED,
	op5FUNHANDLED,
	op5FUNHANDLED,
	op5FUNHANDLED,
	op5FUNHANDLED,
	op5FUNHANDLED,
	op5FUNHANDLED,
	op5FUNHANDLED,
	op5FUNHANDLED,
	op5FUNHANDLED,
	op5FUNHANDLED,
	op5FUNHANDLED,
	op5FUNHANDLED,
	op5FUNHANDLED,
	op5FUNHANDLED,
	op5FUNHANDLED,
	op5FUNHANDLED,
	op5FUNHANDLED,
	op5FUNHANDLED,
	op5FUNHANDLED,
	op5FUNHANDLED,
	op5FUNHANDLED,
	op5FUNHANDLED,
	op5FUNHANDLED,
	op5FUNHANDLED,
	op5FUNHANDLED
};

static const am_func s_Op5CTable[32] =
{
	opCMPF,
	op5CUNHANDLED,
	op5CUNHANDLED,
	op5CUNHANDLED,
	op5CUNHANDLED,
	op5CUNHANDLED,
	op5CUNHANDLED,
	op5CUNHANDLED,
	opMOVFS,
	opNEGFS,
	opABSFS,
	op5CUNHANDLED,
	op5CUNHANDLED,
	op5CUNHANDLED,
	op5CUNHANDLED,
	op5CUNHANDLED,

	opSCLFS,
	op5CUNHANDLED,
	op5CUNHANDLED,
	op5CUNHANDLED,
	op5CUNHANDLED,
	op5CUNHANDLED,
	op5CUNHANDLED,
	op5CUNHANDLED,
	opADDFS,
	opSUBFS,
	opMULFS,
	opDIVFS,
	op5CUNHANDLED,
	op5CUNHANDLED,
	op5CUNHANDLED,
	op5CUNHANDLED
};


static uint32_t op5F(void)
{
	v60.instflags = OpRead8(PC + 1);
	return s_Op5FTable[v60.instflags & 0x1F]();
}


static uint32_t op5C(void)
{
	v60.instflags = OpRead8(PC + 1);
	return s_Op5CTable[v60.instflags & 0x1F]();
}
