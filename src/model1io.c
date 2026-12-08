/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// Model 1's I/O boards, both kinds. A source file of its own, because the Z80's register names (z80.inc's
// macros) are the V60's too. The second kind follows MAME 0.289's model1io2.cpp, tmpz84c015.cpp,
// z80ctc.cpp, z80pio.cpp and z80daisy.cpp (BSD-3-Clause; Dirk Best, hap, Wilbert Pol, Curt Coder, Aaron
// Giles); see LICENSES/BSD-3-Clause-MAME.txt.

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
// How long a write or an erase keeps it busy, in microseconds (MAME's times: 1.75 ms to write a cell,
// 1 ms to erase one, 8 ms for all of them).
enum { EE_WRITE_TIME = 1750, EE_ERASE_TIME = 1000, EE_ALL_TIME = 8000 };

// The second kind's Z80 runs at 19.6608 MHz / 2: a clock is 3125/384 of the main board's units.
enum { IO2_CLOCK = 9830400, IO2_UNITS_NUM = 3125, IO2_UNITS_DEN = 384 };

// Its CTC's interrupt states (MAME's daisy chain's): an interrupt asked for, one being served.
enum { DAISY_INT = 1, DAISY_IEO = 2 };
// Its PIO's modes and what its next control word is.
enum { PIO_OUTPUT, PIO_INPUT, PIO_BIDIRECTIONAL, PIO_BIT_CONTROL };
enum { PIO_ANY, PIO_IOR, PIO_MASK };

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
	bool second;  // the second kind of board

	// The second kind's TMPZ84C015 beside its Z80: the CTC's four channels (a channel's timer counts in
	// the Z80's clocks: its next zero, never while stopped), its PIO's two ports and its SIO's two
	// channels' write registers.
	struct {
		uint8_t vector;
		struct CtcChannel {
			uint8_t mode;
			bool constantNext, waiting;
			uint16_t tconst;
			uint8_t down;
			uint8_t intState;
			uint64_t zeroAt, period;
		} ch[4];
	} ctc;
	struct {
		uint8_t mode, next, ior, icw, mask, vector, output;
	} pio[2];
	struct {
		uint8_t pointer, wr[8];
		// Its transmitter: a byte waits in its buffer while one is being sent, until txIdleAt (in the
		// Z80's clocks: the shift register is idle from then; CTC_NEVER while its clock doesn't run).
		bool txFull;
		uint64_t txIdleAt;
	} sio[2];
	uint8_t wdtmr, priority;
	uint8_t lcdData;
	uint32_t fpgaCounter;
	bool r360;
	uint8_t r360Status;  // what the R360 cabinet's controller reports, on port C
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

