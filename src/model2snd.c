/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "model2snd.h"
#include "mdl.h"
#include "model1.h"
#include "model2.h"
#include "model3.h"
#include "resample.h"

#include "m68k.h"
#include "scsp.h"
#include "dsb.h"
#include "dsb2.h"

#include <string.h>

// The 68000 at 11.2896 MHz: a clock is 3125/441 of the main board's 80 MHz units. The SCSP makes a sample
// every 256 of its clocks (44.1 kHz).
enum { UNITS_NUM = 3125, UNITS_DEN = 441, SAMPLE_CLOCKS = 256, SAMPLE_RATE = 44100 };

// The serial link: 16 cycles of the 500 kHz clock a bit, a start bit, eight data bits and a stop bit.
enum { BIT_EDGES = 16, TX_QUEUE = 8 };

// The board's state: no pointers, so that a save state is a copy of it.
static struct {
	struct M68000 cpu;
	struct Scsp scsp;     // with the sound RAM (0x000000, its first 512 KB)
	uint64_t clock;       // the 68000's clocks since power-on
	uint64_t sampleAt;    // the clock of the SCSP's next sample
	uint64_t samples;     // made since power-on
	uint8_t irq;          // the SCSP's interrupt level to the 68000
	uint32_t bank4, bank5;  // where 0xa00000 and 0xe00000 read in the samples' region
	// The MIDI in: the line, and the bits taken of the byte coming in (edges since its start bit's
	// falling edge, 0 for none).
	uint8_t rxLine;
	uint16_t rxEdges;
	uint16_t rxShift;
	// The MIDI out: bytes waiting, the one going out (its bits, start first) and edges into it.
	uint8_t txQueue[TX_QUEUE];
	uint8_t txHead, txCount;
	uint16_t txBits;
	uint8_t txLeft;  // bits still to send, 0 for none
	uint8_t txEdges;
	uint8_t txLine;
	uint8_t edgeLevel;
	struct Resampler out;
	uint64_t outPushed;  // the lengths pushed, so that each sample's rounding doesn't add up
	unsigned outRate;
} snd;

#define m68k (snd.cpu)

// The ROMs, read from the set at power-on (not state).
static const uint8_t* rom;
static uint32_t romSize;
static const uint8_t* samples;
static uint32_t samplesSize;
static bool running;
static FILE* traceFile;
uint64_t model2sndInstructions;

// Model 3's board: a second SCSP with its own 512 KB of RAM (0x200000, its registers at 0x300000), its
// sound added to the first's; its interrupt and MIDI port go nowhere. Kept apart from snd so that Model 2's
// states keep their size.
static struct Scsp scsp2;
static bool two;

// ---- The SCSP

static void midiOut(uint8_t byte);

#define SCSP_NAME(x) m2Scsp##x
#define SCSP_SOUND_IRQ(y, level) ((y) == &snd.scsp ? (void) (snd.irq = (uint8_t) (level)) : (void) 0)
#define SCSP_MIDI_OUT(y, byte) ((y) == &snd.scsp ? midiOut(byte) : (void) 0)
// The sets select the 18-bit DAC: its samples at the 16-bit level, as MAME's SCSP has them (Mednafen's
// shift left two would make them four times as loud, and wrap past a quarter of full scale).
#define SCSP_DAC18_SHIFT 0
#include "scsp.inc"

static void sampleTo(uint64_t clock) {
	while (snd.sampleAt <= clock) {
		int16_t o[2];
		m2ScspSample(&snd.scsp, o);
		int32_t l = o[0], r = o[1];
		if (two) {
			m2ScspSample(&scsp2, o);  // (MAME mixes the two at 1 each)
			l += o[0];
			r += o[1];
		}
		snd.sampleAt += SAMPLE_CLOCKS;
		snd.samples++;
		// Each sample's length in units times the output's rate, rounded so that their sum stays exact.
		uint64_t const total = snd.samples * M1_UNIT_HZ * snd.outRate / SAMPLE_RATE;
		resamplePush(&snd.out, l, r, total - snd.outPushed);
		snd.outPushed = total;
	}
}

