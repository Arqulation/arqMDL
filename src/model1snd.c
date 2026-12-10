/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * The memory map and wiring follow MAME 0.289's segam1audio.cpp (BSD-3-Clause, copyright R. Belmont); see
 * LICENSES/BSD-3-Clause-MAME.txt. */

#include "model1snd.h"

#include "dsb.h"
#include "i8251.h"
#include "mdl.h"
#include "mdlthread.h"
#include "model1.h"
#include "multipcm.h"
#include "resample.h"

#include "m68k.h"
#include "opn.h"

#include <string.h>

// The board's clocks: the 68000 and the MultiPCMs at 20 MHz / 2, the YM3438 at 16 MHz / 2. A MultiPCM
// makes a sample every 224 of its clocks, the YM3438 every 144 of its own; in the main board's 80 MHz units:
enum {
	PCM_CLOCK = 10000000,
	PCM_PERIOD = MULTIPCM_DIVIDER * M1SND_UNITS_PER_CLOCK,  // 1792
	YM_PERIOD = 144 * 10,                                   // 1440
};

// The board's state: no pointers, so that a save state is a copy of it.
static struct {
	struct M68000 cpu;
	uint16_t ram[0x8000];  // 0xf00000: 64 KB as MAME maps it (the board has 16 KB)
	struct I8251 uart;
	struct MultiPcm pcm[2];  // chips's (below), as the state was saved, as are pcmBank to ymOut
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

// The sound chips' side of the board, which the thread making their samples has to itself (below): apart
// from the rest, in cache lines of its own, as the 68000's side writes its own on every instruction. The
// state has a copy of it (snd.pcm and the rest), made as a state is saved.
static struct {
	_Alignas(64) struct MultiPcm pcm[2];
	uint8_t pcmBank[2];
	uint64_t pcmAt, ymAt;
	struct Opn ym;
	struct Resampler pcmOut, ymOut;
} chips;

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
	uint32_t const bank = (uint32_t) chips.pcmBank[i] * 0x100000;
	if (pcmRom[i] && bank < pcmRomSize[i]) {
		r.high = pcmRom[i] + bank;
		r.highSize = pcmRomSize[i] - bank;
	}
	return r;
}

// A chip's samples up to time (those that start before it), as MAME's streams are brought up to date
// before a chip is written. A chip's samples don't depend on how many are made at once, only on what was
// written to it before each: the MultiPCMs' and the YM3438's are made apart.
static void pcmTo(uint64_t time) {
	uint64_t const length = (uint64_t) PCM_PERIOD * snd.outRate;
	struct MultiPcmRom const r0 = pcmView(0), r1 = pcmView(1);
	while (chips.pcmAt < time) {
		int32_t a[2], b[2];
		multiPcmSample(&chips.pcm[0], &r0, a);
		multiPcmSample(&chips.pcm[1], &r1, b);
		resamplePush(&chips.pcmOut, a[0] + b[0], a[1] + b[1], length);
		chips.pcmAt += PCM_PERIOD;
	}
}

static void ymTo(uint64_t time) {
	uint64_t const length = (uint64_t) YM_PERIOD * snd.outRate;
	while (chips.ymAt < time) {
		int16_t y[2];
		sndYmClock(&chips.ym, y);
		resamplePush(&chips.ymOut, y[0], y[1], length);
		chips.ymAt += YM_PERIOD;
	}
}

// ---- The chips on a thread of their own

// The 68000 writes the chips and reads back only the YM3438's status (the MultiPCMs read 0), so their
// samples can be made on another core, later than the 68000 writes: each write is logged with its time,
// and the thread, handed the log and a time the 68000 has got to, makes a chip's samples up to each
// write's time and makes the write, in order, then makes them all up to that time. The samples are the
// same as made here as each write is made. While the thread runs a batch, chips is its own. The status
// the 68000 reads, the timers' flags, comes from this side's own copy of the YM3438 (ymTimers), which is
// written as the chip is and whose timers alone run.
struct SoundWrite {
	uint64_t time;
	uint8_t chip;  // MultiPCM 0 or 1, or CHIP_YM
	uint8_t reg;   // the chip's offset (0 to 3), or PCM_BANK
	uint8_t data;
};
enum {
	CHIP_YM = 2,
	PCM_BANK = 4,
	SOUND_LOG = 4096,  // writes in a log: a full one is handed over at once
	// How often the 68000 hands the thread the log, in its clocks: a tenth of a field, so that the
	// thread's wake-up is small beside what it makes.
	SOUND_POST_CLOCKS = 16384,
};
static struct SoundWrite soundLog[2][SOUND_LOG];  // the one being filled and the one handed over
static unsigned logSide, logCount;
static struct {
	const struct SoundWrite* writes;
	unsigned count;
	uint64_t to;
} batch;
static bool threaded;
static uint64_t postClock = UINT64_MAX;  // when the 68000 next hands the log over
static struct Opn ymTimers;
static uint64_t ymTimersAt;  // when its timers next step, in units

