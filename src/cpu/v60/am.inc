/* Copyright (c) Farfetch'd, R. Belmont
 * Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Ported from MAME 0.289's src/devices/cpu/v60/am.hxx (BSD-3-Clause, copyright Farfetch'd and
 * R. Belmont); see LICENSES/BSD-3-Clause-MAME.txt. Part of v60.inc, which includes it. */
// NOTE for bit string / field addressing
// ************************************
// v60.moddim must be passed as 10 for bit string instructions,
// and as 11 for bit field instructions




// Addressing mode functions and tables
#include "am1.inc" // ReadAM
#include "am2.inc" // ReadAMAddress
#include "am3.inc" // WriteAM

/*
  Input:
  v60.modadd
    v60.moddim

  Output:
    v60.amout
    amLength
*/

static uint32_t ReadAM(void)
{
	v60.modm = v60.modm?1:0;
	v60.modval = OpRead8(v60.modadd);
	return s_AMTable1[v60.modm][v60.modval >> 5]();
}

static uint32_t BitReadAM(void)
{
	v60.modm = v60.modm?1:0;
	v60.modval = OpRead8(v60.modadd);
	return s_BAMTable1[v60.modm][v60.modval >> 5]();
}



/*
  Input:
  v60.modadd
    v60.moddim

  Output:
    v60.amout
    v60.amflag
    amLength
*/

static uint32_t ReadAMAddress(void)
{
	v60.modm = v60.modm?1:0;
	v60.modval = OpRead8(v60.modadd);
	return s_AMTable2[v60.modm][v60.modval >> 5]();
}

static uint32_t BitReadAMAddress(void)
{
	v60.modm = v60.modm?1:0;
	v60.modval = OpRead8(v60.modadd);
	return s_BAMTable2[v60.modm][v60.modval >> 5]();
}

/*
  Input:
  v60.modadd
    v60.moddim
    v60.modwritevalb / H/W

  Output:
    v60.amout
    amLength
*/

static uint32_t WriteAM(void)
{
	v60.modm = v60.modm?1:0;
	v60.modval = OpRead8(v60.modadd);
	return s_AMTable3[v60.modm][v60.modval >> 5]();
}