unsigned model2sndAudio(int16_t* out, unsigned max, unsigned rate) {
	if (!running) {
		return 0;
	}
	if (rate != snd.outRate) {
		memset(&snd.out, 0, sizeof(snd.out));
		snd.outRate = rate;
		snd.outPushed = snd.samples * M1_UNIT_HZ * rate / SAMPLE_RATE;
	}
	unsigned n = snd.out.count < max ? snd.out.count : max;
	// A digital sound board's samples go on top, both at 1, as MAME mixes its speaker.
	bool const dsb = dsbPresent(), dsb2 = dsb2Present();
	if (dsb) {
		unsigned const d = dsbAudioCount(rate);
		n = d < n ? d : n;
	}
	if (dsb2) {
		unsigned const d = dsb2AudioCount(rate);
		n = d < n ? d : n;
	}
	for (unsigned i = 0; i < n; i++) {
		const int32_t* p = resamplePeek(&snd.out, i);
		const int32_t* d = dsb ? dsbAudioPeek(i) : dsb2 ? dsb2AudioPeek(i) : NULL;
		for (int c = 0; c < 2; c++) {
			int32_t const v = p[c] + (d ? d[c] / DSB_OUT_SCALE : 0);
			out[i * 2 + c] = (int16_t) (v < -32768 ? -32768 : v > 32767 ? 32767 : v);
		}
	}
	resampleDrop(&snd.out, n);
	if (dsb) {
		dsbAudioDrop(n);
	}
	if (dsb2) {
		dsb2AudioDrop(n);
	}
	return n;
}

// ---- The serial link

static void midiOut(uint8_t byte) {
	if (snd.txCount < TX_QUEUE) {
		snd.txQueue[(snd.txHead + snd.txCount) % TX_QUEUE] = byte;
		snd.txCount++;
	}
}

static void txLine(uint8_t state) {
	if (state != snd.txLine) {
		snd.txLine = state;
		if (model3Active) {
			model3Rxd(state);
		} else {
			model2Rxd(state);
		}
	}
}

void model2sndEdge(int level) {
	if (!running || level == snd.edgeLevel) {
		return;
	}
	snd.edgeLevel = (uint8_t) level;
	if (!level) {
		return;
	}
	// In: a start bit's falling edge starts a byte; each bit is read at its middle.
	if (snd.rxEdges) {
		uint16_t const e = ++snd.rxEdges;
		if (e == BIT_EDGES / 2 && snd.rxLine) {
			snd.rxEdges = 0;  // a glitch, not a start bit
		} else if (e > BIT_EDGES / 2 && (e - BIT_EDGES / 2) % BIT_EDGES == 0) {
			int const bit = (e - BIT_EDGES / 2) / BIT_EDGES;  // 1 to 8 data, 9 the stop bit
			if (bit <= 8) {
				snd.rxShift = (uint16_t) (snd.rxShift >> 1 | (snd.rxLine ? 0x80 : 0));
			} else {
				if (snd.rxLine) {
					m2ScspMidiIn(&snd.scsp, (uint8_t) snd.rxShift);
				}
				snd.rxEdges = 0;
			}
		}
	} else if (!snd.rxLine) {
		snd.rxEdges = 1;
		snd.rxShift = 0;
	}
	// Out: a bit every 16 cycles, the next byte after the last one's stop bit.
	if (snd.txLeft) {
		if (++snd.txEdges < BIT_EDGES) {
			return;
		}
		snd.txEdges = 0;
		snd.txBits >>= 1;
		snd.txLeft--;
		if (snd.txLeft) {
			txLine(snd.txBits & 1);
			return;
		}
	}
	if (snd.txCount) {
		snd.txBits = (uint16_t) (0x200 | snd.txQueue[snd.txHead] << 1);  // start 0, data, stop 1
		snd.txHead = (snd.txHead + 1) % TX_QUEUE;
		snd.txCount--;
		snd.txLeft = 10;
		snd.txEdges = 0;
		txLine(0);
	}
}