static void soundApply(const struct SoundWrite* w) {
	if (w->chip == CHIP_YM) {
		ymTo(w->time);
		sndYmWrite(&chips.ym, w->reg, w->data);
		return;
	}
	pcmTo(w->time);
	if (w->reg == PCM_BANK) {
		chips.pcmBank[w->chip] = w->data;
	} else {
		struct MultiPcmRom const r = pcmView(w->chip);
		multiPcmWrite(&chips.pcm[w->chip], &r, w->reg, w->data);
	}
}

static void soundJob(void) {
	for (unsigned i = 0; i < batch.count; i++) {
		soundApply(&batch.writes[i]);
	}
	pcmTo(batch.to);
	ymTo(batch.to);
}

// Hands the thread the log, to run to time (no write is logged before it), once it's done with the last.
static void soundPost(uint64_t time) {
	mdlThreadWait(MDL_THREAD_SOUND);
	batch.writes = soundLog[logSide];
	batch.count = logCount;
	batch.to = time;
	logSide ^= 1;
	logCount = 0;
	mdlThreadRun(MDL_THREAD_SOUND, soundJob);
}

// Everything written made, and the samples up to time: then chips is this thread's.
static void soundSettle(uint64_t time) {
	if (threaded) {
		soundPost(time);
		mdlThreadWait(MDL_THREAD_SOUND);
	} else {
		pcmTo(time);
		ymTo(time);
	}
}

static void soundWrite(uint64_t time, int chip, int reg, uint8_t data) {
	struct SoundWrite const w = {time, (uint8_t) chip, (uint8_t) reg, data};
	if (!threaded) {
		soundApply(&w);
		return;
	}
	if (logCount == SOUND_LOG) {
		soundPost(time);
	}
	soundLog[logSide][logCount++] = w;
}

// The 68000's turn to hand the log over: when the thread is done with the last (else a little later).
static void soundTick(void) {
	if (mdlThreadIdle(MDL_THREAD_SOUND)) {
		soundPost(model1sndTime());
		postClock = snd.clock + SOUND_POST_CLOCKS;
	} else {
		postClock = snd.clock + SOUND_POST_CLOCKS / 8;
	}
}

// ymTimers's timers up to time, a step a sample, as sndYmClockWide steps the chip's.
static void ymTimersTo(uint64_t time) {
	struct Opn* const y = &ymTimers;
	while (ymTimersAt < time) {
		y->timerA.counter = (y->timerA.counter + 1) & 0x3ff;
		if (!y->timerA.counter) {
			y->timerA.line |= y->timerA.irq & y->timerA.enableLatch;
		}
		if (y->timerA.enableLatch < y->timerA.enable || !y->timerA.counter) {
			y->timerA.counter = y->timerA.period;
		}
		y->timerA.enableLatch = y->timerA.enable;
		y->timerB.divider = (y->timerB.divider + 1) & 15;
		if (!y->timerB.divider && !++y->timerB.counter) {
			y->timerB.line |= y->timerB.irq & y->timerB.enableLatch;
		}
		if (y->timerB.enableLatch < y->timerB.enable || (!y->timerB.counter && !y->timerB.divider)) {
			y->timerB.counter = y->timerB.period;
		}
		y->timerB.enableLatch = y->timerB.enable;
		ymTimersAt += YM_PERIOD;
	}
}

// ymTimers as the chip stands (with the thread idle, or not running).
static void ymTimersFromChips(void) {
	ymTimers = chips.ym;
	ymTimersAt = chips.ymAt;
}

// The YM3438's status at time, as the 68000 reads it (but for busy, bit 7), and a write to it.
static uint8_t ymStatus(uint64_t time) {
	if (threaded) {
		ymTimersTo(time);
		return sndYmReadStatus(&ymTimers);
	}
	ymTo(time);
	return sndYmReadStatus(&chips.ym);
}

static void ymWrite(uint64_t time, int reg, uint8_t data) {
	if (threaded) {
		ymTimersTo(time);
		sndYmWrite(&ymTimers, reg, data);
	}
	soundWrite(time, CHIP_YM, reg, data);
}

void model1sndThread(bool on) {
	if (on == threaded) {
		return;
	}
	if (on) {
		threaded = mdlThreadStart(MDL_THREAD_SOUND);
		ymTimersFromChips();
		postClock = threaded ? snd.clock + SOUND_POST_CLOCKS : UINT64_MAX;
		return;
	}
	soundSettle(model1sndTime());
	mdlThreadStop(MDL_THREAD_SOUND);
	threaded = false;
	postClock = UINT64_MAX;
}

