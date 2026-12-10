/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Follows MAME 0.289's dsbz80.cpp (BSD-3-Clause, copyright R. Belmont and Olivier Galibert); see
 * LICENSES/BSD-3-Clause-MAME.txt. */

// A source file of its own, because the Z80's register names (z80.inc's macros) are the V60's too.

#include "dsb.h"

#include "i8251.h"
#include "inline.h"
#include "mdl.h"
#include "model1.h"
#include "mpeg.h"
#include "resample.h"

#include "z80.h"

#include <string.h>

enum {
	UNITS_PER_CLOCK = 20,  // the Z80 at 4 MHz
	SAMPLE_UNITS = 2500,   // a sample of the board's 32 kHz stream
};

// The board's state: no pointers, so that a save state is a copy of it.
static struct {
	struct Z80 cpu;
	uint8_t ram[0x8000];
	struct I8251 uart;
	uint64_t clock;  // the Z80's clocks since power-on
	bool irq;        // the i8251's RxRDY, the Z80's interrupt line

	// MAME's registers: the stream playing (from mpStart to mpEnd, at mpPos in bits; mpState 0 stopped, 1
	// once through, 2 looping), the start and end being written (start, end), those latched while one
	// plays (lpStart, lpEnd), the volume and the panning.
	uint32_t mpStart, mpEnd, mpVol, mpPan, mpState, lpStart, lpEnd, start, end;
	int32_t mpPos, audioPos, audioAvail;
	int16_t audioBuf[MPEG_FRAME_SAMPLES * 2];  // the frame decoded last
	struct MpegAudio mpeg;

	uint64_t sampleAt;  // when the stream's next sample falls, in units
	struct Resampler out;
	unsigned outRate;
} dsb;

#define z80 (dsb.cpu)

// The ROMs, read from the set at power-on (not state).
static const uint8_t* rom;
static uint32_t romSize;
static const uint8_t* mpegRom;
static uint32_t mpegRomSize;
static bool present;

static uint64_t now(void) {
	return dsb.clock * UNITS_PER_CLOCK;
}

// ---- The stream

// One sample of the board's stream, as MAME's sound_stream_update makes each: from the frame decoded
// last, decoding the next when it runs out (and, looping, going back to the start latched, with its end),
// or silence once stopped. MAME brings the stream up to date only at its own updates, so that what the
// Z80 writes is heard from the start of the update it falls in; here each sample is made at its own time,
// the Z80's writes and reads of the stream's registers bringing it up to date first. (Panning 3, which
// the Z80 doesn't write, plays nothing; MAME moves the update's later samples up in its place.)
static void streamSample(int32_t out[2]) {
	for (;;) {
		if (dsb.audioPos < dsb.audioAvail) {
			const int16_t* s = &dsb.audioBuf[dsb.audioPos * 2];
			int32_t const vol = (int32_t) dsb.mpVol;
			switch (dsb.mpPan) {
			case 0:  // stereo
				out[0] = s[0] * vol;
				out[1] = s[1] * vol;
				break;
			case 1:  // the left channel on both
				out[0] = out[1] = s[0] * vol;
				break;
			case 2:  // the right on both
				out[0] = out[1] = s[1] * vol;
				break;
			default:
				out[0] = out[1] = 0;
				break;
			}
			dsb.audioPos++;
			return;
		}
		if (dsb.mpState == 0) {
			out[0] = out[1] = 0;
			return;
		}
		int32_t rate, channels;
		if (mpegDecode(&dsb.mpeg, mpegRom, mpegRomSize, &dsb.mpPos, (int32_t) (dsb.mpEnd * 8), dsb.audioBuf, &dsb.audioAvail,
				&rate, &channels)) {
			dsb.audioPos = 0;
		} else if (dsb.mpState == 2) {
			if (dsb.mpPos == (int32_t) (dsb.lpStart * 8)) {
				dsb.mpState = 0;  // looping on what won't decode
			}
			dsb.mpPos = (int32_t) (dsb.lpStart * 8);
			if (dsb.lpEnd) {
				dsb.mpEnd = dsb.lpEnd;
			}
		} else {
			dsb.mpState = 0;
		}
	}
}

static void soundTo(uint64_t time) {
	while (dsb.sampleAt < time) {
		int32_t s[2];
		streamSample(s);
		resamplePush(&dsb.out, s[0], s[1], (uint64_t) SAMPLE_UNITS * dsb.outRate);
		dsb.sampleAt += SAMPLE_UNITS;
	}
}

unsigned dsbAudioCount(unsigned rate) {
	if (rate != dsb.outRate) {
		memset(&dsb.out, 0, sizeof(dsb.out));
		dsb.outRate = rate;
	}
	return dsb.out.count;
}

const int32_t* dsbAudioPeek(unsigned i) {
	return resamplePeek(&dsb.out, i);
}

void dsbAudioDrop(unsigned n) {
	resampleDrop(&dsb.out, n);
}

// ---- The stream's registers (MAME's mpeg_*_w and mpeg_pos_r)

static void trigger(uint8_t data) {
	dsb.mpState = data;
	if (data == 0) {  // stop
		dsb.audioPos = dsb.audioAvail = 0;
	} else if (data == 1 || data == 2) {  // play once, or looping
		dsb.mpPos = (int32_t) (dsb.mpStart * 8);
	}
}

static uint32_t setByte(uint32_t value, int offset, uint8_t data) {
	int const shift = 8 * (2 - offset);
	return (value & ~(0xffu << shift)) | (uint32_t) data << shift;
}

