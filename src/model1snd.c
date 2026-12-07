/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * The memory map and wiring follow MAME 0.289's segam1audio.cpp (BSD-3-Clause, copyright R. Belmont); see
 * LICENSES/BSD-3-Clause-MAME.txt. */

#include "model1snd.h"

#include "i8251.h"
#include "mdl.h"
#include "model1.h"
#include "multipcm.h"

#include "m68k.h"
#include "opn.h"

#include <string.h>

// The board's clocks: the 68000 and the MultiPCMs at 20 MHz / 2, the YM3438 at 16 MHz / 2. A MultiPCM
// makes a sample every 224 of its clocks, the YM3438 every 144 of its own; in the main board's 80 MHz units:
enum {
	PCM_CLOCK = 10000000,
	PCM_PERIOD = MULTIPCM_DIVIDER * M1SND_UNITS_PER_CLOCK,  // 1792
	YM_PERIOD = 144 * 10,                                   // 1440
	OUT_FIFO = 4096,
};

// A stream of samples at one rate, resampled to the output's by averaging over each output sample's time.
// Lengths are in units times the output's rate, so that both periods are whole numbers.
struct Resampler {
	int64_t acc[2];
	uint64_t filled;                // of the output sample being made
	int32_t out[OUT_FIFO][2];       // those made, not yet taken
	uint32_t head, count;
};

// The board's state: no pointers, so that a save state is a copy of it.
static struct {
	struct M68000 cpu;
	uint16_t ram[0x8000];  // 0xf00000: 64 KB as MAME maps it (the board has 16 KB)
	struct I8251 uart;
	struct MultiPcm pcm[2];
	uint8_t pcmBank[2];
	struct Opn ym;
	uint64_t clock;  // the 68000's clocks since power-on
	bool irq2;       // the T82C51's RxRDY, the 68000's level 2
	uint64_t pcmAt, ymAt;  // when each chip's next sample falls, in units
	uint64_t ymBusyUntil;  // the YM3438 reads busy until then, after a byte of data
	struct Resampler pcmOut, ymOut;
	unsigned outRate;
} snd;

#define m68k (snd.cpu)

// The ROMs, read from the set at power-on (not state).
static const uint8_t* rom;
static uint32_t romSize;
static const uint8_t* pcmRom[2];
static uint32_t pcmRomSize[2];
static bool running;
static FILE* traceFile;
uint64_t model1sndInstructions;

// ---- The sound chips

#define OPN_NAME(x) sndYm##x
#define OPN_YM3438 1
#include "opn.inc"

static struct MultiPcmRom pcmView(int i) {
	struct MultiPcmRom r = {pcmRom[i], pcmRomSize[i] < 0x100000 ? pcmRomSize[i] : 0x100000, NULL, 0};
	uint32_t const bank = (uint32_t) snd.pcmBank[i] * 0x100000;
	if (pcmRom[i] && bank < pcmRomSize[i]) {
		r.high = pcmRom[i] + bank;
		r.highSize = pcmRomSize[i] - bank;
	}
	return r;
}

static void resamplePush(struct Resampler* r, int32_t left, int32_t right, uint64_t length) {
	uint64_t const bin = M1_UNIT_HZ;
	while (length) {
		uint64_t const take = length < bin - r->filled ? length : bin - r->filled;
		r->acc[0] += (int64_t) left * (int64_t) take;
		r->acc[1] += (int64_t) right * (int64_t) take;
		r->filled += take;
		length -= take;
		if (r->filled == bin) {
			if (r->count < OUT_FIFO) {
				int32_t* o = r->out[(r->head + r->count) % OUT_FIFO];
				o[0] = (int32_t) (r->acc[0] / (int64_t) bin);
				o[1] = (int32_t) (r->acc[1] / (int64_t) bin);
				r->count++;
			}
			r->acc[0] = r->acc[1] = 0;
			r->filled = 0;
		}
	}
}

// The chips' samples up to time (those that start before it), as MAME's streams are brought up to date
// before a chip is written.
static void soundTo(uint64_t time) {
	while (snd.pcmAt < time) {
		int32_t a[2], b[2];
		struct MultiPcmRom const r0 = pcmView(0), r1 = pcmView(1);
		multiPcmSample(&snd.pcm[0], &r0, a);
		multiPcmSample(&snd.pcm[1], &r1, b);
		resamplePush(&snd.pcmOut, a[0] + b[0], a[1] + b[1], (uint64_t) PCM_PERIOD * snd.outRate);
		snd.pcmAt += PCM_PERIOD;
	}
	while (snd.ymAt < time) {
		int16_t y[2];
		sndYmClock(&snd.ym, y);
		resamplePush(&snd.ymOut, y[0], y[1], (uint64_t) YM_PERIOD * snd.outRate);
		snd.ymAt += YM_PERIOD;
	}
}

