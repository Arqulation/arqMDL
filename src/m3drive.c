/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// Model 3's drive boards: the wheel's (a racing cabinet's) and the force-feedback lever's (a joystick
// cabinet's), each a Z80 at 4 MHz with its program at 0 (up to 0x9000) and 8 KB of RAM at 0xe000. MAME
// has neither (its sets skip the lever's set-up in their code); here they follow Supermodel's reading
// of the boards (behaviour only). The main board writes a command byte on its 315-5649's port E,
// which the Z80 reads on its port 0x28, and reads the board's answer on port D, which the Z80 writes
// on port 0x29. Its other ports: 0x20 and 0x21 its two banks of DIP switches; 0x24 to 0x27 pick an A/D
// converter channel (a write) and read it out a bit at a time from bit 7 (eight reads, then 0xff);
// 0x2c its motor's encoder, at fault when bit 0 or 1 is set (never here); 0x11 its interrupts, 0x57
// turning them on and 0x53 off; 0x2a, 0x2d and 0x2e the motor, which nothing here turns. While its
// interrupts are on it takes a non-maskable one every 10000 of its clocks (2.5 ms).
//
// The A/D converter's channels: on the wheel's board the wheel on the second (the third the cabinet's
// banking, centred; the first and fourth unwired), on the lever's the lever's left and right on the
// second and its up and down on the first. They read the I/O board's inputs for the same controls, the
// motor never moving them.
//
// A source file of its own, because the Z80's register names (z80.inc's macros) are the V60's too.

#include "m3drive.h"

#include "inline.h"
#include "mdl.h"
#include "model1io.h"
#include "sets.h"

#include "z80.h"

#include <string.h>

enum { CLOCK_HZ = 4000000, NMI_CLOCKS = 10000, ROM_TOP = 0x9000 };

// The board's state: no pointers, so that a save state is a copy of it.
static struct {
	struct Z80 cpu;
	uint8_t ram[0x2000];
	uint64_t clock;    // the Z80's clocks since power-on
	uint64_t nmiAt;    // its next interrupt's, while they're on
	bool nmiOn;
	uint8_t command;   // the main board's last command byte
	uint8_t answer;    // the board's, to the main board
	uint8_t adcChannel, adcBits, adcValue;  // the channel picked (0x24 to 0x27) and the bits left of it
} drv;

#define z80 (drv.cpu)

// Not state: the program, read from the set at power-on, the board's kind and the time base.
static const uint8_t* rom;
static uint32_t romSize;
static bool present, lever;
static uint64_t mainHz;

// The A/D converter's channel, as it reads when picked.
static uint8_t adcRead(uint8_t port) {
	switch (port) {
	case 0x24:
		return lever ? model1ioInputs.analog[1] : 0;
	case 0x25:
		return model1ioInputs.analog[0];
	case 0x26:
		return 0x80;
	default:
		return lever ? 0x80 : 0;
	}
}

// ---- The Z80's bus: what isn't there reads 0xff.

static uint8_t busRead(uint16_t a) {
	if (a < ROM_TOP) {
		return a < romSize ? rom[a] : 0xff;
	}
	return a >= 0xe000 ? drv.ram[a & 0x1fff] : 0xff;
}

static void busWrite(uint16_t a, uint8_t data) {
	if (a >= 0xe000) {
		drv.ram[a & 0x1fff] = data;
	}
}

static uint8_t portRead(uint16_t address) {
	uint8_t const port = (uint8_t) address;
	switch (port) {
	case 0x20:
		return 0xcf;  // DIP switches: the motor's strength at its middle
	case 0x21:
		return 0xff;
	case 0x24: case 0x25: case 0x26: case 0x27:
		if (port != drv.adcChannel || !drv.adcBits) {
			return 0xff;
		}
		drv.adcBits--;
		return drv.adcValue >> drv.adcBits & 1;
	case 0x28:
		return drv.command;
	case 0x2c:
		return 0;  // the encoder: no fault
	}
	return 0xff;
}

static void portWrite(uint16_t address, uint8_t data) {
	uint8_t const port = (uint8_t) address;
	switch (port) {
	case 0x11:
		if (data == 0x57 && !drv.nmiOn) {
			drv.nmiOn = true;
			drv.nmiAt = drv.clock + NMI_CLOCKS;
		} else if (data == 0x53) {
			drv.nmiOn = false;
		}
		break;
	case 0x24: case 0x25: case 0x26: case 0x27:
		drv.adcChannel = port;
		drv.adcBits = 8;
		drv.adcValue = adcRead(port);
		break;
	case 0x29:
		drv.answer = data;
		break;
	}
}

#define Z80_STEP(clocks) (drv.clock += (clocks))
#define Z80_READ(address) busRead(address)
#define Z80_FETCH(address) busRead(address)
#define Z80_WRITE(address, data) busWrite((address), (data))
#define Z80_IN(address) portRead(address)
#define Z80_OUT(address, data) portWrite((address), (data))
#include "z80.inc"

// The main board's clocks as the board's.
static uint64_t boardClock(uint64_t at) {
	return at / mainHz * CLOCK_HZ + at % mainHz * CLOCK_HZ / mainHz;
}

static OUT_OF_LINE void runTo(uint64_t at) {
	uint64_t const end = boardClock(at);
	while (drv.clock < end) {
		if (drv.nmiOn && drv.clock >= drv.nmiAt) {
			drv.nmiAt += NMI_CLOCKS;
			z80Nmi();
			continue;
		}
		z80Instruction();
	}
}

bool m3drivePresent(void) {
	return present;
}

void m3driveRunTo(uint64_t at) {
	if (present) {
		runTo(at);
	}
}

void m3driveCommand(uint8_t data, uint64_t at) {
	if (present) {
		runTo(at);
		drv.command = data;
	}
}

uint8_t m3driveAnswer(uint64_t at) {
	if (present) {
		runTo(at);
	}
	return drv.answer;
}

bool m3drivePower(uint64_t hz) {
	const struct MdlRegionData* wheel = &mdlGame.region[MDL_REGION_DRIVEBD];
	const struct MdlRegionData* ffb = &mdlGame.region[MDL_REGION_FFCPU];
	const struct MdlRegionData* program = ffb->data ? ffb : wheel;
	memset(&drv, 0, sizeof(drv));
	rom = program->data;
	romSize = program->data ? program->size : 0;
	present = romSize != 0;
	lever = program == ffb;
	mainHz = hz;
	z80Power(MOSFET_NMOS);
	return present;
}

size_t m3driveStateSize(void) {
	return present ? sizeof(drv) : 0;
}

void m3driveStateSave(void* data) {
	if (present) {
		z80PackFlags();
		memcpy(data, &drv, sizeof(drv));
	}
}

void m3driveStateLoad(const void* data) {
	if (present) {
		memcpy(&drv, data, sizeof(drv));
		z80UnpackFlags();
		z80Loaded();
	}
}
