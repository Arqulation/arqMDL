/* Copyright (c) Farfetch'd, R. Belmont
 * Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Ported from MAME 0.289's src/devices/cpu/v60/op5.hxx (BSD-3-Clause, copyright Farfetch'd and
 * R. Belmont); see LICENSES/BSD-3-Clause-MAME.txt. Part of v60.inc, which includes it. */
/*
 *  HALT: must add log
 */

static uint32_t opBRK(void)
{
/*
    uint32_t oldPSW = v60_update_psw_for_exception(0, 0);

    SP -=4;
    V60_WRITE32(SP, EXCEPTION_CODE_AND_SIZE(0x0d00, 4));
    SP -=4;
    V60_WRITE32(SP, oldPSW);
    SP -=4;
    V60_WRITE32(SP, PC + 1);
    PC = GETINTVECT(13);
*/
	V60_LOG("Skipping BRK opcode! PC=%x", PC);

	return 1;
}

static uint32_t opBRKV(void)
{
	uint32_t oldPSW = v60_update_psw_for_exception(0, 0);

	SP -=4;
	V60_WRITE32(SP, PC);
	SP -=4;
	V60_WRITE32(SP, EXCEPTION_CODE_AND_SIZE(0x1501, 4));
	SP -=4;
	V60_WRITE32(SP, oldPSW);
	SP -=4;
	V60_WRITE32(SP, PC + 1);
	PC = GETINTVECT(21);

	return 0;
}

static uint32_t opCLRTLBA(void)
{
	// @@@ TLB not yet supported
	V60_LOG("Skipping CLRTLBA opcode! PC=%x\n", PC);
	return 1;
}

static uint32_t opDISPOSE(void)
{
	SP = FP;
	FP = V60_READ32(SP);
	SP +=4;

	return 1;
}

static uint32_t opHALT(void)
{
	// @@@ It should wait for an interrupt to occur
	//V60_LOG("HALT found: skipping");
	return 1;
}

static uint32_t opNOP(void) /* TRUSTED */
{
	return 1;
}

static uint32_t opRSR(void)
{
	PC = V60_READ32(SP);
	SP +=4;

	return 0;
}

static uint32_t opTRAPFL(void)
{
	if ((TKCW & 0x1F0) & ((v60ReadPSW() & 0x1F00) >> 4))
	{
		// @@@ FPU exception
		V60_FATAL("Hit TRAPFL! PC=%x\n", PC);
	}

	return 1;
}
