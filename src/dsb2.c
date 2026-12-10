/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Follows MAME 0.289's dsb2.cpp (BSD-3-Clause); see LICENSES/BSD-3-Clause-MAME.txt. */

#include "dsb2.h"

#include "i8251.h"
#include "mdl.h"
#include "model1.h"
#include "mpeg.h"
#include "resample.h"

#include "m68k.h"

#include <string.h>

enum {
	UNITS_PER_CLOCK = 10,  // the 68000 at 8 MHz (MAME's guess)
	SAMPLE_UNITS = 2500,   // a sample of the board's 32 kHz stream
	TIMER_UNITS = 80000,   // its 1 kHz interrupt
	UART_UNIT = 3,         // its i8251's lines are i8251Lines[3]
};

// What the 68000 last wrote to the stream's FIFO: a command's first byte, then its address's bytes.
enum { CMD_IDLE, CMD_START_HI, CMD_START_MD, CMD_START_LO, CMD_END_HI, CMD_END_MD, CMD_END_LO };

// The board's state: no pointers, so that a save state is a copy of it.
static struct {
	struct M68000 cpu;
	uint8_t ram[0x20000];
	struct I8251 uart;
	uint64_t clock;     // the 68000's clocks since power-on
	uint64_t timerAt;   // when the 1 kHz interrupt next comes, in units
	bool rxIrq;         // the i8251's RxRDY, the 68000's level 1
	bool timerIrq;      // the 1 kHz interrupt, level 2, held until the 68000 takes it

	// MAME's registers: the stream playing (from mpStart to mpEnd, at mpPos in bits), the start and end being
	// written, the command being written, the ROM's bank (its address line 24, for more than 16 MB of it).
	uint32_t mpStart, mpEnd, start, end;
	uint8_t command, romBank, playing;
	int32_t mpPos, audioPos, audioAvail;
	int16_t audioBuf[MPEG_FRAME_SAMPLES * 2];  // the frame decoded last
	struct MpegAudio mpeg;

	uint64_t sampleAt;  // when the stream's next sample falls, in units
	struct Resampler out;
	unsigned outRate;
} dsb2;

#define m68k (dsb2.cpu)

// The ROMs, read from the set at power-on (not state).
static const uint8_t* rom;
static uint32_t romSize;
static const uint8_t* mpegRom;
static uint32_t mpegRomSize;
static bool present;

static uint64_t now(void) {
	return dsb2.clock * UNITS_PER_CLOCK;
}

// ---- The stream

// One sample of the board's stream, as MAME's sound_stream_update makes each: from the frame decoded last,
// decoding the next when it runs out, or silence once stopped. The volume is MAME's, which nothing writes
// (0x7f), and so is the panning (stereo).
static void streamSample(int32_t out[2]) {
	for (;;) {
		if (dsb2.audioPos < dsb2.audioAvail) {
			const int16_t* s = &dsb2.audioBuf[dsb2.audioPos * 2];
			out[0] = s[0] * 0x7f;
			out[1] = s[1] * 0x7f;
			dsb2.audioPos++;
			return;
		}
		if (!dsb2.playing) {
			out[0] = out[1] = 0;
			return;
		}
		int32_t rate, channels;
		if (mpegDecode(&dsb2.mpeg, mpegRom, mpegRomSize, &dsb2.mpPos, (int32_t) (dsb2.mpEnd * 8), dsb2.audioBuf,
				&dsb2.audioAvail, &rate, &channels)) {
			dsb2.audioPos = 0;
		} else {
			dsb2.playing = 0;
		}
	}
}

static void soundTo(uint64_t time) {
	while (dsb2.sampleAt < time) {
		int32_t s[2];
		streamSample(s);
		resamplePush(&dsb2.out, s[0], s[1], (uint64_t) SAMPLE_UNITS * dsb2.outRate);
		dsb2.sampleAt += SAMPLE_UNITS;
	}
}

unsigned dsb2AudioCount(unsigned rate) {
	if (rate != dsb2.outRate) {
		memset(&dsb2.out, 0, sizeof(dsb2.out));
		dsb2.outRate = rate;
	}
	return dsb2.out.count;
}