void model2sndRxd(int state) {
	snd.rxLine = (uint8_t) (state != 0);
}

// ---- The 68000's bus (MAME's model2_snd map, and model3_snd's with the second SCSP)

// The program's and samples' regions are in the 68000's own byte order.
static inline uint16_t regionWord(const uint8_t* r, uint32_t size, uint32_t a) {
	return a + 1 < size ? (uint16_t) (r[a] << 8 | r[a + 1]) : 0;
}

// MAME's wait state on the RAM and the SCSP: one clock before each access (its before_delay).
enum { SCSP_WAIT = 1 };

static uint16_t busRead(unsigned upper, unsigned lower, uint32_t a) {
	a &= 0xfffffe;
	if (a < 0x080000 || (a >= 0x100000 && a < 0x101000)) {
		snd.clock += SCSP_WAIT;
		sampleTo(snd.clock);
		uint32_t v = 0;
		if (upper && lower) {
			m2ScspRw(&snd.scsp, a, &v, 2, false);
			return (uint16_t) v;
		}
		m2ScspRw(&snd.scsp, a | (lower ? 1 : 0), &v, 1, false);
		return (uint16_t) (upper ? v << 8 : v);
	}
	if (two && ((a >= 0x200000 && a < 0x280000) || (a >= 0x300000 && a < 0x301000))) {
		snd.clock += SCSP_WAIT;
		sampleTo(snd.clock);
		uint32_t v = 0;
		a -= 0x200000;
		if (upper && lower) {
			m2ScspRw(&scsp2, a, &v, 2, false);
			return (uint16_t) v;
		}
		m2ScspRw(&scsp2, a | (lower ? 1 : 0), &v, 1, false);
		return (uint16_t) (upper ? v << 8 : v);
	}
	if (a >= 0x600000 && a < 0x680000) {
		return regionWord(rom, romSize, a - 0x600000);
	}
	if (a >= 0x800000 && a < 0xa00000) {
		return regionWord(samples, samplesSize, a - 0x800000);
	}
	if (a >= 0xa00000 && a < 0xe00000) {
		return regionWord(samples, samplesSize, snd.bank4 + (a - 0xa00000));
	}
	if (a >= 0xe00000) {
		return regionWord(samples, samplesSize, snd.bank5 + (a - 0xe00000));
	}
	return 0;
}

// MAME's model2snd_ctrl: with more than 8 MB of samples, bit 5 picks which 6 MB the banks show.
static void bankWrite(uint16_t data) {
	if (samplesSize > 0x800000) {
		snd.bank4 = data & 0x20 ? 0x200000 : 0x800000;
		snd.bank5 = data & 0x20 ? 0x600000 : 0xa00000;
	}
}

static void busWrite(unsigned upper, unsigned lower, uint32_t a, uint16_t data) {
	a &= 0xfffffe;
	if (a < 0x080000 || (a >= 0x100000 && a < 0x101000)) {
		snd.clock += SCSP_WAIT;
		sampleTo(snd.clock);
		if (upper && lower) {
			uint32_t v = data;
			m2ScspRw(&snd.scsp, a, &v, 2, true);
		} else {
			uint32_t v = upper ? data >> 8 : data & 0xff;
			m2ScspRw(&snd.scsp, a | (lower ? 1 : 0), &v, 1, true);
		}
		return;
	}
	if (two && ((a >= 0x200000 && a < 0x280000) || (a >= 0x300000 && a < 0x301000))) {
		snd.clock += SCSP_WAIT;
		sampleTo(snd.clock);
		a -= 0x200000;
		if (upper && lower) {
			uint32_t v = data;
			m2ScspRw(&scsp2, a, &v, 2, true);
		} else {
			uint32_t v = upper ? data >> 8 : data & 0xff;
			m2ScspRw(&scsp2, a | (lower ? 1 : 0), &v, 1, true);
		}
		return;
	}
	if (a == 0x400000) {
		bankWrite(data);
	}
}

// ---- The 68000