// A start or end written while a stream plays is latched: when the stream ends, the next starts from
// there at once (MAME's note: so the Z80 makes its loops and its songs of several parts).
static void startWrite(int offset, uint8_t data) {
	dsb.start = setByte(dsb.start, offset, data);
	if (offset == 2) {
		if (dsb.mpState == 0) {
			dsb.mpStart = dsb.start;
		} else {
			dsb.lpStart = dsb.start;
		}
	}
}

static void endWrite(int offset, uint8_t data) {
	dsb.end = setByte(dsb.end, offset, data);
	if (offset == 2) {
		if (dsb.mpState == 0) {
			dsb.mpEnd = dsb.end;
		} else {
			dsb.lpEnd = dsb.end;
		}
	}
}

// ---- The Z80's bus: its program's ROM below 0x8000, 32 KB of RAM above; I/O ports e0-e9 (the stream)
// and f0-f1 (the i8251), on the address's low byte.

static uint8_t busRead(uint16_t a) {
	if (a < 0x8000) {
		return a < romSize ? rom[a] : 0;
	}
	return dsb.ram[a & 0x7fff];
}

static void busWrite(uint16_t a, uint8_t data) {
	if (a >= 0x8000) {
		dsb.ram[a & 0x7fff] = data;
	}
}

static uint8_t portRead(uint16_t address) {
	uint8_t const port = (uint8_t) address;
	switch (port) {
	case 0xe2:
	case 0xe3:
	case 0xe4: {
		// Where the stream has got to, in bytes, high byte first.
		soundTo(now());
		uint32_t const at = (uint32_t) dsb.mpPos >> 3;
		return (uint8_t) (at >> (8 * (0xe4 - port)));
	}
	case 0xf0:
	case 0xf1:
		return i8251Read(&dsb.uart, port & 1);
	}
	return 0;  // what isn't there reads 0, as MAME's unmapped ports do
}

static void portWrite(uint16_t address, uint8_t data) {
	uint8_t const port = (uint8_t) address;
	if (port >= 0xe0 && port <= 0xe9) {
		soundTo(now());
	}
	switch (port) {
	case 0xe0:
		trigger(data);
		break;
	case 0xe2:
	case 0xe3:
	case 0xe4:
		startWrite(port - 0xe2, data);
		break;
	case 0xe5:
	case 0xe6:
	case 0xe7:
		endWrite(port - 0xe5, data);
		break;
	case 0xe8:
		dsb.mpVol = ~data & 0x7f;  // what bit 7 does isn't known
		break;
	case 0xe9:
		dsb.mpPan = data & 3;
		break;
	case 0xf0:
	case 0xf1:
		i8251Write(&dsb.uart, port & 1, data);
		break;
	}
}

#define Z80_STEP(clocks) (dsb.clock += (clocks))
#define Z80_READ(address) busRead(address)
#define Z80_FETCH(address) busRead(address)
#define Z80_WRITE(address, data) busWrite((address), (data))
#define Z80_IN(address) portRead(address)
#define Z80_OUT(address, data) portWrite((address), (data))
#include "z80.inc"

// ---- Running

static void rxReady(int state) {
	dsb.irq = state != 0;
}

bool dsbPresent(void) {
	return present;
}

// Whole instructions, each one that starts before time (MAME's Z80 stops within one at a slice's end; the
// board's only link to the rest is its i8251, whose clock is the slice's end). Out of line: dsbRunTo comes
// at every edge of the link's clock, and without the board does nothing.
static OUT_OF_LINE void runTo(uint64_t time) {
	while (now() < time) {
		// The i8251's RxRDY is its interrupt line, seen at an instruction's start.
		if (dsb.irq && z80.iff1 && !z80.ei) {
			z80Irq(0xff);
			continue;
		}
		z80Instruction();
	}
	soundTo(time);
}

void dsbRunTo(uint64_t time) {
	if (present) {
		runTo(time);
	}
}

void dsbEdge(int level) {
	if (!present) {
		return;
	}
	i8251Rxc(&dsb.uart, level);
	i8251Txc(&dsb.uart, level);
}

void dsbRxd(int state) {
	if (present) {
		i8251WriteRxd(&dsb.uart, state);
	}
}

bool dsbPower(void) {
	const struct MdlRegionData* program = &mdlGame.region[MDL_REGION_DSBZ80_MPEGCPU];
	const struct MdlRegionData* data = &mdlGame.region[MDL_REGION_DSBZ80_MPEG];
	memset(&dsb, 0, sizeof(dsb));
	rom = program->data;
	romSize = program->data ? program->size : 0;
	mpegRom = data->data;
	mpegRomSize = data->data ? data->size : 0;
	present = (mdlGame.set->features & MDL_DSB) && romSize && mpegRomSize;
	dsb.outRate = MDL_AUDIO_RATE;
	dsb.mpVol = 0x7f;
	mpegInit(&dsb.mpeg);
	// MAME's reset order: the board's own (CTS held low), then its i8251's. Its TxD goes nowhere.
	i8251Lines[2] = (struct I8251Lines) {NULL, rxReady, NULL};
	i8251Power(&dsb.uart, 2);
	i8251WriteCts(&dsb.uart, 0);
	i8251Reset(&dsb.uart);
	z80Power(MOSFET_NMOS);
	return present;
}

size_t dsbStateSize(void) {
	return sizeof(dsb);
}

void dsbStateSave(void* data) {
	z80PackFlags();
	memcpy(data, &dsb, sizeof(dsb));
}

void dsbStateLoad(const void* data) {
	memcpy(&dsb, data, sizeof(dsb));
	z80UnpackFlags();
	z80Loaded();
}