const int32_t* dsb2AudioPeek(unsigned i) {
	return resamplePeek(&dsb2.out, i);
}

void dsb2AudioDrop(unsigned n) {
	resampleDrop(&dsb2.out, n);
}

// ---- The stream's FIFO (MAME's fifo_w): 0x14 or 0x15 then the start's three bytes, high first; 0x24 or
// 0x25 then the end's; 0x74 or 0x75 plays from the start to the end, 0x84 or 0x85 stops. (The low bit is
// which of the firmware's players it is; MAME has one.)

static void play(void) {
	// The bank goes on top of the 24 bits the FIFO carries, where the ROM has more than 16 MB. A window
	// outside the ROM, or empty, isn't played (MAME's guard).
	uint32_t start = dsb2.mpStart & 0xffffff;
	uint32_t end = dsb2.mpEnd & 0xffffff;
	if (mpegRomSize > 0x1000000 && dsb2.romBank) {
		start |= 0x1000000;
		end |= 0x1000000;
	}
	if (start >= mpegRomSize || end > mpegRomSize || end <= start) {
		dsb2.playing = 0;
		dsb2.audioPos = dsb2.audioAvail = 0;
		return;
	}
	dsb2.mpStart = start;
	dsb2.mpEnd = end;
	dsb2.mpPos = (int32_t) (start * 8);
	dsb2.playing = 1;
}

static void fifoWrite(uint8_t data) {
	soundTo(now());
	switch (dsb2.command) {
	case CMD_START_HI:
	case CMD_START_MD:
	case CMD_START_LO: {
		int const shift = 8 * (CMD_START_LO - dsb2.command);
		dsb2.start = (dsb2.start & ~(0xffu << shift)) | (uint32_t) data << shift;
		if (dsb2.command == CMD_START_LO) {
			dsb2.mpStart = dsb2.start;
			dsb2.command = CMD_IDLE;
		} else {
			dsb2.command++;
		}
		return;
	}
	case CMD_END_HI:
	case CMD_END_MD:
	case CMD_END_LO: {
		int const shift = 8 * (CMD_END_LO - dsb2.command);
		dsb2.end = (dsb2.end & ~(0xffu << shift)) | (uint32_t) data << shift;
		if (dsb2.command == CMD_END_LO) {
			dsb2.mpEnd = dsb2.end;
			dsb2.command = CMD_IDLE;
		} else {
			dsb2.command++;
		}
		return;
	}
	}
	switch (data & 0xfe) {
	case 0x14:
		dsb2.command = CMD_START_HI;
		break;
	case 0x24:
		dsb2.command = CMD_END_HI;
		break;
	case 0x74:
		play();
		break;
	case 0x84:
		dsb2.playing = 0;
		dsb2.audioPos = dsb2.audioAvail = 0;
		break;
	}
}

// ---- The 68000's bus (MAME's dsb2_map): its program's ROM below 0x20000, the i8251 at 0xc00000 (on the
// low bytes), a latch at 0xd00001 (bit 3, inverted, the MPEG ROM's bank), the stream's FIFO at 0xe00003,
// its status at 0xe80001 (always ready), 128 KB of RAM at 0xf00000. What isn't there reads 0.

static uint16_t busRead(unsigned upper, unsigned lower, uint32_t a) {
	(void) upper;
	a &= 0xfffffe;
	if (a < 0x20000) {
		return a + 1 < romSize ? (uint16_t) (rom[a] << 8 | rom[a + 1]) : 0;
	}
	if (a >= 0xf00000 && a < 0xf20000) {
		uint32_t const o = a - 0xf00000;
		return (uint16_t) (dsb2.ram[o] << 8 | dsb2.ram[o + 1]);
	}
	if (a == 0xc00000 || a == 0xc00002) {
		return lower ? i8251Read(&dsb2.uart, (a >> 1) & 1) : 0;
	}
	if (a == 0xe80000) {
		return 0x01;
	}
	return 0;
}

