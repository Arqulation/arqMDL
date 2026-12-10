/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Follows MAME 0.289's model2.cpp (its drive board; BSD-3-Clause, copyright R. Belmont, Olivier
 * Galibert, ElSemi, Angelo Salese and Matthew Daniels), 315_5296.cpp (BSD-3-Clause, copyright hap) and
 * msm6253.cpp (BSD-3-Clause, copyright AJR); see LICENSES/BSD-3-Clause-MAME.txt. */

// Model 2's drive board, SJ25-0207-01: a Z80 at 4 MHz with its program below 0x8000 and 8 KB of RAM at
// 0xe000, two 315-5296 I/O chips and an MSM6253 A/D converter. The main board writes it a command
// byte, which it reads on its first 315-5296's ports G and H after an interrupt; the vertical blank
// interrupts it too. From its program: its second 315-5296's port G drives the wheel's motor (active
// low: bits 0-5 the torque, bit 7 one way and bit 6 the other, both high for off), ports C and D are
// its two 7-segment LEDs (the command in hex), the MSM6253's first channel reads the wheel's position,
// and its first 315-5296's port D echoes each command back. Nothing on the main board reads that echo
// (MAME wires it to nothing, and the main boards' ports for it read 0xff), so the board runs behind
// the main board, brought up to each command and to each frame's end, and its motor's torque is all
// that comes out of it.
//
// A source file of its own, because the Z80's register names (z80.inc's macros) are the V60's too.

#include "driveboard.h"

#include "inline.h"
#include "mdl.h"
#include "sets.h"

#include "z80.h"

#include <string.h>

enum { CLOCK_HZ = 4000000 };

// A 315-5296 (MAME's): eight ports, each an input or, where its bit in the direction register is set,
// an output latch; the chip's name at 8 to 0xb; its CNT register at 0xc (and 0xe), the direction
// register at 0xd (and 0xf).
struct Io5296 {
	uint8_t latch[8];
	uint8_t dir, cnt;
};

// The board's state: no pointers, so that a save state is a copy of it.
static struct {
	struct Z80 cpu;
	uint8_t ram[0x2000];
	uint64_t clock;    // the Z80's clocks since power-on
	bool irq;          // the Z80's interrupt line: held until the Z80 takes it (MAME's HOLD_LINE)
	uint8_t command;   // the main board's last command byte
	uint8_t adcShift;  // the MSM6253's shift register, read out a bit at a time from bit 7
	uint8_t wheel;     // the wheel's position, the MSM6253's first channel
	struct Io5296 io[2];
} drv;

#define z80 (drv.cpu)

// Not state: the program, read from the set at power-on, and the time base.
static const uint8_t* rom;
static uint32_t romSize;
static bool present;
static uint64_t unitsPerClock;

static uint64_t now(void) {
	return drv.clock * unitsPerClock;
}

// ---- The motor (what comes out: not state)

// The torque the second 315-5296's port G drives the motor with, signed by its direction: bits 0-5 the
// torque, active low; bit 7 low one way, bit 6 low the other; both high (or the port an input), off.
static int motorTorque(void) {
	struct Io5296 const* io = &drv.io[1];
	if (!(io->dir >> 6 & 1) || (io->latch[6] & 0xc0) == 0xc0) {
		return 0;
	}
	int const torque = ~io->latch[6] & 0x3f;
	return io->latch[6] & 0x80 ? -torque : torque;
}

static int motorLast;    // the torque after the last write to the second 315-5296
static unsigned jolts;   // how far the torque has moved since driveJolts last read it

static void motorChanged(void) {
	int const torque = motorTorque();
	jolts += (unsigned) (torque > motorLast ? torque - motorLast : motorLast - torque);
	motorLast = torque;
}

// ---- The 315-5296s

// What a port reads while it is an input: the command byte on the first chip's G and H; nothing else
// is wired (MAME's 0xff).
static uint8_t ioPortIn(int chip, int port) {
	return chip == 0 && (port == 6 || port == 7) ? drv.command : 0xff;
}

static uint8_t ioRead(int chip, unsigned offset) {
	struct Io5296 const* io = &drv.io[chip];
	switch (offset & 0xf) {
	case 0x0: case 0x1: case 0x2: case 0x3: case 0x4: case 0x5: case 0x6: case 0x7:
		return io->dir >> (offset & 7) & 1 ? io->latch[offset & 7] : ioPortIn(chip, (int) (offset & 7));
	case 0x8:
		return 'S';
	case 0x9:
		return 'E';
	case 0xa:
		return 'G';
	case 0xb:
		return 'A';
	case 0xc:
	case 0xe:
		return io->cnt;
	default:  // 0xd, 0xf
		return io->dir;
	}
}

static void ioWrite(int chip, unsigned offset, uint8_t data) {
	struct Io5296* io = &drv.io[chip];
	switch (offset & 0xf) {
	case 0x0: case 0x1: case 0x2: case 0x3: case 0x4: case 0x5: case 0x6: case 0x7:
		io->latch[offset & 7] = data;
		break;
	case 0xe:
		io->cnt = data;  // its CNT pins go nowhere on this board
		break;
	case 0xf:
		io->dir = data;
		break;
	}
	if (chip == 1) {
		motorChanged();
	}
}

