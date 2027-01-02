/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * See namco21dsp.h. */

#include "namco21.h"
#include "mdl.h"

#include <string.h>

#define d (n21.dsp)

void (*namco21Port)(unsigned who, bool out, unsigned port, uint16_t data);

static uint16_t rom[TMS25_ROM];  // the C67's own, the same in all five
static struct Tms25Bus masterBus, slaveBus[N21_SLAVES];

static uint32_t pointRom(uint32_t at) {
	const struct MdlRegionData* r = &mdlGame.region[MDL_REGION_NAMCOS21DSP_C67_POINT24];
	at = (at & 0xfffff) * 4;
	return at + 3 < r->size ? (uint32_t) r->data[at + 1] << 16 | r->data[at + 2] << 8 | r->data[at + 3] : 0;
}

// ---- The IDC

static void sendTo(struct Namco21Slave* s, uint16_t data) {
	if (s->count == N21_QUEUE) {
		d.lost++;
		return;
	}
	s->queue[(s->first + s->count++) % N21_QUEUE] = data;
}

static void send(int to, uint16_t data) {  // -1: all of them
	for (int i = 0; i < N21_SLAVES; i++) {
		if (to < 0 || to == i) {
			sendTo(&d.slave[i], data);
		}
	}
}

static uint16_t listWord(uint16_t* at) {
	uint16_t const data = d.ram[*at];
	*at = (*at + 1) & 0x7fff;
	return data;
}

// A model out of the point ROM: a list of its parts, each sent with the object's place before it, to one slave.
static void sendModel(uint16_t model, uint16_t at, uint16_t length) {
	uint32_t list = pointRom(model);
	for (unsigned i = 0; i < 0x10000; i++) {
		uint32_t part = pointRom(list++);
		if (part == 0xffffff) {
			return;
		}
		uint16_t const words = (uint16_t) pointRom(part++);
		if (words <= 2) {
			continue;
		}
		int const to = d.next;
		d.next = (uint8_t) ((d.next + 1) % N21_SLAVES);
		send(to, 0);
		send(to, (uint16_t) (length + 1));
		for (unsigned j = 0; j < length; j++) {
			send(to, d.ram[(at + j) & 0x7fff]);
		}
		send(to, 0);
		send(to, (uint16_t) (words + 1));
		for (unsigned j = 0; j < words; j++) {
			send(to, (uint16_t) pointRom(part + j));
		}
	}
}

// The list at d.list, as far as it has been written. Bit 15 picks its kind: words as they are, or a frame: a
// header, then objects. A jump to itself waits there until the word it jumps to changes.
static void idcRun(bool header) {
	bool const frame = d.list & 0x8000;
	uint16_t at = d.list & 0x7fff;
	for (unsigned steps = 0; at && steps < 0x8000; steps++) {
		uint16_t const start = at;
		uint16_t const code = listWord(&at);
		if (code == 0xffff) {
			if (!frame) {
				d.list = 0;
				return;
			}
			d.list = d.ram[at];
			at = d.list & 0x7fff;
			if (at == start) {
				return;
			}
			continue;
		}
		if (!frame || header) {
			send(-1, (uint16_t) (code + frame));
			for (unsigned i = 0; i < code; i++) {
				send(-1, listWord(&at));
			}
		} else {
			uint16_t const length = listWord(&at);
			sendModel(code, at, length);
			at = (at + length) & 0x7fff;
		}
		header = false;
	}
}

void namco21DspRamWrite(uint16_t at, uint16_t data) {
	d.ram[at] = data;
	if (d.list && at == ((d.list + 1) & 0x7fff)) {
		idcRun(false);
	}
}

// ---- The master's ports

static uint16_t masterIn(void* board, unsigned port) {
	(void) board;
	uint16_t data = 0;
	switch (port) {
	case 0:
		d.pointWord = pointRom(d.pointRom++);
		d.pointHigh = true;
		data = (uint16_t) d.pointWord;
		break;
	case 1:
		data = d.pointHigh ? (uint16_t) (d.pointWord >> 16) : 0x8000;
		d.pointHigh = false;
		break;
	case 8: case 11:
		data = 1;
		break;
	}
	if (namco21Port) {
		namco21Port(0, false, port, data);
	}
	return data;
}

static void masterOut(void* board, unsigned port, uint16_t data) {
	(void) board;
	if (namco21Port) {
		namco21Port(0, true, port, data);
	}
	d.port[port] = data;
	switch (port) {
	case 2:
		d.list = data;
		idcRun(true);
		break;
	case 3:
		d.pointRom = d.pointRom << 16 | data;
		break;
	}
}

static uint16_t masterRead(void* board, uint16_t at) {
	(void) board;
	(void) at;
	return 0;  // 2000h to 200Fh is the key chip, still to be done
}

static void masterWrite(void* board, uint16_t at, uint16_t data) {
	(void) board;
	if (at >= 0x8000) {
		namco21DspRamWrite(at & 0x7fff, data);
	}
}

