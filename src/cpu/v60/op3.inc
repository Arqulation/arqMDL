/* Copyright (c) Farfetch'd, R. Belmont
 * Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Ported from MAME 0.289's src/devices/cpu/v60/op3.hxx (BSD-3-Clause, copyright Farfetch'd and
 * R. Belmont); see LICENSES/BSD-3-Clause-MAME.txt. Part of v60.inc, which includes it. */
static uint32_t opINCB(void) /* TRUSTED */
{
	uint8_t appb;
	v60.modadd = PC + 1;
	v60.moddim = 0;

	v60.amlength1 = ReadAMAddress();

	if (v60.amflag)
		appb = (uint8_t)v60.reg[v60.amout];
	else
		appb = V60_READ8(v60.amout);

	ADDB(appb, 1, 0);

	if (v60.amflag)
		SETREG8(v60.reg[v60.amout], appb);
	else
		V60_WRITE8(v60.amout, appb);

	return v60.amlength1 + 1;
}

static uint32_t opINCH(void) /* TRUSTED */
{
	uint16_t apph;
	v60.modadd = PC + 1;
	v60.moddim = 1;

	v60.amlength1 = ReadAMAddress();

	if (v60.amflag)
		apph = (uint16_t)v60.reg[v60.amout];
	else
		apph = V60_READ16(v60.amout);

	ADDW(apph, 1, 0);

	if (v60.amflag)
		SETREG16(v60.reg[v60.amout], apph);
	else
		V60_WRITE16(v60.amout, apph);

	return v60.amlength1 + 1;
}

static uint32_t opINCW(void) /* TRUSTED */
{
	uint32_t appw;
	v60.modadd = PC + 1;
	v60.moddim = 2;

	v60.amlength1 = ReadAMAddress();

	if (v60.amflag)
		appw = v60.reg[v60.amout];
	else
		appw = V60_READ32(v60.amout);

	ADDL(appw, 1, 0);

	if (v60.amflag)
		v60.reg[v60.amout] = appw;
	else
		V60_WRITE32(v60.amout, appw);

	return v60.amlength1 + 1;
}

static uint32_t opDECB(void) /* TRUSTED */
{
	uint8_t appb;
	v60.modadd = PC + 1;
	v60.moddim = 0;

	v60.amlength1 = ReadAMAddress();

	if (v60.amflag)
		appb = (uint8_t)v60.reg[v60.amout];
	else
		appb = V60_READ8(v60.amout);

	SUBB(appb, 1, 0);

	if (v60.amflag)
		SETREG8(v60.reg[v60.amout], appb);
	else
		V60_WRITE8(v60.amout, appb);

	return v60.amlength1 + 1;
}

static uint32_t opDECH(void) /* TRUSTED */
{
	uint16_t apph;
	v60.modadd = PC + 1;
	v60.moddim = 1;

	v60.amlength1 = ReadAMAddress();

	if (v60.amflag)
		apph = (uint16_t)v60.reg[v60.amout];
	else
		apph = V60_READ16(v60.amout);

	SUBW(apph, 1, 0);

	if (v60.amflag)
		SETREG16(v60.reg[v60.amout], apph);
	else
		V60_WRITE16(v60.amout, apph);

	return v60.amlength1 + 1;
}

static uint32_t opDECW(void) /* TRUSTED */
{
	uint32_t appw;
	v60.modadd = PC + 1;
	v60.moddim = 2;

	v60.amlength1 = ReadAMAddress();

	if (v60.amflag)
		appw = v60.reg[v60.amout];
	else
		appw = V60_READ32(v60.amout);

	SUBL(appw, 1, 0);

	if (v60.amflag)
		v60.reg[v60.amout] = appw;
	else
		V60_WRITE32(v60.amout, appw);

	return v60.amlength1 + 1;
}

static uint32_t opJMP(void) /* TRUSTED */
{
	v60.modadd = PC + 1;
	v60.moddim = 0;

	// Read the address of the operand
	ReadAMAddress();

	// It cannot be a register!!
	assert(v60.amflag == 0);

	// Jump there
	PC = v60.amout;

	return 0;
}

static uint32_t opJSR(void) /* TRUSTED */
{
	v60.modadd = PC + 1;
	v60.moddim = 0;

	// Read the address of the operand
	v60.amlength1 = ReadAMAddress();

	// It cannot be a register!!
	assert(v60.amflag == 0);

	// Save NextPC into the stack
	SP -= 4;
	V60_WRITE32(SP, PC + v60.amlength1 + 1);

	// Jump there
	PC = v60.amout;

	return 0;
}