// ---- The trace (not state)

FILE* driveTrace;
uint32_t driveTraceFrame;
static uint16_t traced[2][256];  // each port's last value read and written, plus 0x100 once there is one

static void trace(int write, uint8_t port, uint8_t value) {
	if (traced[write][port] != (0x100 | value)) {
		traced[write][port] = 0x100 | value;
		fprintf(driveTrace, "%u %c %02x %02x\n", driveTraceFrame, write ? 'w' : 'r', port, value);
	}
}

// ---- The Z80's bus: its program below 0x8000, RAM at 0xe000; I/O ports (on the address's low byte)
// 0x00 the watchdog, 0x20-0x2f and 0x40-0x4f the 315-5296s, 0x80-0x83 the MSM6253. What isn't there
// reads 0, as MAME's unmapped ones do.

static uint8_t busRead(uint16_t a) {
	if (a < 0x8000) {
		return a < romSize ? rom[a] : 0;
	}
	return a >= 0xe000 ? drv.ram[a & 0x1fff] : 0;
}

static void busWrite(uint16_t a, uint8_t data) {
	if (a >= 0xe000) {
		drv.ram[a & 0x1fff] = data;
	}
}

static uint8_t portValue(uint8_t port) {
	if (port >= 0x20 && port <= 0x2f) {
		return ioRead(0, port);
	}
	if (port >= 0x40 && port <= 0x4f) {
		return ioRead(1, port);
	}
	if (port >= 0x80 && port <= 0x83) {
		// The MSM6253's serial output: its shift register's top bit, a zero shifted in behind it.
		uint8_t const bit = drv.adcShift >> 7;
		drv.adcShift = (uint8_t) (drv.adcShift << 1);
		return bit;
	}
	return 0;
}

static uint8_t portRead(uint16_t address) {
	uint8_t const port = (uint8_t) address, value = portValue(port);
	if (driveTrace) {
		trace(0, port, value);
	}
	return value;
}

static void portWrite(uint16_t address, uint8_t data) {
	uint8_t const port = (uint8_t) address;
	if (driveTrace) {
		trace(1, port, data);
	}
	if (port >= 0x20 && port <= 0x2f) {
		ioWrite(0, port, data);
	} else if (port >= 0x40 && port <= 0x4f) {
		ioWrite(1, port, data);
	} else if (port >= 0x80 && port <= 0x83) {
		// The MSM6253 latches the channel the address picks into its shift register (the data is
		// unused); only the first channel is wired, to the wheel.
		drv.adcShift = (port & 3) == 0 && !driveMameAdc ? drv.wheel : 0xff;
	}
}

#define Z80_STEP(clocks) (drv.clock += (clocks))
#define Z80_READ(address) busRead(address)
#define Z80_FETCH(address) busRead(address)
#define Z80_WRITE(address, data) busWrite((address), (data))
#define Z80_IN(address) portRead(address)
#define Z80_OUT(address, data) portWrite((address), (data))
#include "z80.inc"

static OUT_OF_LINE void runTo(uint64_t time) {
	while (now() < time) {
		if (drv.irq && z80.iff1 && !z80.ei) {
			drv.irq = false;  // taken: MAME's HOLD_LINE lets the line go as the Z80 acknowledges it
			z80Irq(0xff);
			continue;
		}
		z80Instruction();
	}
}

bool drivePresent(void) {
	return present;
}

void driveRunTo(uint64_t at) {
	if (present) {
		runTo(at);
	}
}

void driveCommand(uint8_t data, uint64_t at) {
	if (present) {
		runTo(at);
		drv.command = data;
		drv.irq = true;
	}
}

void driveVblank(uint64_t at) {
	if (present) {
		runTo(at);
		drv.irq = true;
	}
}

void driveWheel(uint8_t position) {
	drv.wheel = position;
}

unsigned driveTorque(void) {
	int const torque = present ? motorTorque() : 0;
	return (unsigned) (torque < 0 ? -torque : torque);
}

unsigned driveJolts(void) {
	unsigned const moved = jolts;
	jolts = 0;
	return moved;
}

bool driveMameAdc;

bool drivePower(uint64_t unitsPerSecond) {
	const struct MdlRegionData* program = &mdlGame.region[MDL_REGION_DRIVECPU];
	memset(&drv, 0, sizeof(drv));
	memset(traced, 0, sizeof(traced));
	motorLast = 0;
	jolts = 0;
	rom = program->data;
	romSize = program->data ? program->size : 0;
	present = romSize != 0;
	unitsPerClock = unitsPerSecond / CLOCK_HZ;
	drv.wheel = 0x80;
	z80Power(MOSFET_NMOS);
	return present;
}

size_t driveStateSize(void) {
	return present ? sizeof(drv) : 0;
}

void driveStateSave(void* data) {
	if (present) {
		z80PackFlags();
		memcpy(data, &drv, sizeof(drv));
	}
}

void driveStateLoad(const void* data) {
	if (present) {
		memcpy(&drv, data, sizeof(drv));
		z80UnpackFlags();
		z80Loaded();
		motorLast = motorTorque();
		jolts = 0;
	}
}
