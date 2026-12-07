/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// Model 1's I/O board. A source file of its own, because the Z80's register names (z80.inc's macros)
// are the V60's too.

#include "model1io.h"
#include "model1.h"

#include "z80.h"

#include <string.h>

struct Model1IoInputs model1ioInputs;
uint64_t model1ioInstructions;

// The 93C46's states and commands (MAME's eeprom_serial_base_device).
enum { EE_IN_RESET, EE_WAIT_FOR_START_BIT, EE_WAIT_FOR_COMMAND, EE_READING_DATA, EE_WAIT_FOR_DATA, EE_WAIT_FOR_COMPLETION };
enum { EE_INVALID, EE_READ, EE_WRITE, EE_ERASE, EE_LOCK, EE_UNLOCK, EE_WRITEALL, EE_ERASEALL };
// It has 64 cells of 16 bits; a command is a start bit, two bits of opcode and six of address.
enum { EE_CELLS = 64, EE_ADDRESS_BITS = 6, EE_DATA_BITS = 16 };
// How long a write or an erase keeps it busy, in the Z80's clocks (MAME's times: 1.75 ms to write a cell,
// 1 ms to erase one, 8 ms for all of them).
enum { EE_WRITE_TIME = 7000, EE_ERASE_TIME = 4000, EE_ALL_TIME = 32000 };

// The board's state: no pointers, so that a save state is a copy of it.
static struct {
	struct Z80 cpu;
	uint8_t ram[0x2000];  // 0x4000

	// The 315-5338A: seven ports, each an input or an output, and a serial path to the shared RAM (an
	// address set a byte at a time, then a byte read or written there).
	uint8_t portValue[7], portConfig;  // a config bit set: that port is an input
	uint8_t serialOutput, command;
	uint16_t address;
	bool secondary;  // port A bit 0: the second set of controls

	uint8_t adcShift;  // the MSM6253's shift register, read a bit at a time

	struct {
		uint16_t cell[EE_CELLS];
		uint8_t state, command, cs, clk, di, locked, bits;
		uint16_t accum, address;
		uint32_t shift;
		uint64_t csRise, busyUntil;  // in the Z80's clocks
	} eeprom;

	uint64_t clock;  // the Z80's clocks since power-on
	bool running;
} io;

#define z80 (io.cpu)

static const uint8_t* rom;
static uint32_t romSize;
static uint8_t* shared;
static FILE* traceFile;

// ---- The 93C46 (MAME's eeprom_serial_93cxx_device, 16 bits wide, cells read one at a time)

static bool eeReady(void) {
	return io.clock >= io.eeprom.busyUntil;
}

static void eeState(int state) {
	io.eeprom.state = (uint8_t) state;
}

static void eeCommand(void) {
	uint16_t const accum = io.eeprom.accum;
	io.eeprom.address = accum & ((1 << EE_ADDRESS_BITS) - 1);
	io.eeprom.command = EE_INVALID;
	switch (accum >> EE_ADDRESS_BITS) {
	case 0:
		io.eeprom.command = (const uint8_t[]) { EE_LOCK, EE_WRITEALL, EE_ERASEALL, EE_UNLOCK }[io.eeprom.address >> (EE_ADDRESS_BITS - 2)];
		io.eeprom.address = 0;
		break;
	case 1: io.eeprom.command = EE_WRITE; break;
	case 2: io.eeprom.command = EE_READ; break;
	case 3: io.eeprom.command = EE_ERASE; break;
	}
	io.eeprom.bits = 0;
	switch (io.eeprom.command) {
	case EE_READ:
		io.eeprom.shift = 0;
		eeState(EE_READING_DATA);
		break;
	case EE_WRITE:
	case EE_WRITEALL:
		io.eeprom.shift = 0;
		eeState(EE_WAIT_FOR_DATA);
		break;
	case EE_ERASE:
		if (io.eeprom.locked) {
			eeState(EE_IN_RESET);
			break;
		}
		io.eeprom.cell[io.eeprom.address] = 0xffff;
		io.eeprom.busyUntil = io.clock + EE_ERASE_TIME;
		eeState(EE_WAIT_FOR_COMPLETION);
		break;
	case EE_LOCK:
	case EE_UNLOCK:
		io.eeprom.locked = io.eeprom.command == EE_LOCK;
		eeState(EE_IN_RESET);
		break;
	case EE_ERASEALL:
		if (io.eeprom.locked) {
			eeState(EE_IN_RESET);
			break;
		}
		memset(io.eeprom.cell, 0xff, sizeof(io.eeprom.cell));
		io.eeprom.busyUntil = io.clock + EE_ALL_TIME;
		eeState(EE_WAIT_FOR_COMPLETION);
		break;
	}
}