// ---- A slave's

static uint16_t slaveIn(void* board, unsigned port) {
	struct Namco21Slave* s = board;
	uint16_t data = 0;
	switch (port) {
	case 0:
		if (s->count) {
			data = s->queue[s->first];
			s->first = (s->first + 1) % N21_QUEUE;
			s->count--;
		}
		break;
	case 2:
		data = (uint16_t) s->count;
		break;
	case 15:
		data = 1;  // a slave: the master reads 0
		break;
	}
	if (namco21Port) {
		namco21Port((unsigned) (s - d.slave) + 1, false, port, data);
	}
	return data;
}

static void slaveOut(void* board, unsigned port, uint16_t data) {
	struct Namco21Slave* s = board;
	if (namco21Port) {
		namco21Port((unsigned) (s - d.slave) + 1, true, port, data);
	}
}

// ---- The 68000s' side

void namco21PointControl(uint16_t data) {
	d.pointControl = data;
	d.pointAt = 0;
}

uint8_t namco21PointRead(void) {
	return d.points[d.pointAt];
}

void namco21PointWrite(uint8_t data) {
	d.points[d.pointAt] = data;
	d.pointAt = (d.pointAt + 1) % N21_POINTS;
}

uint8_t namco21CueRead(unsigned at) {
	return d.cue[d.pointControl >> 5 & 1][at];
}

void namco21CueWrite(unsigned at, uint8_t data) {
	d.cue[d.pointControl >> 5 & 1][at] = data;
}

// ---- Running

static void resetAll(void) {
	tms25Reset(&d.master);
	for (int i = 0; i < N21_SLAVES; i++) {
		tms25Reset(&d.slave[i].cpu);
		d.slave[i].first = d.slave[i].count = 0;
	}
	d.list = 0;
	d.next = 0;
	d.pointHigh = false;
	d.waits = true;
}

void namco21DspReset(bool on) {
	if (on && !d.reset) {
		resetAll();
	}
	d.reset = on;
}

static void startFrame(void) {
	tms25Irq(&d.master, TMS25_INT0, true);
	tms25Irq(&d.master, TMS25_INT0, false);
}

void namco21DspStart(void) {
	if (d.waits && !d.reset) {
		d.waits = false;
		startFrame();
	}
}

void namco21DspBlank(void) {
}

void namco21DspRun(int64_t until) {
	if (d.reset) {
		tms25Frame(&d.master, d.master.clock - until);
		for (int i = 0; i < N21_SLAVES; i++) {
			tms25Frame(&d.slave[i].cpu, d.slave[i].cpu.clock - until);
		}
		return;
	}
	tms25Run(&d.master, &masterBus, until);
	for (int i = 0; i < N21_SLAVES; i++) {
		tms25Run(&d.slave[i].cpu, &slaveBus[i], until);
	}
}

const struct Tms25Bus* namco21MasterBus(void) {
	return &masterBus;
}

bool namco21DspSane(const struct Namco21Dsp* saved) {
	bool sane = saved->pointAt < N21_POINTS && saved->next < N21_SLAVES;
	for (int i = 0; i < N21_SLAVES; i++) {
		sane &= saved->slave[i].first < N21_QUEUE && saved->slave[i].count <= N21_QUEUE;
	}
	return sane;
}

void namco21DspPower(void) {
	const struct MdlRegionData* r = &mdlGame.region[MDL_REGION_C67_INTERNAL];
	for (unsigned i = 0; i < TMS25_ROM; i++) {
		rom[i] = 2 * i + 1 < r->size ? (uint16_t) (r->data[2 * i] << 8 | r->data[2 * i + 1]) : 0xffff;
	}
	enum { K = 1 << TMS25_PAGE };
	masterBus = (struct Tms25Bus) {.rom = rom, .in = masterIn, .out = masterOut, .readOther = masterRead, .writeOther = masterWrite};
	for (unsigned i = 0; i < 0x4000 / K; i++) {
		masterBus.program[0x8000 / K + i] = masterBus.programWrite[0x8000 / K + i] = d.program + i * K;
	}
	for (unsigned i = 0; i < 0x8000 / K; i++) {
		masterBus.read[0x8000 / K + i] = d.ram + i * K;  // (writes go by the IDC)
	}
	for (int s = 0; s < N21_SLAVES; s++) {
		slaveBus[s] = (struct Tms25Bus) {.rom = rom, .board = &d.slave[s], .in = slaveIn, .out = slaveOut};
		for (unsigned i = 0; i < 0x1000 / K; i++) {
			slaveBus[s].program[0x8000 / K + i] = slaveBus[s].programWrite[0x8000 / K + i] = d.slave[s].program + i * K;
		}
		tms25Power(&d.slave[s].cpu);
	}
	tms25Power(&d.master);
	resetAll();
	d.reset = true;
}