unsigned model1sndAudio(int16_t* out, unsigned max, unsigned rate) {
	if (!running) {
		return 0;
	}
	if (rate != snd.outRate) {
		mdlThreadWait(MDL_THREAD_SOUND);
		memset(&chips.pcmOut, 0, sizeof(chips.pcmOut));
		memset(&chips.ymOut, 0, sizeof(chips.ymOut));
		snd.outRate = rate;
	}
	soundSettle(model1sndTime());
	unsigned n = chips.pcmOut.count < chips.ymOut.count ? chips.pcmOut.count : chips.ymOut.count;
	bool const dsb = dsbPresent();
	if (dsb) {
		unsigned const d = dsbAudioCount(rate);
		n = d < n ? d : n;
	}
	if (n > max) {
		n = max;
	}
	for (unsigned i = 0; i < n; i++) {
		const int32_t* p = resamplePeek(&chips.pcmOut, i);
		const int32_t* y = resamplePeek(&chips.ymOut, i);
		const int32_t* d = dsb ? dsbAudioPeek(i) : NULL;
		for (int c = 0; c < 2; c++) {
			// MAME's mix: the YM3438 at 0.30, each MultiPCM at 0.5, the digital sound board's speaker at 1.
			int32_t const v = y[c] * 3 / 10 + p[c] / 2 + (d ? d[c] / DSB_OUT_SCALE : 0);
			out[i * 2 + c] = (int16_t) (v < -32768 ? -32768 : v > 32767 ? 32767 : v);
		}
	}
	resampleDrop(&chips.pcmOut, n);
	resampleDrop(&chips.ymOut, n);
	if (dsb) {
		dsbAudioDrop(n);
	}
	return n;
}

// ---- The serial link

// The board's TxD goes to the main board and, where there is one, to the digital sound board, which
// listens in (MAME's order).
static void uartTxd(int state) {
	model1Rxd(state);
	dsbRxd(state);
}

static void uartRxReady(int state) {
	snd.irq2 = state != 0;
}

void model1sndEdge(int level) {
	if (!running) {
		return;
	}
	i8251Txc(&snd.uart, level);
	i8251Rxc(&snd.uart, level);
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

// Below it, a word of the program is the ROM's (busRead's first case, inside the ROM): set with the ROM.
static uint32_t fetchLimit;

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
			return (uint16_t) (ymStatus(snd.clock * M1SND_UNITS_PER_CLOCK) | (accessTime() < snd.ymBusyUntil ? 0x80 : 0));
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
			soundWrite(now, (a >> 17) & 1, (a >> 1) & 3, byte);
		}
		break;
	case 0xc5:
	case 0xc7:
		if ((a & 0xffff) < 2) {
			// A word register: a byte written to its even address has its low bits clear.
			soundWrite(now, (a >> 17) & 1, PCM_BANK, (uint8_t) ((lower ? data : 0) & 3));
		}
		break;
	case 0xd0:
		if (lower && a < 0xd00008) {
			ymWrite(now, (a >> 1) & 3, byte);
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
// The program's words straight from the ROM, which busRead would give (the rest through it).
#define M68K_FETCH(address) ((address) < fetchLimit ? (uint16_t) (rom[(address)] << 8 | rom[(address) + 1]) : busRead(1, 1, (address)))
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
	if (snd.clock >= postClock) {
		soundTick();
	}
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
	fetchLimit = romSize < 2 ? 0 : romSize - 1 < 0x40000 ? romSize - 1 : 0x40000;
	pcmRom[0] = p1->data;
	pcmRomSize[0] = p1->data ? p1->size : 0;
	pcmRom[1] = p2->data;
	pcmRomSize[1] = p2->data ? p2->size : 0;
	model1sndInstructions = 0;
	mdlThreadWait(MDL_THREAD_SOUND);
	logCount = 0;
	memset(&snd, 0, sizeof(snd));
	memset(&chips, 0, sizeof(chips));
	postClock = threaded ? SOUND_POST_CLOCKS : UINT64_MAX;
	snd.outRate = MDL_AUDIO_RATE;
	multiPcmInit(PCM_CLOCK);
	for (int i = 0; i < 2; i++) {
		multiPcmPower(&chips.pcm[i]);
		multiPcmReset(&chips.pcm[i]);
	}
	sndYmPower(&chips.ym);
	ymTimersFromChips();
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
	if (threaded && running) {
		soundSettle(model1sndTime());
	}
	memcpy(snd.pcm, chips.pcm, sizeof(snd.pcm));
	memcpy(snd.pcmBank, chips.pcmBank, sizeof(snd.pcmBank));
	snd.pcmAt = chips.pcmAt;
	snd.ymAt = chips.ymAt;
	snd.ym = chips.ym;
	snd.pcmOut = chips.pcmOut;
	snd.ymOut = chips.ymOut;
	memcpy(data, &snd, sizeof(snd));
}

void model1sndStateLoad(const void* data) {
	mdlThreadWait(MDL_THREAD_SOUND);
	logCount = 0;
	memcpy(&snd, data, sizeof(snd));
	m68kLoaded();
	sndYmLoaded(&snd.ym);
	memcpy(chips.pcm, snd.pcm, sizeof(snd.pcm));
	memcpy(chips.pcmBank, snd.pcmBank, sizeof(snd.pcmBank));
	chips.pcmAt = snd.pcmAt;
	chips.ymAt = snd.ymAt;
	chips.ym = snd.ym;
	chips.pcmOut = snd.pcmOut;
	chips.ymOut = snd.ymOut;
	ymTimersFromChips();
	postClock = threaded ? snd.clock + SOUND_POST_CLOCKS : UINT64_MAX;
}