static void eeWriteCommand(void) {
	if (io.eeprom.locked) {
		eeState(EE_IN_RESET);
		return;
	}
	uint16_t const data = (uint16_t) io.eeprom.shift;
	if (io.eeprom.command == EE_WRITE) {
		io.eeprom.cell[io.eeprom.address] = data;
		io.eeprom.busyUntil = io.clock + EE_WRITE_TIME;
	} else {
		// WRAL only clears bits, as MAME has it.
		for (int i = 0; i < EE_CELLS; i++) {
			io.eeprom.cell[i] &= data;
		}
		io.eeprom.busyUntil = io.clock + EE_ALL_TIME;
	}
	eeState(EE_WAIT_FOR_COMPLETION);
}

enum { EE_CS_RISE, EE_CS_FALL, EE_CLK_RISE, EE_CLK_FALL };

static void eeEvent(int event) {
	switch (io.eeprom.state) {
	case EE_IN_RESET:
		if (event == EE_CS_RISE) {
			eeState(EE_WAIT_FOR_START_BIT);
		}
		break;
	case EE_WAIT_FOR_START_BIT:
		if (event == EE_CLK_RISE && io.eeprom.di && eeReady() && io.clock > io.eeprom.csRise) {
			io.eeprom.accum = 0;
			io.eeprom.bits = 0;
			eeState(EE_WAIT_FOR_COMMAND);
		} else if (event == EE_CS_FALL) {
			eeState(EE_IN_RESET);
		}
		break;
	case EE_WAIT_FOR_COMMAND:
		if (event == EE_CLK_RISE) {
			io.eeprom.accum = (uint16_t) (io.eeprom.accum << 1 | io.eeprom.di);
			if (++io.eeprom.bits == 2 + EE_ADDRESS_BITS) {
				eeCommand();
			}
		} else if (event == EE_CS_FALL) {
			eeState(EE_IN_RESET);
		}
		break;
	case EE_READING_DATA:
		if (event == EE_CLK_RISE) {
			// The cell is loaded on the first clock; after it, ones are shifted in.
			if (io.eeprom.bits++ == 0) {
				io.eeprom.shift = (uint32_t) io.eeprom.cell[io.eeprom.address & (EE_CELLS - 1)] << (32 - EE_DATA_BITS);
			} else {
				io.eeprom.shift = io.eeprom.shift << 1 | 1;
			}
		} else if (event == EE_CS_FALL) {
			eeState(EE_IN_RESET);
		}
		break;
	case EE_WAIT_FOR_DATA:
		if (event == EE_CLK_RISE) {
			io.eeprom.shift = io.eeprom.shift << 1 | io.eeprom.di;
			if (++io.eeprom.bits == EE_DATA_BITS) {
				eeWriteCommand();
			}
		} else if (event == EE_CS_FALL) {
			eeState(EE_IN_RESET);
		}
		break;
	case EE_WAIT_FOR_COMPLETION:
		if (event == EE_CS_FALL) {
			eeState(EE_IN_RESET);
		}
		break;
	}
}

// DO: while it waits for a start bit, whether it is ready; while it reads, the bit it shifts out; else
// high (it floats, pulled up).
static int eeDataOut(void) {
	if (io.eeprom.state == EE_WAIT_FOR_START_BIT) {
		return eeReady();
	}
	if (io.eeprom.state == EE_READING_DATA) {
		return io.eeprom.shift >> 31;
	}
	return 1;
}