static uint32_t opPREPARE(void)    /* somewhat TRUSTED */
{
	v60.modadd = PC + 1;
	v60.moddim = 2;

	// Read the operand
	v60.amlength1 = ReadAM();

	// step 1: save frame pointer on the stack
	SP -= 4;
	V60_WRITE32(SP, FP);

	// step 2: FP = new SP
	FP = SP;

	// step 3: SP -= operand
	SP -= v60.amout;

	return v60.amlength1 + 1;
}

static uint32_t opRET(void) /* TRUSTED */
{
	v60.modadd = PC + 1;
	v60.moddim = 2;

	// Read the operand
	ReadAM();

	// Read return address from stack
	PC = V60_READ32(SP);
	SP +=4;

	// Restore AP from stack
	AP = V60_READ32(SP);
	SP +=4;

	// Skip stack frame
	SP += v60.amout;

	return 0;
}

static uint32_t opTRAP(void)
{
	uint32_t oldPSW;

	v60.modadd = PC + 1;
	v60.moddim = 0;

	// Read the operand
	v60.amlength1 = ReadAM();

	// Normalize the flags
	NORMALIZEFLAGS();

	switch ((v60.amout >> 4) & 0xF)
	{
	case 0:
		if (!_OV) return v60.amlength1 + 1;
		else break;
	case 1:
		if (_OV) return v60.amlength1 + 1;
		else break;
	case 2:
		if (!_CY) return v60.amlength1 + 1;
		else break;
	case 3:
		if (_CY) return v60.amlength1 + 1;
		else break;
	case 4:
		if (!_Z) return v60.amlength1 + 1;
		else break;
	case 5:
		if (_Z) return v60.amlength1 + 1;
		else break;
	case 6:
		if (!(_CY | _Z)) return v60.amlength1 + 1;
		else break;
	case 7:
		if ((_CY | _Z)) return v60.amlength1 + 1;
		else break;
	case 8:
		if (!_S) return v60.amlength1 + 1;
		else break;
	case 9:
		if (_S) return v60.amlength1 + 1;
		else break;
	case 10:
		break;
	case 11:
		return v60.amlength1 + 1;
	case 12:
		if (!(_S^_OV)) return v60.amlength1 + 1;
		else break;
	case 13:
		if ((_S^_OV)) return v60.amlength1 + 1;
		else break;
	case 14:
		if (!((_S^_OV)|_Z)) return v60.amlength1 + 1;
		else break;
	case 15:
		if (((_S^_OV)|_Z)) return v60.amlength1 + 1;
		else break;
	}

	oldPSW = v60_update_psw_for_exception(0, 0);

	// Issue the software trap with interrupts
	SP -= 4;
	V60_WRITE32(SP, EXCEPTION_CODE_AND_SIZE(0x3000 + 0x100 * (v60.amout & 0xF), 4));

	SP -= 4;
	V60_WRITE32(SP, oldPSW);

	SP -= 4;
	V60_WRITE32(SP, PC + v60.amlength1 + 1);

	PC = GETINTVECT(48 + (v60.amout & 0xF));

	return 0;
}

static uint32_t opRETIU(void) /* TRUSTED */
{
	uint32_t newPSW;
	v60.modadd = PC + 1;
	v60.moddim = 1;

	// Read the operand
	ReadAM();

	// Restore PC and PSW from stack
	PC = V60_READ32(SP);
	SP += 4;

	newPSW = V60_READ32(SP);
	SP += 4;

	// Destroy stack frame
	SP += v60.amout;

	v60WritePSW(newPSW);

	return 0;
}

static uint32_t opRETIS(void)
{
	uint32_t newPSW;

	v60.modadd = PC + 1;
	v60.moddim = 1;

	// Read the operand
	ReadAM();

	// Restore PC and PSW from stack
	PC = V60_READ32(SP);
	SP += 4;

	newPSW = V60_READ32(SP);
	SP += 4;

	// Destroy stack frame
	SP += v60.amout;

	v60WritePSW(newPSW);

	return 0;
}