unsigned model1sndAudio(int16_t* out, unsigned max, unsigned rate) {
	if (!running) {
		return 0;
	}
	if (rate != snd.outRate) {
		memset(&snd.pcmOut, 0, sizeof(snd.pcmOut));
		memset(&snd.ymOut, 0, sizeof(snd.ymOut));
		snd.outRate = rate;
	}
	soundTo(model1sndTime());
	unsigned n = snd.pcmOut.count < snd.ymOut.count ? snd.pcmOut.count : snd.ymOut.count;
	if (n > max) {
		n = max;
	}
	for (unsigned i = 0; i < n; i++) {
		const int32_t* p = snd.pcmOut.out[(snd.pcmOut.head + i) % OUT_FIFO];
		const int32_t* y = snd.ymOut.out[(snd.ymOut.head + i) % OUT_FIFO];
		for (int c = 0; c < 2; c++) {
			// MAME's mix: the YM3438 at 0.30, each MultiPCM at 0.5.
			int32_t const v = y[c] * 3 / 10 + p[c] / 2;
			out[i * 2 + c] = (int16_t) (v < -32768 ? -32768 : v > 32767 ? 32767 : v);
		}
	}
	snd.pcmOut.head = (snd.pcmOut.head + n) % OUT_FIFO;
	snd.pcmOut.count -= n;
	snd.ymOut.head = (snd.ymOut.head + n) % OUT_FIFO;
	snd.ymOut.count -= n;
	return n;
}

// ---- The serial link

static void uartTxd(int state) {
	model1Rxd(state);
}

static void uartRxReady(int state) {
	snd.irq2 = state != 0;
}

void model1sndEdge(int level) {
	if (!running) {
		return;
	}
	i8251WriteTxc(&snd.uart, level);
	i8251WriteRxc(&snd.uart, level);
}

void model1sndRxd(int state) {
	i8251WriteRxd(&snd.uart, state);
}

// An access falls at the start of the 68000's bus cycle (the macros below have counted its 4 clocks
// already). Before one to its serial chip, the main board catches up: the link as it stands then.
enum { ACCESS_LEAD = 4 };

static uint64_t accessTime(void) {
	return (snd.clock - ACCESS_LEAD) * M1SND_UNITS_PER_CLOCK;
}

static void uartSync(void) {
	model1SyncEvents(accessTime());
}

// The YM3438 is busy for 32 of its samples' 6 steps of clocks after taking a byte of data (MAME's ymfm:
// 192 clocks at 8 MHz, 1920 units), and reads so in bit 7 of its status.
enum { YM_BUSY = 32 * 6 * 10 };

// ---- The 68000's bus (the chips are on D0-D7, at odd addresses)

// The program's region is in the 68000's own byte order.
static inline uint16_t romWord(uint32_t a) {
	return a + 1 < romSize ? (uint16_t) (rom[a] << 8 | rom[a + 1]) : 0;
}

static uint16_t busRead(unsigned upper, unsigned lower, uint32_t a) {
	(void) upper;
	if (a < 0x40000) {
		return romWord(a);
	}
	if (a >= 0x80000 && a < 0xa0000) {
		return romWord(a - 0x80000 + 0x20000);  // the upper ROM socket again
	}
	if (a >= 0xf00000 && a < 0xf10000) {
		return snd.ram[(a >> 1) & 0x7fff];
	}
	if (!lower) {
		return 0;
	}
	switch (a >> 16) {
	case 0xc2:
		if (a < 0xc20004) {
			uartSync();
			return i8251Read(&snd.uart, (a >> 1) & 1);
		}
		break;
	case 0xd0:
		if (a < 0xd00008 && !((a >> 1) & 3)) {
			soundTo(snd.clock * M1SND_UNITS_PER_CLOCK);
			return (uint16_t) (sndYmReadStatus(&snd.ym) | (accessTime() < snd.ymBusyUntil ? 0x80 : 0));
		}
		break;
	}
	return 0;  // the MultiPCMs read 0, as does what isn't there
}