// A time in microseconds, in the Z80's clocks (rounded up).
static uint64_t eeClocks(uint32_t us) {
	uint64_t const hz = io.second ? IO2_CLOCK : 4000000;
	return ((uint64_t) us * hz + 999999) / 1000000;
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
		io.eeprom.busyUntil = io.clock + eeClocks(EE_ERASE_TIME);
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
		io.eeprom.busyUntil = io.clock + eeClocks(EE_ALL_TIME);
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
		io.eeprom.busyUntil = io.clock + eeClocks(EE_WRITE_TIME);
	} else {
		// WRAL only clears bits, as MAME has it.
		for (int i = 0; i < EE_CELLS; i++) {
			io.eeprom.cell[i] &= data;
		}
		io.eeprom.busyUntil = io.clock + eeClocks(EE_ALL_TIME);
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

// In MAME's order: CLK, DI, then CS.
static void eeLines(int clk, int di, int cs) {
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

// ---- The 315-5338A (MAME's sega_315_5338a_device, with model1io_device's or model1io2_device's port
// callbacks)

// An R360 cabinet's controller (MAME's r360_w, "the feedback board protocol"), as MAME has it: a game
// state written to port E sets the status the controller reports on port C (inverted), the one each
// state is waiting for (0x44 lever up, 0x45 button pushed, 0x46 game start; 0x40 the default), as
// though the player did at once what each asks; 0xaf asks for the throttle. Before any command it
// reports 0. What the real controller reports, and when, is open.
static void r360Command(uint8_t data) {
	switch (data) {
	case 0xbf:  // initialising
	case 0xbe:  // the attract mode
	case 0xba:  // in the game
	case 0xb9:  // game over
		io.r360Status = (uint8_t) ~0x40;
		break;
	case 0xbd:  // lower the safety bar and so on
		io.r360Status = (uint8_t) ~0x44;
		break;
	case 0xbc:  // push the emergency button
		io.r360Status = (uint8_t) ~0x45;
		break;
	case 0xbb:  // ready to go
		io.r360Status = (uint8_t) ~0x46;
		break;
	case 0xaf:
		io.r360Status = (uint8_t) ~model1ioInputs.throttle;
		break;
	}
}

static uint8_t portIn(int port) {
	struct Model1IoInputs const* in = &model1ioInputs;
	if (io.second) {
		// The cabinet's three digital ports (on an R360 cabinet the third is its controller's status);
		// port E reads the drive board, which isn't there.
		if (port == 2 && io.r360) {
			return io.r360Status;
		}
		return port < 3 ? in->digital[port] : 0xff;
	}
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
	if (io.second) {
		switch (port) {
		case 4:
			// To the drive board (on an R360 cabinet its controller) and the diagnostic LCD.
			io.lcdData = data;
			if (io.r360) {
				r360Command(data);
			}
			break;
		case 5:
			// The EEPROM's lines; the rest drive the LCD.
			eeLines(data >> 5 & 1, data >> 6 & 1, data >> 4 & 1);
			break;
		case 6:
			// Bit 7 is the MB3773's watchdog clock (not emulated), bit 5 a LED.
			io.secondary = data >> 6 & 1;
			break;
		}
		return;
	}
	if (port == 0) {
		eeLines(data >> 7 & 1, data >> 5 & 1, data >> 6 & 1);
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

// The main board's units at one of the Z80's clocks.
static uint64_t unitsAt(uint64_t clock) {
	return io.second ? clock * IO2_UNITS_NUM / IO2_UNITS_DEN : clock * M1IO_UNITS_PER_CLOCK;
}

// The main board runs on until the V60 has run the slice that holds this access, which is made at the
// start of its bus cycle (Z80_STEP has counted the cycle's three clocks already): MAME's Z80 makes it in
// the first slice that runs that clock, the first that ends past it.
static void sync(void) {
	model1SyncTo(unitsAt(io.clock - 2) - 1);
}

// ---- The MSM6253: an address latches one of the four inputs (of the first set of controls or the
// second), whose bits are then read out top first.

static uint8_t adcRead(void) {
	uint8_t const bit = io.adcShift >> 7;
	io.adcShift = (uint8_t) (io.adcShift << 1);
	return bit;
}

static void adcWrite(uint16_t a) {
	io.adcShift = model1ioInputs.analog[(a & 3) + (io.secondary ? 4 : 0)];
}

// ---- The first kind's bus: the BIOS at 0x0000, RAM at 0x4000, the I/O controller at 0x8000, the
// converter at 0xc000. Nothing else answers (0), and it has no I/O ports.

static uint8_t bus1Read(uint16_t a) {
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
		return adcRead();
	}
	return 0;
}

static void bus1Write(uint16_t a, uint8_t data) {
	if (a >= 0x4000 && a < 0x6000) {
		io.ram[a - 0x4000] = data;
	} else if (a >= 0x8000 && a < 0x8010) {
		sync();
		chipWrite(a & 0xf, data);
	} else if (a >= 0xc000 && a < 0xc004) {
		adcWrite(a);
	}
}

// ---- The second kind's bus: the BIOS's first 32 KB at 0x0000, the I/O controller at 0x8000, the board's
// buttons, jumpers and EEPROM at 0x8040, a DIP switch bank at 0x8080, an FPGA (for a light gun) at
// 0x8100, the converter at 0x8200, backup RAM at 0xe000 and RAM at 0xf000.

static uint8_t bus2Read(uint16_t a) {
	if (a < 0x8000) {
		return a < romSize ? rom[a] : 0;
	}
	if (a >= 0xe000) {
		return io.ram[a - 0xe000];
	}
	if (a < 0x8010) {
		sync();
		return chipRead(a & 0xf);
	}
	if (a == 0x8040) {
		// The four buttons (active low), the two jumpers off, EEPROM DO in bit 6, bit 7 high.
		return (uint8_t) (0x80 | eeDataOut() << 6 | 0x30 | (model1ioInputs.buttons & 0x0f));
	}
	if (a == 0x8080) {
		return model1ioInputs.dsw[0];
	}
	if (a >= 0x8100 && a < 0x8110) {
		// Until the FPGA has been loaded it reads 0x80; then the light guns, which no set here has.
		return io.fpgaCounter < 0x1400 ? 0x80 : (a & 0xf) < 8 ? 0x00 : (a & 0xf) == 8 ? 0xfc : 0xff;
	}
	if (a >= 0x8200 && a < 0x8208) {
		return adcRead();
	}
	return 0;
}

static void bus2Write(uint16_t a, uint8_t data) {
	if (a >= 0xe000) {
		io.ram[a - 0xe000] = data;
		return;
	}
	if (a >= 0x8000 && a < 0x8010) {
		sync();
		chipWrite(a & 0xf, data);
	} else if (a >= 0x8100 && a < 0x8110) {
		io.fpgaCounter++;
	} else if (a >= 0x8200 && a < 0x8208) {
		adcWrite(a);
	}
}

static uint8_t busRead(uint16_t a) {
	return io.second ? bus2Read(a) : bus1Read(a);
}

static void busWrite(uint16_t a, uint8_t data) {
	if (io.second) {
		bus2Write(a, data);
	} else {
		bus1Write(a, data);
	}
}

// ---- The TMPZ84C015's CTC (MAME's z80ctc_device): four channels, each counting down the Z80's clock
// (by 16 or 256) from its time constant, and at zero asking for an interrupt if told to. Only the timer
// mode with its own start counts here: nothing drives a channel's trigger on this board.

enum {
	CTC_INTERRUPT = 0x80, CTC_COUNTER = 0x40, CTC_PRESCALER_256 = 0x20, CTC_EDGE_RISING = 0x10,
	CTC_TRIGGER_CLOCK = 0x08, CTC_CONSTANT = 0x04, CTC_RESET = 0x02, CTC_CONTROL = 0x01,
};
#define CTC_NEVER UINT64_MAX

// The first zero of a channel that interrupts, which the Z80 checks before each instruction: worked out
// again after any channel's changes (ctcZeros). A channel that doesn't interrupt (the SIO's clocks, at
// zero every few microseconds) is brought up to where the others were run (ctcRanTo) only when it is read
// or written: its zeros change nothing else. Not state.
static uint64_t ctcFirstZero = CTC_NEVER;
static uint64_t ctcRanTo;

static void ctcZeros(void) {
	uint64_t at = CTC_NEVER;
	for (int i = 0; i < 4; i++) {
		if ((io.ctc.ch[i].mode & CTC_INTERRUPT) && io.ctc.ch[i].zeroAt < at) {
			at = io.ctc.ch[i].zeroAt;
		}
	}
	ctcFirstZero = at;
}

// The channels' zeros up to clock: the interrupts they ask for.
static void ctcRunDue(uint64_t clock) {
	for (int i = 0; i < 4; i++) {
		struct CtcChannel* c = &io.ctc.ch[i];
		while (c->zeroAt <= clock) {
			if (c->mode & CTC_INTERRUPT) {
				c->intState |= DAISY_INT;
			}
			c->down = (uint8_t) c->tconst;
			c->zeroAt += c->period;
		}
	}
	ctcZeros();
}

static inline void ctcRun(uint64_t clock) {
	ctcRanTo = clock;
	if (clock >= ctcFirstZero) {
		ctcRunDue(clock);
	}
}

static uint8_t ctcRead(int i) {
	ctcRunDue(ctcRanTo);
	// The count left, as MAME works it out from its timer.
	uint64_t const now = io.clock;
	if (io.ctc.ch[i].zeroAt == CTC_NEVER || io.ctc.ch[i].waiting) {
		return io.ctc.ch[i].down;
	}
	uint64_t const step = (io.ctc.ch[i].mode & CTC_PRESCALER_256) ? 256 : 16;
	return (uint8_t) ((io.ctc.ch[i].zeroAt - now) / step + 1);
}

// The time of an I/O write: the start of its I/O cycle (Z80_STEP has counted the cycle's four clocks
// already), where MAME's trace puts a timer started by it.
enum { IO_WRITE_LEAD = 4 };

static void ctcWriteChannel(int i, uint8_t data);

static void ctcWrite(int i, uint8_t data) {
	ctcWriteChannel(i, data);
	ctcZeros();
}

static void ctcWriteChannel(int i, uint8_t data) {
	uint64_t const now = io.clock - IO_WRITE_LEAD;
	ctcRanTo = now;
	ctcRunDue(now);
	if (io.ctc.ch[i].constantNext) {
		io.ctc.ch[i].tconst = data ? data : 0x100;
		io.ctc.ch[i].constantNext = false;
		io.ctc.ch[i].mode &= (uint8_t) ~CTC_RESET;
		io.ctc.ch[i].down = (uint8_t) io.ctc.ch[i].tconst;
		if (!(io.ctc.ch[i].mode & (CTC_COUNTER | CTC_TRIGGER_CLOCK))) {
			io.ctc.ch[i].period = (uint64_t) io.ctc.ch[i].tconst * ((io.ctc.ch[i].mode & CTC_PRESCALER_256) ? 256 : 16);
			io.ctc.ch[i].zeroAt = now + io.ctc.ch[i].period;
		} else {
			// A counter, or a timer waiting for its trigger: neither has a clock or a trigger here.
			io.ctc.ch[i].waiting = !(io.ctc.ch[i].mode & CTC_COUNTER);
			io.ctc.ch[i].zeroAt = CTC_NEVER;
		}
		return;
	}
	if (!(data & CTC_CONTROL)) {
		if (i == 0) {
			io.ctc.vector = data & 0xf8;
		}
		return;
	}
	if (data & CTC_RESET) {
		io.ctc.ch[i].down = ctcRead(i);
		io.ctc.ch[i].zeroAt = CTC_NEVER;
	} else if (!(io.ctc.ch[i].mode & CTC_COUNTER) && (data & CTC_COUNTER)) {
		io.ctc.ch[i].zeroAt = CTC_NEVER;
	}
	io.ctc.ch[i].mode = data;
	io.ctc.ch[i].constantNext = data & CTC_CONSTANT;
	if (!(data & CTC_INTERRUPT)) {
		io.ctc.ch[i].intState &= (uint8_t) ~DAISY_INT;
	}
}

// The daisy chain, the CTC first (the SIO and the PIO, after it, never interrupt here): whether a channel
// asks before one that is being served.
static bool ctcIrq(void) {
	for (int i = 0; i < 4; i++) {
		if (io.ctc.ch[i].intState & DAISY_IEO) {
			return false;
		}
		if (io.ctc.ch[i].intState & DAISY_INT) {
			return true;
		}
	}
	return false;
}

// The Z80 takes it: the first channel asking is being served, and its vector goes on the bus.
static uint8_t ctcAck(void) {
	for (int i = 0; i < 4; i++) {
		if (io.ctc.ch[i].intState & DAISY_INT) {
			io.ctc.ch[i].intState = DAISY_IEO;
			return (uint8_t) (io.ctc.vector + i * 2);
		}
	}
	return io.ctc.vector;
}

// A RETI: the first channel being served is done.
static void ctcReti(void) {
	for (int i = 0; i < 4; i++) {
		if (io.ctc.ch[i].intState & DAISY_IEO) {
			io.ctc.ch[i].intState &= (uint8_t) ~DAISY_IEO;
			return;
		}
	}
}

// ---- Its PIO (MAME's z80pio_device): two ports reading the board's other two DIP switch banks. Its
// interrupts aren't there (the programs leave them off).

static uint8_t pioRead(int port) {
	uint8_t const input = model1ioInputs.dsw[1 + port];
	switch (io.pio[port].mode) {
	case PIO_OUTPUT:
		return io.pio[port].output;
	case PIO_BIT_CONTROL:
		return (uint8_t) ((input & io.pio[port].ior) | (io.pio[port].output & ~io.pio[port].ior));
	}
	return input;
}

static void pioControl(int port, uint8_t data) {
	switch (io.pio[port].next) {
	case PIO_IOR:
		io.pio[port].ior = data;
		io.pio[port].next = PIO_ANY;
		return;
	case PIO_MASK:
		io.pio[port].mask = data;
		io.pio[port].next = PIO_ANY;
		return;
	}
	if (!(data & 1)) {
		io.pio[port].vector = data;
	} else if ((data & 0x0f) == 0x0f) {
		uint8_t const mode = data >> 6;
		if (mode != PIO_BIDIRECTIONAL || port == 0) {
			io.pio[port].mode = mode;
		}
		if (mode == PIO_BIT_CONTROL) {
			io.pio[port].next = PIO_IOR;
		}
	} else if ((data & 0x0f) == 0x07) {
		io.pio[port].icw = data;
		if (data & 0x10) {
			io.pio[port].next = PIO_MASK;
		}
	} else if ((data & 0x0f) == 0x03) {
		io.pio[port].icw = (uint8_t) ((data & 0x80) | (io.pio[port].icw & 0x7f));
	}
}

// ---- The Z80's I/O ports: the TMPZ84C015's own (the first kind has none). The SIO's write registers
// are kept and nothing else of it: nothing is attached to it, and the programs only set it up.

// ---- The SIO's transmitters, as far as the BIOSes see them (MAME's z80sio): a byte written while the
// shift register is idle goes into it at once, leaving the buffer empty; one written while it is busy
// waits in the buffer until the character before it has gone, the start, data, parity and stop bits at
// the channel's clock (CTC channel 2 or 3's zero counts) over its clock mode. MAME times that end to
// the bit slot its clock edges fall in; here it is the character's length from the write. The bytes
// go nowhere (nothing is plugged into either port), and nothing is received.

enum { SIO_WR3_RX_ENABLE = 0x01, SIO_WR5_TX_ENABLE = 0x08 };
enum { SIO_RR0_TX_EMPTY = 0x04, SIO_RR0_SYNC_HUNT = 0x10, SIO_RR0_TX_UNDERRUN = 0x40 };

// A character's length in the Z80's clocks, or CTC_NEVER while the channel's clock doesn't run.
static uint64_t sioCharClocks(int c) {
	struct CtcChannel const* t = &io.ctc.ch[2 + c];
	if (t->zeroAt == CTC_NEVER) {
		return CTC_NEVER;
	}
	uint8_t const wr4 = io.sio[c].wr[4], wr5 = io.sio[c].wr[5];
	static const uint8_t mode[4] = {1, 16, 32, 64};
	static const uint8_t dataBits[4] = {5, 7, 6, 8};
	// In half bits: the start bit, the data, the parity and 1, 1.5 or 2 stop bits.
	unsigned const halves = 2 * (1 + dataBits[wr5 >> 5 & 3] + (wr4 & 1)) + ((wr4 >> 2 & 3) + 1);
	return (uint64_t) halves * mode[wr4 >> 6] * t->period / 2;
}

// The transmitter up to now: a byte waiting goes into the shift register once it is idle.
static void sioTxRun(int c) {
	if (io.sio[c].txFull && (io.sio[c].wr[5] & SIO_WR5_TX_ENABLE) && io.sio[c].txIdleAt != CTC_NEVER &&
		io.sio[c].txIdleAt <= io.clock) {
		uint64_t const length = sioCharClocks(c);
		io.sio[c].txFull = false;
		io.sio[c].txIdleAt = length == CTC_NEVER ? CTC_NEVER : io.sio[c].txIdleAt + length;
	}
}

static void sioData(int c) {
	sioTxRun(c);
	bool const idle = io.sio[c].txIdleAt != CTC_NEVER && io.sio[c].txIdleAt <= io.clock;
	if (idle && (io.sio[c].wr[5] & SIO_WR5_TX_ENABLE)) {
		uint64_t const length = sioCharClocks(c);
		io.sio[c].txIdleAt = length == CTC_NEVER ? CTC_NEVER : io.clock + length;
	} else {
		io.sio[c].txFull = true;
	}
}

// A read register, the one WR0 points at (the pointer then goes back to 0). RR0: the transmit buffer, and
// with nothing plugged in no character received, CTS and DCD high and the sync input low (which the
// BIOSes don't look at). RR1: all sent, once the buffer and the shift register are empty. RR2 (channel
// B's): the vector.
static uint8_t sioStatus(int c) {
	sioTxRun(c);
	uint8_t const pointer = io.sio[c].pointer;
	io.sio[c].pointer = 0;
	switch (pointer) {
	case 0:
		return (uint8_t) ((io.sio[c].txFull ? 0 : SIO_RR0_TX_EMPTY) | SIO_RR0_SYNC_HUNT | SIO_RR0_TX_UNDERRUN);
	case 1:
		return !io.sio[c].txFull && io.sio[c].txIdleAt <= io.clock ? 0x01 : 0x00;
	case 2:
		return c ? io.sio[1].wr[2] : 0;
	}
	return 0;
}

static void sioControl(int c, uint8_t data) {
	if (!io.sio[c].pointer && (data >> 3 & 7) == 3) {
		// A channel reset: the transmitter and the receiver off, the transmitter emptied.
		io.sio[c].wr[3] &= (uint8_t) ~SIO_WR3_RX_ENABLE;
		io.sio[c].wr[5] &= (uint8_t) ~SIO_WR5_TX_ENABLE;
		io.sio[c].txFull = false;
		io.sio[c].txIdleAt = 0;
	}
	io.sio[c].wr[io.sio[c].pointer] = data;
	io.sio[c].pointer = io.sio[c].pointer ? 0 : data & 7;
}

static uint8_t portRead(uint16_t a) {
	if (!io.second) {
		return 0;
	}
	switch (a & 0xff) {
	case 0x10: case 0x11: case 0x12: case 0x13:
		return ctcRead(a & 3);
	case 0x19: case 0x1b:
		// The data register reads 0 (the default below), MAME's empty FIFO.
		return sioStatus(a >> 1 & 1);
	case 0x1c: case 0x1e:
		return pioRead(a >> 1 & 1);
	case 0xf0:
		return io.wdtmr;
	}
	return 0;
}

static void portWrite(uint16_t a, uint8_t data) {
	if (!io.second) {
		return;
	}
	switch (a & 0xff) {
	case 0x10: case 0x11: case 0x12: case 0x13:
		ctcWrite(a & 3, data);
		break;
	case 0x18: case 0x1a:
		sioData(a >> 1 & 1);
		break;
	case 0x19: case 0x1b:
		sioControl(a >> 1 & 1, data);
		break;
	case 0x1c: case 0x1e:
		io.pio[a >> 1 & 1].output = data;
		break;
	case 0x1d: case 0x1f:
		pioControl(a >> 1 & 1, data);
		break;
	case 0xf0:
		io.wdtmr = data;  // its watchdog's output goes nowhere on this board
		break;
	case 0xf4:
		io.priority = data & 7;  // the order of the CTC, SIO and PIO in the daisy chain
		break;
	}
}

#define Z80_STEP(clocks) (io.clock += (clocks))
#define Z80_READ(address) busRead(address)
#define Z80_FETCH(address) busRead(address)
#define Z80_WRITE(address, data) busWrite((address), (data))
#define Z80_IN(address) portRead(address)
#define Z80_OUT(address, data) portWrite((address), (data))
#include "z80.inc"

// ---- Running

bool model1ioPower(bool second, bool r360, const uint8_t* bios, uint32_t biosSize, const uint8_t* eeprom, uint32_t eepromSize,
	uint8_t* sharedRam) {
	memset(&io, 0, sizeof(io));
	io.second = second;
	io.r360 = second && r360;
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
	// The TMPZ84C015's parts as MAME resets them: each CTC channel stopped with a time constant of 256,
	// each PIO port an input with its mask set, the watchdog's mode register 0xfb.
	for (int i = 0; i < 4; i++) {
		io.ctc.ch[i].mode = CTC_RESET;
		io.ctc.ch[i].tconst = 0x100;
		io.ctc.ch[i].zeroAt = CTC_NEVER;
	}
	ctcZeros();
	for (int i = 0; i < 2; i++) {
		io.pio[i].mode = PIO_INPUT;
		io.pio[i].mask = 0xff;
	}
	io.wdtmr = 0xfb;
	z80Power(MOSFET_NMOS);
	if (model1Mame285) {
		// MAME starts its Z80 with these; Zilog's starts with AF and SP all ones (as ares has it).
		z80.af.word = 0x0040;
		z80.ix.word = z80.iy.word = 0xffff;
		z80.sp = 0;
		z80UnpackFlags();
	}
	io.running = romSize >= (second ? 0x8000u : 0x4000u);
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
	return unitsAt(io.clock);
}

void model1ioStep(void) {
	if (io.second) {
		// An interrupt the CTC asks for by now is taken before the next instruction (in mode 2, its
		// vector from the daisy chain), as MAME's Z80 sees its line at an instruction's start.
		ctcRun(io.clock);
		if (z80.iff1 && !z80.ei && ctcIrq()) {
			z80Irq(ctcAck());
			return;
		}
	}
	if (traceFile) {
		traceLine();
	}
	// RETI tells the daisy chain that the interrupt being served is done.
	bool const reti = io.second && z80.pc < romSize - 1 && rom[z80.pc] == 0xed && rom[z80.pc + 1] == 0x4d;
	z80Instruction();
	if (reti) {
		ctcReti();
	}
	model1ioInstructions++;
}

uint8_t model1ioLamps(void) {
	return io.portValue[io.second ? 3 : 5];
}

uint8_t model1ioDrive(void) {
	return io.portValue[4];
}

void model1ioEepromSave(uint8_t* data) {
	for (int i = 0; i < EE_CELLS; i++) {
		data[2 * i] = (uint8_t) io.eeprom.cell[i];
		data[2 * i + 1] = (uint8_t) (io.eeprom.cell[i] >> 8);
	}
}

void model1ioEepromLoad(const uint8_t* data) {
	for (int i = 0; i < EE_CELLS; i++) {
		io.eeprom.cell[i] = (uint16_t) (data[2 * i] | data[2 * i + 1] << 8);
	}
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
	ctcZeros();
}

void model1ioTrace(FILE* file) {
	traceFile = file;
}