static void eeLines(uint8_t data) {
	// In MAME's order: CLK, DI, then CS.
	int const clk = data >> 7 & 1, di = data >> 5 & 1, cs = data >> 6 & 1;
	if (clk != io.eeprom.clk) {
		io.eeprom.clk = (uint8_t) clk;
		eeEvent(clk ? EE_CLK_RISE : EE_CLK_FALL);
	}
	io.eeprom.di = (uint8_t) di;
	if (cs != io.eeprom.cs) {
		io.eeprom.cs = (uint8_t) cs;
		if (cs) {
			io.eeprom.csRise = io.clock;
		}
		eeEvent(cs ? EE_CS_RISE : EE_CS_FALL);
	}
}

// ---- The 315-5338A (MAME's sega_315_5338a_device, with model1io_device's port callbacks)

static uint8_t portIn(int port) {
	struct Model1IoInputs const* in = &model1ioInputs;
	switch (port) {
	case 1:
	case 2:
	case 3:
		return io.secondary ? in->dsw[port - 1] : in->digital[port - 1];
	case 6:
		// EEPROM DO in bit 7, bits 4-6 high, the board's four buttons below.
		return (uint8_t) (eeDataOut() << 7 | 0x70 | (in->buttons & 0x0f));
	}
	return 0xff;  // port A, port E (no drive board), port F
}

static void portOut(int port, uint8_t data) {
	if (port == 0) {
		eeLines(data);
		io.secondary = data & 1;
	}
}

static uint8_t chipRead(int offset) {
	switch (offset) {
	case 0x0: case 0x1: case 0x2: case 0x3: case 0x4: case 0x5: case 0x6:
		return (io.portConfig >> offset & 1) ? portIn(offset) : io.portValue[offset];
	case 0x8:
		return io.portConfig;
	case 0xa:
		return io.serialOutput;
	case 0xb:
		return io.command;
	case 0xc:
		return shared[io.address & 0x7ff];
	case 0xd:
		return 0x08;  // a transfer done, the command taken
	}
	return 0xff;
}

static void chipWrite(int offset, uint8_t data) {
	switch (offset) {
	case 0x0: case 0x1: case 0x2: case 0x3: case 0x4: case 0x5: case 0x6:
		// Written out even while the port is an input, as MAME has it.
		io.portValue[offset] = data;
		portOut(offset, data);
		break;
	case 0x8: {
		// A port turned from an input to an output puts out what was last written to it.
		uint8_t const changed = data ^ io.portConfig;
		for (int i = 0; i < 7; i++) {
			if ((changed >> i & 1) && !(data >> i & 1)) {
				portOut(i, io.portValue[i]);
			}
		}
		io.portConfig = data;
		break;
	}
	case 0x9:
		io.command = data;
		if (data == 0x00) {
			io.address = (uint16_t) ((io.address & 0xff00) | io.serialOutput);
		} else if (data == 0x01) {
			io.address = (uint16_t) ((io.address & 0x00ff) | io.serialOutput << 8);
		} else if (data == 0x07) {
			shared[io.address & 0x7ff] = io.serialOutput;
		} else if ((data & 0xf8) == 0x70) {
			shared[data & 7] = io.serialOutput;
		}
		break;
	case 0xa:
		io.serialOutput = data;
		break;
	}
}

// The main board runs on until the V60 has run the slice that holds this access, which is made at the
// start of its bus cycle (Z80_STEP has counted the cycle's three clocks already): MAME's Z80 makes it in
// the first slice that runs that clock, the first that ends past it.
static void sync(void) {
	model1SyncTo((io.clock - 2) * M1IO_UNITS_PER_CLOCK - 1);
}

// ---- The Z80's bus: the BIOS at 0x0000, RAM at 0x4000, the I/O controller at 0x8000, the converter at
// 0xc000. Nothing else answers (0), and it has no I/O ports.