static void busWrite(unsigned upper, unsigned lower, uint32_t a, uint16_t data) {
	a &= 0xfffffe;
	if (a >= 0xf00000 && a < 0xf20000) {
		uint32_t const o = a - 0xf00000;
		if (upper) {
			dsb2.ram[o] = (uint8_t) (data >> 8);
		}
		if (lower) {
			dsb2.ram[o + 1] = (uint8_t) data;
		}
		return;
	}
	if (!lower) {
		return;  // the rest are on the low bytes
	}
	switch (a) {
	case 0xc00000:
	case 0xc00002:
		i8251Write(&dsb2.uart, (a >> 1) & 1, (uint8_t) data);
		break;
	case 0xd00000:
		dsb2.romBank = (uint8_t) (~data >> 3 & 1);
		break;
	case 0xe00002:
		fifoWrite((uint8_t) data);
		break;
	}
}

// ---- The 68000

#define M68K_IDLE(clocks) (dsb2.clock += (clocks))
#define M68K_WAIT(clocks) (dsb2.clock += (clocks))
#define M68K_READ(upper, lower, address, data) busRead((upper), (lower), (address))
#define M68K_WRITE(upper, lower, address, data) busWrite((upper), (lower), (address), (data))
#define M68K_LOCKABLE true
// Autovectored; taking the 1 kHz interrupt lets go of it (MAME's HOLD_LINE).
#define M68K_IACK(level) (dsb2.clock += 4, (level) == 2 ? (void) (dsb2.timerIrq = false) : (void) 0)
#include "m68k.inc"

// ---- Running

static void rxReady(int state) {
	dsb2.rxIrq = state != 0;
}

bool dsb2Present(void) {
	return present;
}

// Whole instructions, each one that starts before time.
static void runTo(uint64_t time) {
	while (now() < time) {
		if (dsb2.timerAt <= now()) {
			dsb2.timerIrq = true;
			dsb2.timerAt += TIMER_UNITS;
		}
		unsigned const level = dsb2.timerIrq ? 2 : dsb2.rxIrq ? 1 : 0;
		if (level > m68k.r.i) {
			m68kInterrupt(Vector_Level1 - 1 + level, level);
			continue;
		}
		m68kInstruction();
	}
	soundTo(time);
}

void dsb2RunTo(uint64_t time) {
	if (present) {
		runTo(time);
	}
}

void dsb2Edge(int level) {
	if (present) {
		i8251Rxc(&dsb2.uart, level);
		i8251Txc(&dsb2.uart, level);
	}
}

void dsb2Rxd(int state) {
	if (present) {
		i8251WriteRxd(&dsb2.uart, state);
	}
}

bool dsb2Power(void) {
	const struct MdlRegionData* program = &mdlGame.region[MDL_REGION_DSB2_MPEGCPU];
	const struct MdlRegionData* data = &mdlGame.region[MDL_REGION_DSB2_MPEG];
	memset(&dsb2, 0, sizeof(dsb2));
	rom = program->data;
	romSize = program->data ? program->size : 0;
	mpegRom = data->data;
	mpegRomSize = data->data ? data->size : 0;
	present = (mdlGame.set->features & MDL_DSB2) && romSize >= 8 && mpegRomSize;
	dsb2.outRate = MDL_AUDIO_RATE;
	dsb2.timerAt = TIMER_UNITS;
	mpegInit(&dsb2.mpeg);
	// The board's reset (CTS held low), then its i8251's. Its TxD goes nowhere on Model 2.
	i8251Lines[UART_UNIT] = (struct I8251Lines) {NULL, rxReady, NULL};
	i8251Power(&dsb2.uart, UART_UNIT);
	i8251WriteCts(&dsb2.uart, 0);
	i8251Reset(&dsb2.uart);
	if (present) {
		m68kPower();
		m68k.r.a[7] = (uint32_t) (busRead(1, 1, 0) << 16 | busRead(1, 1, 2));
		m68k.r.pc = (uint32_t) (busRead(1, 1, 4) << 16 | busRead(1, 1, 6));
		m_prefetch();
		m_prefetch();
	}
	return present;
}

size_t dsb2StateSize(void) {
	return sizeof(dsb2);
}

void dsb2StateSave(void* data) {
	memcpy(data, &dsb2, sizeof(dsb2));
}

void dsb2StateLoad(const void* data) {
	memcpy(&dsb2, data, sizeof(dsb2));
	m68kLoaded();
}