static void busWrite(unsigned upper, unsigned lower, uint32_t a, uint16_t data) {
	if (a >= 0xf00000 && a < 0xf10000) {
		uint16_t* w = &snd.ram[(a >> 1) & 0x7fff];
		*w = upper && lower ? data : upper ? (uint16_t) ((*w & 0x00ff) | (data & 0xff00)) : (uint16_t) ((*w & 0xff00) | (data & 0x00ff));
		return;
	}
	uint64_t const now = snd.clock * M1SND_UNITS_PER_CLOCK;
	uint8_t const byte = (uint8_t) data;
	switch (a >> 16) {
	case 0xc2:
		if (lower && a < 0xc20004) {
			uartSync();
			i8251Write(&snd.uart, (a >> 1) & 1, byte);
		}
		break;
	case 0xc4:
	case 0xc6:
		if (lower && (a & 0xffff) < 8) {
			int const i = (a >> 17) & 1;
			struct MultiPcmRom const r = pcmView(i);
			soundTo(now);
			multiPcmWrite(&snd.pcm[i], &r, (a >> 1) & 3, byte);
		}
		break;
	case 0xc5:
	case 0xc7:
		if ((a & 0xffff) < 2) {
			// A word register: a byte written to its even address has its low bits clear.
			soundTo(now);
			snd.pcmBank[(a >> 17) & 1] = (uint8_t) ((lower ? data : 0) & 3);
		}
		break;
	case 0xd0:
		if (lower && a < 0xd00008) {
			soundTo(now);
			sndYmWrite(&snd.ym, (a >> 1) & 3, byte);
			if ((a >> 1) & 1) {
				snd.ymBusyUntil = accessTime() + YM_BUSY;
			}
		}
		break;
	}
}

// ---- The 68000

#define M68K_SPLIT
#define M68K_IDLE(clocks) (snd.clock += (clocks))
#define M68K_WAIT(clocks) (snd.clock += (clocks))
#define M68K_READ(upper, lower, address, data) busRead((upper), (lower), (address))
#define M68K_WRITE(upper, lower, address, data) busWrite((upper), (lower), (address), (data))
#define M68K_LOCKABLE true
// An autovectored interrupt's acknowledge cycle: 44 clocks for the interrupt in all, the User's Manual's.
#define M68K_IACK(level) (snd.clock += 4)
#include "m68k.inc"

static void traceLine(void) {
	fprintf(traceFile, "S %06X %04X", (m68k.r.pc - 4) & 0xffffff, m_readSR());
	for (int r = 0; r < 8; r++) {
		fprintf(traceFile, " %08X", m68k.r.d[r]);
	}
	for (int r = 0; r < 8; r++) {
		fprintf(traceFile, " %08X", m68k.r.a[r]);
	}
	fprintf(traceFile, " %llu\n", (unsigned long long) snd.clock);
}

void model1sndTrace(FILE* file) {
	traceFile = file;
}

bool model1sndRunning(void) {
	return running;
}

uint64_t model1sndTime(void) {
	return snd.clock * M1SND_UNITS_PER_CLOCK;
}

void model1sndStep(void) {
	model1SyncEvents(model1sndTime());
	if (snd.irq2 && 2 > m68k.r.i) {
		m68kInterrupt(Vector_Level2, 2);
		return;
	}
	if (traceFile) {
		traceLine();
	}
	m68kInstruction();
	model1sndInstructions++;
}

// ---- Power

// The reset's own clocks before its two prefetches: the 68000 reads its stack pointer and program counter
// (34 clocks to the first instruction in all, as MAME's has it).
enum { RESET_CLOCKS = 26 };

bool model1sndPower(void) {
	const struct MdlRegionData* program = &mdlGame.region[MDL_REGION_M1AUDIO_SNDCPU];
	const struct MdlRegionData* p1 = &mdlGame.region[MDL_REGION_M1AUDIO_PCM1];
	const struct MdlRegionData* p2 = &mdlGame.region[MDL_REGION_M1AUDIO_PCM2];
	rom = program->data;
	romSize = program->data ? program->size : 0;
	pcmRom[0] = p1->data;
	pcmRomSize[0] = p1->data ? p1->size : 0;
	pcmRom[1] = p2->data;
	pcmRomSize[1] = p2->data ? p2->size : 0;
	model1sndInstructions = 0;
	memset(&snd, 0, sizeof(snd));
	snd.outRate = MDL_AUDIO_RATE;
	multiPcmInit(PCM_CLOCK);
	for (int i = 0; i < 2; i++) {
		multiPcmPower(&snd.pcm[i]);
		multiPcmReset(&snd.pcm[i]);
	}
	sndYmPower(&snd.ym);
	// MAME's reset order: the board's own (CTS held low), then its uart's.
	i8251Lines[1] = (struct I8251Lines) {uartTxd, uartRxReady, NULL};
	i8251Power(&snd.uart, 1);
	i8251WriteCts(&snd.uart, 0);
	i8251Reset(&snd.uart);
	running = rom && romSize >= 8;
	if (running) {
		m68kPower();
		m68k.r.a[7] = (uint32_t) romWord(0) << 16 | romWord(2);
		m68k.r.pc = (uint32_t) romWord(4) << 16 | romWord(6);
		snd.clock += RESET_CLOCKS;
		m_prefetch();
		m_prefetch();
	}
	return running;
}

size_t model1sndStateSize(void) {
	return sizeof(snd);
}

void model1sndStateSave(void* data) {
	memcpy(data, &snd, sizeof(snd));
}

void model1sndStateLoad(const void* data) {
	memcpy(&snd, data, sizeof(snd));
}