static uint8_t busRead(uint16_t a) {
	if (a < 0x4000) {
		return a < romSize ? rom[a] : 0;
	}
	if (a < 0x6000) {
		return io.ram[a - 0x4000];
	}
	if (a >= 0x8000 && a < 0x8010) {
		sync();
		return chipRead(a & 0xf);
	}
	if (a >= 0xc000 && a < 0xc004) {
		// The MSM6253's top bit, shifted out.
		uint8_t const bit = io.adcShift >> 7;
		io.adcShift = (uint8_t) (io.adcShift << 1);
		return bit;
	}
	return 0;
}

static void busWrite(uint16_t a, uint8_t data) {
	if (a >= 0x4000 && a < 0x6000) {
		io.ram[a - 0x4000] = data;
	} else if (a >= 0x8000 && a < 0x8010) {
		sync();
		chipWrite(a & 0xf, data);
	} else if (a >= 0xc000 && a < 0xc004) {
		// The address picks an input, which the converter latches to shift out. Its four come from the
		// first set of controls or the second.
		io.adcShift = model1ioInputs.analog[(a & 3) + (io.secondary ? 4 : 0)];
	}
}

#define Z80_STEP(clocks) (io.clock += (clocks))
#define Z80_READ(address) busRead(address)
#define Z80_FETCH(address) busRead(address)
#define Z80_WRITE(address, data) busWrite((address), (data))
#define Z80_IN(address) ((void) (address), (uint8_t) 0)
#define Z80_OUT(address, data) ((void) (address), (void) (data))
#include "z80.inc"

// ---- Running

bool model1ioPower(const uint8_t* bios, uint32_t biosSize, const uint8_t* eeprom, uint32_t eepromSize, uint8_t* sharedRam) {
	memset(&io, 0, sizeof(io));
	rom = bios;
	romSize = bios ? biosSize : 0;
	shared = sharedRam;
	memset(io.portValue, 0xff, sizeof(io.portValue));
	// A blank EEPROM is all ones; a set's default is its cells, low byte first.
	memset(io.eeprom.cell, 0xff, sizeof(io.eeprom.cell));
	if (eeprom && eepromSize >= 2 * EE_CELLS) {
		for (int i = 0; i < EE_CELLS; i++) {
			io.eeprom.cell[i] = (uint16_t) (eeprom[2 * i] | eeprom[2 * i + 1] << 8);
		}
	}
	io.eeprom.locked = 1;
	io.eeprom.state = EE_IN_RESET;
	z80Power(MOSFET_NMOS);
	if (model1Mame285) {
		// MAME starts its Z80 with these; Zilog's starts with AF and SP all ones (as ares has it).
		z80.af.word = 0x0040;
		z80.ix.word = z80.iy.word = 0xffff;
		z80.sp = 0;
		z80UnpackFlags();
	}
	io.running = romSize >= 0x4000;
	return io.running;
}

static void traceLine(void) {
	z80PackFlags();
	fprintf(traceFile, "Z %04X %04X %04X %04X %04X %04X %04X %04X %llu\n", z80.pc, z80.af.word, z80.bc.word, z80.de.word, z80.hl.word,
		z80.ix.word, z80.iy.word, z80.sp, (unsigned long long) io.clock);
}

bool model1ioRunning(void) {
	return io.running;
}

uint64_t model1ioTime(void) {
	return io.clock * M1IO_UNITS_PER_CLOCK;
}

void model1ioStep(void) {
	if (traceFile) {
		traceLine();
	}
	z80Instruction();
	model1ioInstructions++;
}

uint8_t model1ioLamps(void) {
	return io.portValue[5];
}

uint8_t model1ioDrive(void) {
	return io.portValue[4];
}

size_t model1ioStateSize(void) {
	return sizeof(io);
}

void model1ioStateSave(void* data) {
	z80PackFlags();
	memcpy(data, &io, sizeof(io));
}

void model1ioStateLoad(const void* data) {
	memcpy(&io, data, sizeof(io));
	z80UnpackFlags();
}

void model1ioTrace(FILE* file) {
	traceFile = file;
}