static uint32_t opSTTASK(void)
{
	int i;
	uint32_t adr;

	v60.modadd = PC + 1;
	v60.moddim = 2;

	v60.amlength1 = ReadAM();

	adr = TR;

	v60WritePSW(v60ReadPSW() | 0x10000000);
	v60SaveStack();

	V60_WRITE32(adr, TKCW);
	adr += 4;
	if(SYCW & 0x100) {
		V60_WRITE32(adr, L0SP);
		adr += 4;
	}
	if(SYCW & 0x200) {
		V60_WRITE32(adr, L1SP);
		adr += 4;
	}
	if(SYCW & 0x400) {
		V60_WRITE32(adr, L2SP);
		adr += 4;
	}
	if(SYCW & 0x800) {
		V60_WRITE32(adr, L3SP);
		adr += 4;
	}

	// 31 registers supported, _not_ 32
	for(i = 0; i < 31; i++)
		if(v60.amout & (1 << i)) {
			V60_WRITE32(adr, v60.reg[i]);
			adr += 4;
		}

	// #### Ignore the virtual addressing crap.

	return v60.amlength1 + 1;
}

static uint32_t opGETPSW(void)
{
	v60.modadd = PC + 1;
	v60.moddim = 2;
	v60.modwritevalw = v60ReadPSW();

	// Write PSW to the operand
	v60.amlength1 = WriteAM();

	return v60.amlength1 + 1;
}

static uint32_t opTASI(void)
{
	uint8_t appb;
	v60.modadd = PC + 1;
	v60.moddim = 0;

	// Load the address of the operand
	v60.amlength1 = ReadAMAddress();

	// Load uint8_t from the address
	if (v60.amflag)
		appb = (uint8_t)v60.reg[v60.amout & 0x1f];
	else
		appb = V60_READ8(v60.amout);

	// Set the flags for SUB appb, FF
	SUBB(appb, 0xff, 0);

	// Write FF in the operand
	if (v60.amflag)
		SETREG8(v60.reg[v60.amout & 0x1f], 0xff);
	else
		V60_WRITE8(v60.amout, 0xff);

	return v60.amlength1 + 1;
}

static uint32_t opCLRTLB(void)
{
	v60.modadd = PC + 1;
	v60.moddim = 2;

	// Read the operand
	v60.amlength1 = ReadAM();

	// @@@ TLB not yet emulated

	return v60.amlength1 + 1;
}

static uint32_t opPOPM(void)
{
	int i;

	v60.modadd = PC + 1;
	v60.moddim = 2;

	// Read the bit register list
	v60.amlength1 = ReadAM();

	for (i = 0;i < 31;i++)
		if (v60.amout & (1 << i))
		{
			v60.reg[i] = V60_READ32(SP);
			SP += 4;
		}

	if (v60.amout & (1u << 31))
	{
		v60WritePSW((v60ReadPSW() & 0xffff0000) | V60_READ16(SP));
		SP += 4;
	}

	return v60.amlength1 + 1;
}

static uint32_t opPUSHM(void)
{
	int i;

	v60.modadd = PC + 1;
	v60.moddim = 2;

	// Read the bit register list
	v60.amlength1 = ReadAM();

	if (v60.amout & (1u << 31))
	{
		SP -= 4;
		V60_WRITE32(SP, v60ReadPSW());
	}

	for (i = 0;i < 31;i++)
		if (v60.amout & (1 << (30 - i)))
		{
			SP -= 4;
			V60_WRITE32(SP, v60.reg[(30 - i)]);
		}


	return v60.amlength1 + 1;
}

static uint32_t opTESTB(void) /* TRUSTED */
{
	v60.modadd = PC + 1;
	v60.moddim = 0;

	// Read the operand
	v60.amlength1 = ReadAM();

	_Z = (v60.amout == 0);
	_S = ((v60.amout & 0x80) != 0);
	_CY = 0;
	_OV = 0;

	return v60.amlength1 + 1;
}

static uint32_t opTESTH(void) /* TRUSTED */
{
	v60.modadd = PC + 1;
	v60.moddim = 1;

	// Read the operand
	v60.amlength1 = ReadAM();

	_Z = (v60.amout == 0);
	_S = ((v60.amout & 0x8000) != 0);
	_CY = 0;
	_OV = 0;

	return v60.amlength1 + 1;
}

static uint32_t opTESTW(void) /* TRUSTED */
{
	v60.modadd = PC + 1;
	v60.moddim = 2;

	// Read the operand
	v60.amlength1 = ReadAM();

	_Z = (v60.amout == 0);
	_S = ((v60.amout & 0x80000000) != 0);
	_CY = 0;
	_OV = 0;

	return v60.amlength1 + 1;
}

static uint32_t opPUSH(void)
{
	v60.modadd = PC + 1;
	v60.moddim = 2;

	v60.amlength1 = ReadAM();

	SP-=4;
	V60_WRITE32(SP, v60.amout);

	return v60.amlength1 + 1;
}