#define M68K_SPLIT
#define M68K_IDLE(clocks) (snd.clock += (clocks))
#define M68K_WAIT(clocks) (snd.clock += (clocks))
#define M68K_READ(upper, lower, address, data) busRead((upper), (lower), (address))
#define M68K_WRITE(upper, lower, address, data) busWrite((upper), (lower), (address), (data))
#define M68K_LOCKABLE true
// An autovectored interrupt's acknowledge cycle, as on Model 1's sound board.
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

void model2sndTrace(FILE* file) {
	traceFile = file;
}

bool model2sndRunning(void) {
	return running;
}

uint64_t model2sndTime(void) {
	return snd.clock * UNITS_NUM / UNITS_DEN;
}

void model2sndStep(void) {
	if (!two) {
		model1SyncEvents(model2sndTime());  // (Model 3's board runs it up to each edge of the link instead)
	}
	sampleTo(snd.clock);
	if (snd.irq > m68k.r.i) {
		m68kInterrupt(Vector_Level1 - 1 + snd.irq, snd.irq);
		return;
	}
	if (traceFile) {
		traceLine();
	}
	m68kInstruction();
	model2sndInstructions++;
}

// ---- Power

// The reset's own clocks before its two prefetches (as on Model 1's sound board).
enum { RESET_CLOCKS = 26 };

bool model2sndPower(void) {
	const struct MdlRegionData* program = &mdlGame.region[MDL_REGION_AUDIOCPU];
	const struct MdlRegionData* s = &mdlGame.region[MDL_REGION_SAMPLES];
	rom = program->data;
	romSize = program->data ? program->size : 0;
	samples = s->data;
	samplesSize = s->data ? s->size : 0;
	model2sndInstructions = 0;
	memset(&snd, 0, sizeof(snd));
	snd.outRate = MDL_AUDIO_RATE;
	snd.rxLine = snd.txLine = 1;
	snd.bank4 = 0x200000;
	snd.bank5 = 0x600000;
	m2ScspReset(&snd.scsp, true);
	two = model3Active;
	memset(&scsp2, 0, sizeof(scsp2));
	if (two) {
		m2ScspReset(&scsp2, true);
	}
	running = rom && romSize >= 16;
	if (running) {
		// MAME's reset_model2_scsp: the program's vectors copied into the RAM, where the 68000 starts.
		for (uint32_t i = 0; i < 8; i++) {
			snd.scsp.RAM[i] = regionWord(rom, romSize, i * 2);
		}
		m68kPower();
		m68k.r.a[7] = (uint32_t) snd.scsp.RAM[0] << 16 | snd.scsp.RAM[1];
		m68k.r.pc = (uint32_t) snd.scsp.RAM[2] << 16 | snd.scsp.RAM[3];
		snd.clock += RESET_CLOCKS;
		m_prefetch();
		m_prefetch();
	}
	return running;
}

size_t model2sndStateSize(void) {
	return sizeof(snd) + (two ? sizeof(scsp2) : 0);
}

void model2sndStateSave(void* data) {
	// What the SCSP keeps for speed is left as a load leaves it (rebuilt as it runs), so that a state saved
	// straight after a load is the one loaded.
	snd.scsp.QuietSlots = 0;
	snd.scsp.DSP.MPROG_Dirty = true;
	memset(snd.scsp.DspOps, 0, sizeof(snd.scsp.DspOps));
	memcpy(data, &snd, sizeof(snd));
	if (two) {
		scsp2.QuietSlots = 0;
		scsp2.DSP.MPROG_Dirty = true;
		memset(scsp2.DspOps, 0, sizeof(scsp2.DspOps));
		memcpy((uint8_t*) data + sizeof(snd), &scsp2, sizeof(scsp2));
	}
}

void model2sndStateLoad(const void* data) {
	memcpy(&snd, data, sizeof(snd));
	m68kLoaded();
	m2ScspLoaded(&snd.scsp);
	if (two) {
		memcpy(&scsp2, (const uint8_t*) data + sizeof(snd), sizeof(scsp2));
		m2ScspLoaded(&scsp2);
	}
}