static uint32_t opPOP(void)
{
	v60.modadd = PC + 1;
	v60.moddim = 2;
	v60.modwritevalw = V60_READ32(SP);
	SP +=4;
	v60.amlength1 = WriteAM();

	return v60.amlength1 + 1;
}


static uint32_t opINCB_0(void) { v60.modm = 0; return opINCB(); }
static uint32_t opINCB_1(void) { v60.modm = 1; return opINCB(); }
static uint32_t opINCH_0(void) { v60.modm = 0; return opINCH(); }
static uint32_t opINCH_1(void) { v60.modm = 1; return opINCH(); }
static uint32_t opINCW_0(void) { v60.modm = 0; return opINCW(); }
static uint32_t opINCW_1(void) { v60.modm = 1; return opINCW(); }

static uint32_t opDECB_0(void) { v60.modm = 0; return opDECB(); }
static uint32_t opDECB_1(void) { v60.modm = 1; return opDECB(); }
static uint32_t opDECH_0(void) { v60.modm = 0; return opDECH(); }
static uint32_t opDECH_1(void) { v60.modm = 1; return opDECH(); }
static uint32_t opDECW_0(void) { v60.modm = 0; return opDECW(); }
static uint32_t opDECW_1(void) { v60.modm = 1; return opDECW(); }

static uint32_t opJMP_0(void) { v60.modm = 0; return opJMP(); }
static uint32_t opJMP_1(void) { v60.modm = 1; return opJMP(); }

static uint32_t opJSR_0(void) { v60.modm = 0; return opJSR(); }
static uint32_t opJSR_1(void) { v60.modm = 1; return opJSR(); }

static uint32_t opPREPARE_0(void) { v60.modm = 0; return opPREPARE(); }
static uint32_t opPREPARE_1(void) { v60.modm = 1; return opPREPARE(); }

static uint32_t opRET_0(void) { v60.modm = 0; return opRET(); }
static uint32_t opRET_1(void) { v60.modm = 1; return opRET(); }

static uint32_t opTRAP_0(void) { v60.modm = 0; return opTRAP(); }
static uint32_t opTRAP_1(void) { v60.modm = 1; return opTRAP(); }

static uint32_t opRETIU_0(void) { v60.modm = 0; return opRETIU(); }
static uint32_t opRETIU_1(void) { v60.modm = 1; return opRETIU(); }

static uint32_t opRETIS_0(void) { v60.modm = 0; return opRETIS(); }
static uint32_t opRETIS_1(void) { v60.modm = 1; return opRETIS(); }

static uint32_t opGETPSW_0(void) { v60.modm = 0; return opGETPSW(); }
static uint32_t opGETPSW_1(void) { v60.modm = 1; return opGETPSW(); }

static uint32_t opTASI_0(void) { v60.modm = 0; return opTASI(); }
static uint32_t opTASI_1(void) { v60.modm = 1; return opTASI(); }

static uint32_t opCLRTLB_0(void) { v60.modm = 0; return opCLRTLB(); }
static uint32_t opCLRTLB_1(void) { v60.modm = 1; return opCLRTLB(); }

static uint32_t opPOPM_0(void) { v60.modm = 0; return opPOPM(); }
static uint32_t opPOPM_1(void) { v60.modm = 1; return opPOPM(); }

static uint32_t opPUSHM_0(void) { v60.modm = 0; return opPUSHM(); }
static uint32_t opPUSHM_1(void) { v60.modm = 1; return opPUSHM(); }

static uint32_t opTESTB_0(void) { v60.modm = 0; return opTESTB(); }
static uint32_t opTESTB_1(void) { v60.modm = 1; return opTESTB(); }

static uint32_t opTESTH_0(void) { v60.modm = 0; return opTESTH(); }
static uint32_t opTESTH_1(void) { v60.modm = 1; return opTESTH(); }

static uint32_t opTESTW_0(void) { v60.modm = 0; return opTESTW(); }
static uint32_t opTESTW_1(void) { v60.modm = 1; return opTESTW(); }

static uint32_t opPUSH_0(void) { v60.modm = 0; return opPUSH(); }
static uint32_t opPUSH_1(void) { v60.modm = 1; return opPUSH(); }

static uint32_t opPOP_0(void) { v60.modm = 0; return opPOP(); }
static uint32_t opPOP_1(void) { v60.modm = 1; return opPOP(); }

static uint32_t opSTTASK_0(void) { v60.modm = 0; return opSTTASK(); }
static uint32_t opSTTASK_1(void) { v60.modm = 1; return opSTTASK(); }
