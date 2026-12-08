/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * The memory map, interrupts and coprocessor interface follow MAME 0.289's model1.cpp and model1_m.cpp
 * (BSD-3-Clause, copyright Olivier Galibert), the FIFOs its gen_fifo.cpp (the same) and the scheduling
 * its emu/schedule.cpp (BSD-3-Clause, copyright Aaron Giles); see LICENSES/BSD-3-Clause-MAME.txt. */

#include "model1.h"
#include "dsb.h"
#include "i8251.h"
#include "inline.h"
#include "model1io.h"
#include "model1snd.h"
#include "model1video.h"
#include "model2.h"
#include "mdlthread.h"

#include "cpu/mb86233/mb86233.h"
#include "cpu/v60/v60.h"
#include "mdl.h"

#include <setjmp.h>
#include <string.h>

struct Model1Counts model1Counts;
bool model1Mame285;
uint8_t model1Headset[2] = {0x80, 0x80};

#define NEVER_AT UINT64_MAX

// A change to a processor's halt line, made when the board next syncs (MAME's synced input line): the
// time it was asked for (NEVER_AT for none) and the line's state then.
struct HaltLine {
	uint64_t at;
	bool state;
};

// One of the 16-word FIFOs between the V60 and the TGP (MAME's generic_fifo_u32_device). A read of it
// empty stalls the reader (its instruction is run again) and, if it is still empty when the board syncs,
// halts it until the writer pushes. A push to it full is kept aside (the writer goes on) and, if there is
// still no room when the board syncs, halts the writer until the reader pops.
struct Fifo {
	uint32_t data[16];
	uint32_t extra[16];  // pushed while it was full
	uint8_t head, count, extraCount;
	bool emptyTriggered, fullTriggered;  // the reader (or the writer) halted
	uint64_t syncEmptyAt, syncFullAt;    // its checks, due when the board syncs at or after them
};

// The V60's interrupt line changes waiting for a sync, at most (MAME's queue of a line's events).
enum { IRQ_QUEUE = 32 };

// The board's state: no pointers, so that a save state is a copy of it.
static struct {
	struct V60 cpu;

	uint8_t ramA[0x10000];      // 0x400000, battery-backed
	uint8_t ramB[0x40000];      // 0x500000
	uint8_t list[2][0x10000];   // 0x600000 and 0x610000: the display lists
	uint8_t tile[0x10000];      // 0x700000: the System 24 tile layers' RAM
	uint8_t chars[0x80000];     // 0x780000: their characters
	uint8_t palette[0x10000];   // 0x900000 (0x4000 bytes used)
	uint8_t colorXlat[0x10000]; // 0x910000 (0xc000 bytes used)
	uint8_t dpram[0x800];       // 0xc00000, odd bytes: the RAM shared with the I/O board
	uint16_t listctl[2];        // 0x680000

	// The coprocessor, the TGP (an MB86233), with its two banks of RAM (0x000-0x0ff and 0x200-0x3ff),
	// and the glue around it (MAME's copro_*): the RAM it shares with the V60, which each reads and writes
	// through address registers (the V60's at 0xd00000, the TGP's four on its external bus), the lookups
	// in the table ROM, and the FIFOs, V60 to TGP (in) and back (out).
	struct MB86233 tgp;
	uint32_t tgpRam[0x400];
	uint32_t coproRam[0x2000];
	uint16_t coproRamAdr;
	uint16_t coproRamLatch[2];
	uint32_t coproAdr[4];
	uint32_t sincosBase, invBase, isqrtBase, atanBase[4], dataBase;
	uint32_t fifoReadLatch, fifoWriteLatch;
	struct Fifo fifoIn, fifoOut;

	// The glue: interrupts, the data ROM bank, the two timers.
	uint8_t irqStatus, lastIrq, irqMask;
	uint8_t bank;
	uint16_t timerMode, timerPeriod[2], timerVal[2];

	// The serial link to the sound board: a uPD71051 (MAME's i8251).
	struct I8251 uart;

	// Time, in the board's 80 MHz units (M1_UNIT_HZ): where the board is (its events are done up to
	// it), where the V60 and the TGP have run to (time, or the end of a slice whose events wait), their
	// ticks and cycles since power-on (run, or let pass while halted), and when the board's events fall
	// (the next line, the link's clock's next edge, the timers).
	uint64_t time, cpuAt;
	bool eventsWaiting;  // the V60 and the TGP have run to cpuAt, whose events wait
	uint64_t v60Total, tgpTotal;
	bool v60Halted, tgpHalted;
	struct HaltLine v60Halt, tgpHalt;
	uint64_t irqSyncAt;  // its interrupt line changed: the board syncs, then makes the changes queued
	uint8_t irqQueue[IRQ_QUEUE], irqQueued;
	uint64_t lineAt, edgeAt, timerAt[2];
	int line;
	uint64_t frame;
	bool blankEnds;  // a vertical blank has begun, and its end draws the field
	bool stopped;  // at an instruction the V60 doesn't have
} m1;

#define v60 (m1.cpu)
#define tgp (m1.tgp)

// ---- The memory map

// 64 KB pages over the V60's 24-bit address space: a page that is memory points at it; NULL pages
// are the board's registers (or nothing).
enum { PAGE_SHIFT = 16, PAGES = 1 << (24 - PAGE_SHIFT) };
static uint8_t* readPage[PAGES];
static uint8_t* writePage[PAGES];

// The pages the drawing reads (model1VideoRam's), in the order of its copy: the two display lists, the tile
// RAM, the characters, the palette and the shading tables. With the drawing on a thread of its own, a page
// copied for it takes no write straight (no writePage) until one comes: that one marks the page for the
// next copy (a bit of drawDirty, by its place here) and opens it again. guardOf is the place of a page
// waiting so, or -1. Not state: the map, a load or a change of drawing marks them all.
enum { DRAW_PAGES = 13 };
static const uint8_t drawPages[DRAW_PAGES] = {0x60, 0x61, 0x70, 0x78, 0x79, 0x7a, 0x7b, 0x7c, 0x7d, 0x7e, 0x7f, 0x90, 0x91};
#define DRAW_ALL ((1u << DRAW_PAGES) - 1)
static int8_t guardOf[PAGES];
static uint32_t drawDirty = DRAW_ALL;

static void drawPageOpen(uint32_t page) {
	drawDirty |= 1u << guardOf[page];
	guardOf[page] = -1;
	writePage[page] = readPage[page];
}

// Every page open, and marked.
static void drawPagesOpen(void) {
	for (int i = 0; i < DRAW_PAGES; i++) {
		if (guardOf[drawPages[i]] >= 0) {
			drawPageOpen(drawPages[i]);
		}
	}
	drawDirty = DRAW_ALL;
}

static const uint8_t* region(int r, uint32_t offset, uint32_t size) {
	const struct MdlRegionData* d = &mdlGame.region[r];
	return d->data && offset + size <= d->size ? d->data + offset : NULL;
}

static void mapRom(uint32_t at, uint32_t size, const uint8_t* data) {
	for (uint32_t p = 0; p < size >> PAGE_SHIFT; p++) {
		readPage[(at >> PAGE_SHIFT) + p] = data ? (uint8_t*) data + (p << PAGE_SHIFT) : NULL;
		writePage[(at >> PAGE_SHIFT) + p] = NULL;
	}
}

static void mapRam(uint32_t at, uint32_t size, uint8_t* data) {
	for (uint32_t p = 0; p < size >> PAGE_SHIFT; p++) {
		readPage[(at >> PAGE_SHIFT) + p] = data + (p << PAGE_SHIFT);
		writePage[(at >> PAGE_SHIFT) + p] = data + (p << PAGE_SHIFT);
	}
}

// 0x100000-0x1fffff: a megabyte of the data ROMs at 0x1000000 in the program region.
static void mapBank(void) {
	mapRom(0x100000, 0x100000, region(MDL_REGION_MAINCPU, 0x1000000 + 0x100000 * m1.bank, 0x100000));
}

static void mapMemory(void) {
	memset(readPage, 0, sizeof(readPage));
	memset(writePage, 0, sizeof(writePage));
	memset(guardOf, -1, sizeof(guardOf));
	drawDirty = DRAW_ALL;
	mapRom(0x000000, 0x100000, region(MDL_REGION_MAINCPU, 0x000000, 0x100000));
	mapBank();
	mapRom(0x200000, 0x100000, region(MDL_REGION_MAINCPU, 0x200000, 0x100000));
	mapRam(0x400000, sizeof(m1.ramA), m1.ramA);
	mapRam(0x500000, sizeof(m1.ramB), m1.ramB);
	mapRam(0x600000, 0x10000, m1.list[0]);
	mapRam(0x610000, 0x10000, m1.list[1]);
	mapRam(0x700000, sizeof(m1.tile), m1.tile);
	mapRam(0x780000, sizeof(m1.chars), m1.chars);
	mapRam(0x900000, sizeof(m1.palette), m1.palette);
	mapRam(0x910000, sizeof(m1.colorXlat), m1.colorXlat);
	mapRom(0xf80000, 0x80000, region(MDL_REGION_MAINCPU, 0xf80000, 0x80000));
}

// ---- Syncing (MAME's scheduler)
//
// The board runs in slices, as MAME's scheduler does: each processor in turn (the V60, then the TGP) runs
// up to the slice's end, its target, which is the board's next event; one that ends short of the target
// (its clock doesn't divide the time left, or it was stopped) brings the target back to where it ended,
// for the processors after it. A processor that changes another's input line, or reads an empty FIFO or
// pushes to a full one, makes the board sync: if that comes before the board's next event, the slice ends
// after its instruction (MAME's abort_timeslice). What is due at the sync (a halt, a FIFO's check) is done
// when the slice ends. A halted processor lets its slice pass without running.

enum { RUN_NONE, RUN_V60, RUN_TGP };
static int running;        // the processor running its part of the slice
static int32_t runCycles;  // what it was given, less what a sync took back (MAME's m_cycles_running)
static uint64_t headAt;    // the board's first event (MAME's first timer): a sync before it cuts the slice
// The earliest of the board's rarer events (its timers, the FIFOs' syncs, the halt lines' changes and
// the interrupt line's sync), which nextEventAt checks on every slice: worked out again only after one
// of them changes (rareChanged). Not state.
static uint64_t rareAt;
static bool rareStale = true;
// How far a halted TGP has yet to let its cycles pass, 0 for nowhere (tgpPass). Not state: frames end with
// none.
static uint64_t tgpPassTo;
// How frames end (model1SetDrawing): frameLines lines after the field is drawn, which drawThreaded has
// done on a thread of its own; fieldDrawn says one has been since the last frame ended. Not state: frames
// end with none, and with the drawing done.
static int frameLines;
static bool drawThreaded;
static bool fieldDrawn;

// The drawing done, wherever it was.
static void drawWait(void) {
	if (drawThreaded) {
		mdlThreadWait(MDL_THREAD_DRAW);
	}
}

static inline void rareChanged(void) {
	rareStale = true;
}

// The TGP's time after n cycles, in units, rounded down (n cycles are 6n units less 3n/10^7).
static inline uint64_t tgpUnits(uint64_t n) {
	return 6 * n - (3 * n + M1_FINE_PER_UNIT - 1) / M1_FINE_PER_UNIT;
}

// How far time (in units) is past the TGP's time after n cycles, in 1/M1_FINE_PER_UNIT of a unit.
static inline int64_t tgpFineTo(uint64_t time, uint64_t n) {
	return ((int64_t) time - (int64_t) (6 * n)) * M1_FINE_PER_UNIT + (int64_t) (3 * n);
}

// The time now: the running processor's (with what its instruction has used so far), or the board's.
static uint64_t nowAt(void) {
	switch (running) {
	case RUN_V60:
		return (m1.v60Total + (uint64_t) (int64_t) (runCycles - v60.icount)) * M1_V60_UNITS;
	case RUN_TGP:
		return tgpUnits(m1.tgpTotal + (uint64_t) (int64_t) (runCycles - tgp.icount));
	}
	return m1.time;
}

// A sync now (MAME's synchronize(), or a timer set for now): before the board's first event, the running
// processor stops after its instruction. Its time.
static uint64_t syncNow(void) {
	uint64_t const now = nowAt();
	if (now < headAt) {
		headAt = now;
		switch (running) {
		case RUN_V60:
			runCycles -= v60.icount;
			v60.icount = 0;
			break;
		case RUN_TGP:
			runCycles -= tgp.icount;
			tgp.icount = 0;
			break;
		}
	}
	return now;
}

// A processor's halt line changes at the next sync; the first change asks for it.
static void haltLine(struct HaltLine* line, bool state) {
	if (line->at == NEVER_AT) {
		line->at = syncNow();
		rareChanged();
	}
	line->state = state;
}

// ---- The FIFOs

static void v60Stall(void);
static inline void mb86233Stall(void);

static void fifoReset(struct Fifo* f) {
	memset(f, 0, sizeof(*f));
	f->syncEmptyAt = f->syncFullAt = NEVER_AT;
	rareChanged();
}

// A word out: none, if it is empty (the reader is stalled; `writer` is the other side's halt line).
static uint32_t fifoPop(struct Fifo* f, bool readerIsV60, struct HaltLine* writer) {
	if (!f->count) {
		f->syncEmptyAt = syncNow();
		rareChanged();
		if (readerIsV60) {
			model1Counts.fifoEmptyReads++;
			v60Stall();
		} else {
			mb86233Stall();
		}
		return 0;
	}
	uint32_t const v = f->data[f->head];
	f->head = (f->head + 1) & 15;
	f->count--;
	if (f->extraCount) {
		f->data[(f->head + f->count) & 15] = f->extra[0];
		f->count++;
		f->extraCount--;
		memmove(f->extra, f->extra + 1, f->extraCount * sizeof(*f->extra));
		if (!f->extraCount && f->fullTriggered) {
			f->fullTriggered = false;
			haltLine(writer, false);
		}
	}
	return v;
}

// A word in (`reader` is the other side's halt line).
static void fifoPush(struct Fifo* f, uint32_t v, bool writerIsV60, struct HaltLine* reader) {
	if (f->extraCount || f->count == 16) {
		if (writerIsV60) {
			model1Counts.fifoFullWrites++;
		}
		if (f->extraCount < 16) {
			f->extra[f->extraCount++] = v;
		}
		if (f->extraCount == 1) {
			f->syncFullAt = syncNow();
			rareChanged();
		}
		return;
	}
	f->data[(f->head + f->count) & 15] = v;
	f->count++;
	if (f->emptyTriggered) {
		f->emptyTriggered = false;
		haltLine(reader, false);
	}
}

// The checks at the sync: an empty FIFO halts its reader, a full one with words aside its writer.
static void fifoSyncEmpty(struct Fifo* f, struct HaltLine* reader) {
	f->syncEmptyAt = NEVER_AT;
	rareChanged();
	if (!f->count && !f->emptyTriggered) {
		f->emptyTriggered = true;
		haltLine(reader, true);
	}
}

static void fifoSyncFull(struct Fifo* f, struct HaltLine* writer) {
	f->syncFullAt = NEVER_AT;
	rareChanged();
	while (f->extraCount && f->count < 16) {
		f->data[(f->head + f->count) & 15] = f->extra[0];
		f->count++;
		f->extraCount--;
		memmove(f->extra, f->extra + 1, f->extraCount * sizeof(*f->extra));
	}
	if (f->extraCount && !f->fullTriggered) {
		f->fullTriggered = true;
		haltLine(writer, true);
	}
}

// ---- Interrupts (MAME's irq_raise, irq_callback, irq_control_w)

static void v60SetIrq(int state);

// A change to the V60's interrupt line is made at the sync it asks for (MAME's set_input_line queues it,
// and the sync's timer makes the changes queued, in order). From the V60's own instruction, that is
// after the instruction: made at once, the V60 would take the interrupt partway through it. From
// anything else the V60 is between instructions and doesn't run before the sync, so the change is made
// at once, unless others are queued before it.
static void irqLine(int state) {
	if (running == RUN_V60 || m1.irqQueued) {
		if (m1.irqQueued < IRQ_QUEUE) {
			m1.irqQueue[m1.irqQueued++] = (uint8_t) state;
		}
	} else {
		v60SetIrq(state);
	}
	if (m1.irqSyncAt == NEVER_AT) {
		m1.irqSyncAt = syncNow();
		rareChanged();
	}
}

static void irqRaise(int level) {
	m1.irqStatus |= (uint8_t) (1 << level);
	irqLine(V60_LINE_ASSERT);
}

static int irqVector(void) {
	for (int i = 0; i < 8; i++) {
		if (m1.irqStatus & (1 << i)) {
			m1.lastIrq = (uint8_t) i;
			break;
		}
	}
	return m1.lastIrq;
}

static void irqControl(uint8_t data) {
	if (data == 0x10) {
		m1.irqStatus = 0;
		irqLine(V60_LINE_CLEAR);
	} else if (data == 0x20) {
		m1.irqStatus &= (uint8_t) ~(1 << m1.lastIrq);
		if (!m1.irqStatus) {
			irqLine(V60_LINE_CLEAR);
		}
	}
}

// ---- The serial link (MAME's i8251 and sound_ready_w)

// MAME's sound_ready_w, on each of the chip's RxRDY and TxRDY calls: level 3 while the link can take
// or give a byte. MAME 0.285's link raises nothing (-mame285): its sound interrupt comes at line 192.
static void soundReady(void) {
	if (model1Mame285) {
		return;
	}
	if ((i8251TxReady(&m1.uart) || i8251RxReady(&m1.uart)) && !(m1.irqMask & 8)) {
		irqRaise(3);
	}
}

static void uartReadyLine(int state) {
	(void) state;
	soundReady();
}

static void uartTxd(int state) {
	model1sndRxd(state);
}

void model1Rxd(int state) {
	if (model2Active) {
		model2Rxd(state);
		return;
	}
	i8251WriteRxd(&m1.uart, state);
}

static uint8_t uartRead(int offset) {
	return i8251Read(&m1.uart, offset);
}

static void uartWrite(int offset, uint8_t data) {
	if (!offset) {
		model1Counts.soundBytes++;
	}
	i8251Write(&m1.uart, offset, data);
}

// ---- The timers (MAME's timer_r and timer_period_w): a period counts 0x800 ticks

static uint16_t timerRead(int i) {
	if (m1.timerPeriod[i]) {
		uint64_t const now = nowAt();
		uint64_t const left = m1.timerAt[i] > now ? (m1.timerAt[i] - now) / M1_V60_UNITS : 0;
		m1.timerVal[i] = (uint16_t) (left / 0x800);
	}
	return m1.timerVal[i];
}

// A timer counts from when the V60 writes its period. MAME 0.285 has no timers: they came with 0.289's
// readable mask.
static void timerSetPeriod(int i, uint16_t period) {
	if (model1Mame285) {
		return;
	}
	m1.timerPeriod[i] = period;
	m1.timerAt[i] = nowAt() + (uint64_t) 0x800 * period * M1_V60_UNITS;
	rareChanged();
}

// ---- The board's registers

// mask: the byte lanes read (the uart, on D0-D7, is read only by a read of its lane).
static uint16_t ioRead16(uint32_t a, uint16_t mask) {
	switch (a >> 16) {
	case 0x68:
		if (a < 0x680004) {
			return (a & 2) ? m1.listctl[1] : (uint16_t) (m1.listctl[0] | 0x30);
		}
		return 0;
	case 0xc0:
		if (a < 0xc01000) {
			v60.icount -= 1;  // a wait state, as MAME has it
			return m1.dpram[(a >> 1) & 0x7ff];
		}
		return 0;
	case 0xc4:
		return a < 0xc40004 && (mask & 0xff) ? uartRead((a >> 1) & 1) : 0;
	case 0xd0:
	case 0xd1:
		return m1.coproRamAdr;
	case 0xd2:
	case 0xd3:
		if (!(a & 2)) {
			return (uint16_t) m1.coproRam[m1.coproRamAdr & 0x1fff];
		} else {
			uint16_t const r = (uint16_t) (m1.coproRam[m1.coproRamAdr & 0x1fff] >> 16);
			if (m1.coproRamAdr & 0x8000) {
				m1.coproRamAdr++;
			}
			return r;
		}
	case 0xd8:
	case 0xd9:
		if (!(a & 2)) {
			m1.fifoReadLatch = fifoPop(&m1.fifoOut, true, &m1.tgpHalt);
			return (uint16_t) m1.fifoReadLatch;
		}
		return (uint16_t) (m1.fifoReadLatch >> 16);
	case 0xdc:
	case 0xdd:
		return 0xffff;
	case 0xe0:
		switch (a & 0xfffe) {
		case 0x2:
			// 0.289 made the mask readable (its games read it to change a bit); 0.285 reads nothing.
			return model1Mame285 ? 0 : m1.irqMask;
		case 0xc:
			return timerRead(0);
		case 0xe:
			return timerRead(1);
		}
		return 0;
	}
	return 0;
}

static void ioWrite16(uint32_t a, uint16_t data, uint16_t mask) {
	switch (a >> 16) {
	case 0x68:
		if (a < 0x680004) {
			uint16_t* r = &m1.listctl[(a >> 1) & 1];
			*r = (uint16_t) ((*r & ~mask) | (data & mask));
		}
		return;
	case 0xc0:
		if (a < 0xc01000 && (mask & 0xff)) {
			m1.dpram[(a >> 1) & 0x7ff] = (uint8_t) data;
		}
		return;
	case 0xc4:
		if (a < 0xc40004 && (mask & 0xff)) {
			uartWrite((a >> 1) & 1, (uint8_t) data);
		}
		return;
	case 0xd0:
	case 0xd1:
		m1.coproRamAdr = (uint16_t) ((m1.coproRamAdr & ~mask) | (data & mask));
		return;
	case 0xd2:
	case 0xd3: {
		int const offset = (a >> 1) & 1;
		uint16_t* latch = &m1.coproRamLatch[offset];
		*latch = (uint16_t) ((*latch & ~mask) | (data & mask));
		if (offset) {
			m1.coproRam[m1.coproRamAdr & 0x1fff] = m1.coproRamLatch[0] | (uint32_t) m1.coproRamLatch[1] << 16;
			if (m1.coproRamAdr & 0x8000) {
				m1.coproRamAdr++;
			}
		}
		return;
	}
	case 0xd8:
	case 0xd9:
		if (a & 2) {
			m1.fifoWriteLatch = (m1.fifoWriteLatch & 0xffff) | (uint32_t) data << 16;
			fifoPush(&m1.fifoIn, m1.fifoWriteLatch, true, &m1.tgpHalt);
		} else {
			m1.fifoWriteLatch = (m1.fifoWriteLatch & 0xffff0000) | data;
		}
		return;
	case 0xe0:
		switch (a & 0xfffe) {
		case 0x0:
			if (mask & 0xff) {
				irqControl((uint8_t) data);
			}
			return;
		case 0x2:
			if (mask & 0xff) {
				m1.irqMask = (uint8_t) data;
				soundReady();  // MAME's irq_mask_w calls sound_ready_w
			}
			return;
		case 0x4:
			if ((mask & 0xff) && (data & 0xf) == 1) {
				m1.bank = (data >> 4) & 7;
				mapBank();
			}
			return;
		case 0x6:
			m1.timerMode = (uint16_t) ((m1.timerMode & ~mask) | (data & mask));
			return;
		case 0x8:
		case 0xa: {
			int const i = (a >> 1) & 1;
			timerSetPeriod(i, (uint16_t) ((m1.timerPeriod[i] & ~mask) | (data & mask)));
			return;
		}
		}
		return;
	}
}

// The I/O space: the coprocessor's registers again (MAME's model1_io).
static uint16_t portRead16(uint32_t p) {
	p &= 0xffffff;
	return (p >> 16) >= 0xd0 && (p >> 16) <= 0xdd ? ioRead16(p & ~1u, 0xffff) : 0;
}

static void portWrite16(uint32_t p, uint16_t data, uint16_t mask) {
	p &= 0xffffff;
	if ((p >> 16) >= 0xd0 && (p >> 16) <= 0xdd) {
		ioWrite16(p & ~1u, data, mask);
	}
}

// ---- The bus the V60 sees: little-endian, any alignment, 16 bits wide

static inline uint8_t rd8(uint32_t a) {
	a &= 0xffffff;
	const uint8_t* p = readPage[a >> PAGE_SHIFT];
	if (p) {
		return p[a & 0xffff];
	}
	return (uint8_t) (ioRead16(a & ~1u, (uint16_t) (0xff << ((a & 1) * 8))) >> ((a & 1) * 8));
}

static inline uint16_t rd16(uint32_t a) {
	a &= 0xffffff;
	const uint8_t* p = readPage[a >> PAGE_SHIFT];
	if (p && (a & 0xffff) != 0xffff) {
		uint16_t v;
		memcpy(&v, p + (a & 0xffff), 2);
		return v;
	}
	if (!(a & 1) && !p) {
		return ioRead16(a, 0xffff);
	}
	return (uint16_t) (rd8(a) | rd8(a + 1) << 8);
}

static inline uint32_t rd32(uint32_t a) {
	a &= 0xffffff;
	const uint8_t* p = readPage[a >> PAGE_SHIFT];
	if (p && (a & 0xffff) <= 0xfffc) {
		uint32_t v;
		memcpy(&v, p + (a & 0xffff), 4);
		return v;
	}
	if (!(a & 1)) {
		uint32_t const lo = rd16(a);
		return lo | (uint32_t) rd16(a + 2) << 16;
	}
	return (uint32_t) rd8(a) | (uint32_t) rd16(a + 1) << 8 | (uint32_t) rd8(a + 3) << 24;
}

static inline void wr8(uint32_t a, uint8_t v) {
	a &= 0xffffff;
	uint8_t* p = writePage[a >> PAGE_SHIFT];
	if (p) {
		p[a & 0xffff] = v;
	} else if (!readPage[a >> PAGE_SHIFT]) {
		int const shift = (a & 1) * 8;
		ioWrite16(a & ~1u, (uint16_t) (v << shift), (uint16_t) (0xff << shift));
	} else if (guardOf[a >> PAGE_SHIFT] >= 0) {
		drawPageOpen(a >> PAGE_SHIFT);
		writePage[a >> PAGE_SHIFT][a & 0xffff] = v;
	}
}

static inline void wr16(uint32_t a, uint16_t v) {
	a &= 0xffffff;
	uint8_t* p = writePage[a >> PAGE_SHIFT];
	if (p && (a & 0xffff) != 0xffff) {
		memcpy(p + (a & 0xffff), &v, 2);
	} else if (!(a & 1) && !p && !readPage[a >> PAGE_SHIFT]) {
		ioWrite16(a, v, 0xffff);
	} else {
		wr8(a, (uint8_t) v);
		wr8(a + 1, (uint8_t) (v >> 8));
	}
}

static inline void wr32(uint32_t a, uint32_t v) {
	a &= 0xffffff;
	uint8_t* p = writePage[a >> PAGE_SHIFT];
	if (p && (a & 0xffff) <= 0xfffc) {
		memcpy(p + (a & 0xffff), &v, 4);
	} else if (!(a & 1)) {
		wr16(a, (uint16_t) v);
		wr16(a + 2, (uint16_t) (v >> 16));
	} else {
		wr8(a, (uint8_t) v);
		wr16(a + 1, (uint16_t) (v >> 8));
		wr8(a + 3, (uint8_t) (v >> 24));
	}
}

static inline uint32_t in32(uint32_t p) {
	uint32_t const lo = portRead16(p);
	return lo | (uint32_t) portRead16(p + 2) << 16;
}

static inline void out32(uint32_t p, uint32_t v) {
	portWrite16(p, (uint16_t) v, 0xffff);
	portWrite16(p + 2, (uint16_t) (v >> 16), 0xffff);
}

// ---- The V60

// An instruction the V60 doesn't have stops the board for good, as MAME's fatal error stops its machine:
// the jump goes back to the frame's start, from wherever in the frame it comes (setting it costs every
// register that calls keep, so it is set once a frame, not in every slice of the V60's). It is GCC's own
// (which keeps only the frame, the stack and where to go back to) where there is one, and elsewhere one
// that leaves the signal mask alone (on some systems setjmp saves it, with a system call).
#if defined(__GNUC__) && !defined(__clang__)
static void* fatalJump[5];
#define FATAL_SET() __builtin_setjmp(fatalJump)
#define FATAL_JUMP() __builtin_longjmp(fatalJump, 1)
#elif defined(_WIN32)
static jmp_buf fatalJump;
#define FATAL_SET() setjmp(fatalJump)
#define FATAL_JUMP() longjmp(fatalJump, 1)
#else
static jmp_buf fatalJump;
#define FATAL_SET() _setjmp(fatalJump)
#define FATAL_JUMP() _longjmp(fatalJump, 1)
#endif

// (Out of line: GCC's jump may not be made from the function that set it, which inlining could make it.)
#if defined(__GNUC__)
__attribute__((noinline, cold, noreturn))
#endif
static void fatalStop(void) {
	FATAL_JUMP();
}

static FILE* traceFile;

static void traceLine(void);

#define V60_READ8(a) rd8(a)
#define V60_READ16(a) rd16(a)
#define V60_READ32(a) rd32(a)
#define V60_WRITE8(a, v) wr8((a), (uint8_t) (v))
#define V60_WRITE16(a, v) wr16((a), (uint16_t) (v))
#define V60_WRITE32(a, v) wr32((a), (uint32_t) (v))
#define V60_IN8(p) ((uint8_t) (portRead16((p) & ~1u) >> (((p) & 1) * 8)))
#define V60_IN16(p) portRead16(p)
#define V60_IN32(p) in32(p)
#define V60_OUT8(p, v) portWrite16((p) & ~1u, (uint16_t) ((uint8_t) (v) << (((p) & 1) * 8)), (uint16_t) (0xff << (((p) & 1) * 8)))
#define V60_OUT16(p, v) portWrite16((p), (uint16_t) (v), 0xffff)
#define V60_OUT32(p, v) out32((p), (uint32_t) (v))
#define V60_IRQ_VECTOR() irqVector()
#define V60_FATAL(...) \
	(snprintf(model1Counts.fatalText, sizeof(model1Counts.fatalText), __VA_ARGS__), fatalStop())
#define V60_HOOK() \
	do { \
		if (traceFile) \
			traceLine(); \
	} while (0)

#include "cpu/v60/v60.inc"

// One line per instruction: "T", the PC and PSW, R0 to R31 (R29 to R31 are AP, FP and SP) and the V60's
// clock ticks so far, as tools/mametrace.lua has MAME write them.
static void traceLine(void) {
	fprintf(traceFile, "T %08X %08X", PC, v60ReadPSW());
	for (int r = 0; r < 32; r++) {
		fprintf(traceFile, " %08X", v60.reg[r]);
	}
	fprintf(traceFile, " %llu\n", (unsigned long long) (m1.v60Total + (uint64_t) (int64_t) (runCycles - v60.icount)));
}

void model1Trace(FILE* file) {
	traceFile = file;
}

// ---- The TGP's buses (MAME's copro_*_map and copro_*_r/w)

// Its program (0x800 words) and the table ROM's 0x10000 words, read from the set at power-on (not state),
// and the data ROM (copro_data, which some sets don't have), read where it is.
static uint32_t tgpProgram[0x800];
static uint32_t coproTable[0x10000];
static bool tgpPresent;
static const uint8_t* coproData;
static uint32_t coproDataWords;
static FILE* tgpTraceFile;

static inline uint32_t le32(const uint8_t* p) {
	return (uint32_t) p[0] | (uint32_t) p[1] << 8 | (uint32_t) p[2] << 16 | (uint32_t) p[3] << 24;
}

// The data bus: its RAM, the input FIFO at 0x100 and the output FIFO at 0x400.
static uint32_t tgpDataRead(uint16_t a) {
	if (a < 0x100 || (a >= 0x200 && a < 0x400)) {
		return m1.tgpRam[a];
	}
	if (a == 0x100) {
		return fifoPop(&m1.fifoIn, false, &m1.v60Halt);
	}
	return 0;
}

static void tgpDataWrite(uint16_t a, uint32_t v) {
	if (a < 0x100 || (a >= 0x200 && a < 0x400)) {
		m1.tgpRam[a] = v;
	} else if (a == 0x400) {
		fifoPush(&m1.fifoOut, v, false, &m1.v60Halt);
	}
}

// The external bus: the shared RAM through four address registers (at 0x00, 0x08, 0x10 and 0x18, their
// data a word above), the table lookups (sine and cosine, arctangent, inverse, inverse square root) and
// the data ROM at 0x8000-0xffff, in banks of 0x8000 words.
// Page 4 (address bit 18) walks words four apart: one set keeps spheres there as X, Y, Z and radius and
// reads each in turn. That is MAME 0.289's fix of the set's collisions; 0.285 had page 4 move a word
// at a time in words 0x1000 up (its commit calls that a hack), which -mame285 does for traces.
static inline uint32_t* coproRamAt(int i) {
	if (model1Mame285 && (m1.coproAdr[i] & 0x40000)) {
		return &m1.coproRam[0x1000 | (m1.coproAdr[i] & 0x1fff)];
	}
	return &m1.coproRam[m1.coproAdr[i] & 0x1fff];
}

static inline void coproAdrStep(int i) {
	m1.coproAdr[i] += (m1.coproAdr[i] & 0x40000) && !model1Mame285 ? 4 : 1;
}

static uint32_t coproSincos(uint32_t offset) {
	uint32_t const ang = m1.sincosBase + offset * 0x4000;
	uint32_t index = ang & 0x3fff;
	if (ang & 0x4000) {
		index = 0x4000 - index < 0x3fff ? 0x4000 - index : 0x3fff;
	}
	uint32_t result = coproTable[index];
	if (ang & 0x8000) {
		result ^= 0x80000000;
	}
	return result;
}

static uint32_t coproInv(uint32_t offset) {
	uint32_t const index = ((m1.invBase >> 9) & 0x3ffe) | (offset & 1);
	uint32_t result = coproTable[index | 0x8000];
	uint8_t const bexp = (uint8_t) (m1.invBase >> 23);
	uint8_t const exp = (uint8_t) ((result >> 23) + (0x7f - bexp));
	result = (result & 0x807fffff) | (uint32_t) exp << 23;
	if (m1.invBase & 0x80000000) {
		result ^= 0x80000000;
	}
	return result;
}

static uint32_t coproIsqrt(uint32_t offset) {
	uint32_t const index = 0x2000 ^ (((m1.isqrtBase >> 10) & 0x3ffe) | (offset & 1));
	uint32_t result = coproTable[index | 0xc000];
	uint8_t const bexp = (m1.isqrtBase >> 24) & 0x7f;
	uint8_t const exp = (uint8_t) ((result >> 23) + (0x3f - bexp));
	result = (result & 0x807fffff) | (uint32_t) exp << 23;
	if (!(offset & 1)) {
		result &= 0x7fffffff;
	}
	return result;
}

static uint32_t coproAtan(void) {
	uint32_t idx = m1.atanBase[3] & 0xffff;
	if (idx & 0xc000) {
		idx = 0x3fff;
	}
	uint32_t result = coproTable[idx | 0x4000];
	// MAME: "Correct for table bug, it seems that the hardware does something equivalent somehow, or
	// maybe there are boards with updated opr roms".
	uint16_t const dt = (uint16_t) ((result >> 16) + result);
	if (dt & 0x001) {
		result -= (result & 0x00f) == 0x00e ? 0x00000001 : 0x00010000;
	}
	if (dt & 0x010) {
		result -= (result & 0x0f0) == 0x0e0 ? 0x00000010 : 0x00100000;
	}
	if (dt & 0x100) {
		result -= (result & 0xf00) == 0xe00 ? 0x00000100 : 0x01000000;
	}
	bool const s0 = (m1.atanBase[0] & 0x80000000) != 0;
	bool const s1 = (m1.atanBase[1] & 0x80000000) != 0;
	bool const s2 = (m1.atanBase[2] & 0x80000000) != 0;
	if (s0 ^ s1 ^ s2) {
		result >>= 16;
	}
	if (s2) {
		result += 0x4000;
	}
	if ((s0 && !s2) || (s1 && s2)) {
		result += 0x8000;
	}
	return result & 0xffff;
}

static uint32_t tgpIoRead(uint16_t a) {
	if (a >= 0x8000) {
		if (!coproData) {
			return 0;
		}
		uint32_t const index = ((m1.dataBase & ~0x7fffu) | (a - 0x8000u)) & (coproDataWords - 1);
		return le32(coproData + index * 4);
	}
	switch (a) {
	case 0x00: case 0x08: case 0x10: case 0x18:
		return m1.coproAdr[a >> 3];
	case 0x01: case 0x09: case 0x11: case 0x19: {
		uint32_t const v = *coproRamAt(a >> 3);
		coproAdrStep(a >> 3);
		return v;
	}
	case 0x20: case 0x21: case 0x22: case 0x23:
		return coproSincos(a - 0x20u);
	case 0x24: case 0x25: case 0x26: case 0x27:
		return coproAtan();
	case 0x28: case 0x29:
		return coproInv(a - 0x28u);
	case 0x2a: case 0x2b:
		return coproIsqrt(a - 0x2au);
	}
	return 0;
}

static void tgpIoWrite(uint16_t a, uint32_t v) {
	switch (a) {
	case 0x00: case 0x08: case 0x10: case 0x18:
		m1.coproAdr[a >> 3] = v;
		break;
	case 0x01: case 0x09: case 0x11: case 0x19:
		*coproRamAt(a >> 3) = v;
		coproAdrStep(a >> 3);
		break;
	case 0x20: case 0x21: case 0x22: case 0x23:
		m1.sincosBase = v;
		break;
	case 0x24: case 0x25: case 0x26: case 0x27:
		m1.atanBase[a - 0x24] = v;
		break;
	case 0x28: case 0x29:
		m1.invBase = v;
		break;
	case 0x2a: case 0x2b:
		m1.isqrtBase = v;
		break;
	case 0x2e:
		m1.dataBase = v;
		break;
	}
}

static void tgpTraceLine(void);

#define MB86233_FETCH(a) tgpProgram[(a) & 0x7ff]
#define MB86233_PROGRAM(a) ((a) < 0x800 ? tgpProgram[(a)] : 0u)
#define MB86233_DATA_READ(a) tgpDataRead(a)
#define MB86233_DATA_WRITE(a, v) tgpDataWrite((a), (v))
#define MB86233_IO_READ(a) tgpIoRead(a)
#define MB86233_IO_WRITE(a, v) tgpIoWrite((a), (v))
#define MB86233_HOOK() \
	do { \
		if (tgpTraceFile) \
			tgpTraceLine(); \
	} while (0)

#include "cpu/mb86233/mb86233.inc"

// One line per instruction: "G", the PC, ST, A, B, D, P, B0, B1, X0, X1, I0, I1, C0, C1, R and the TGP's
// cycles so far, as tools/mametrace.lua has MAME write them.
static void tgpTraceLine(void) {
	fprintf(tgpTraceFile, "G %04X %08X %08X %08X %08X %08X %04X %04X %04X %04X %04X %04X %02X %02X %02X %llu\n",
		tgp.pc, tgp.st, tgp.a, tgp.b, tgp.d, tgp.p, tgp.b0, tgp.b1, tgp.x0, tgp.x1, tgp.i0, tgp.i1, tgp.c0, tgp.c1,
		tgp.r, (unsigned long long) (m1.tgpTotal + (uint64_t) (int64_t) (runCycles - tgp.icount)));
}

void model1TraceTgp(FILE* file) {
	tgpTraceFile = file;
}

// ---- Running

void model1Power(void) {
	model2Active = false;
	drawWait();
	memset(&m1, 0, sizeof(m1));
	memset(&model1Counts, 0, sizeof(model1Counts));
	tgpPassTo = 0;
	fieldDrawn = false;
	// The battery-backed RAM starts all ones (MAME notes that at least one set depends on it), or as
	// the set's own default.
	const uint8_t* nvram = region(MDL_REGION_NVRAM, 0, sizeof(m1.ramA));
	if (nvram) {
		memcpy(m1.ramA, nvram, sizeof(m1.ramA));
	} else {
		memset(m1.ramA, 0xff, sizeof(m1.ramA));
	}
	m1.irqMask = 0xff;
	mapMemory();
	model1VideoPower();
	v60Power();
	// The TGP, its ROMs, and the board's time.
	mb86233Power();
	fifoReset(&m1.fifoIn);
	fifoReset(&m1.fifoOut);
	const struct MdlRegionData* program = &mdlGame.region[MDL_REGION_TGP_COPRO];
	const struct MdlRegionData* tables = &mdlGame.region[MDL_REGION_COPRO_TABLES];
	const struct MdlRegionData* data = &mdlGame.region[MDL_REGION_COPRO_DATA];
	memset(tgpProgram, 0, sizeof(tgpProgram));
	memset(coproTable, 0, sizeof(coproTable));
	tgpPresent = program->data != NULL;
	for (uint32_t i = 0; program->data && i < 0x800 && i * 4 + 4 <= program->size; i++) {
		tgpProgram[i] = le32(program->data + i * 4);
	}
	for (uint32_t i = 0; tables->data && i < 0x10000 && i * 4 + 4 <= tables->size; i++) {
		coproTable[i] = le32(tables->data + i * 4);
	}
	coproData = NULL;
	coproDataWords = 0;
	if (data->data && data->size >= 4 && !(data->size & (data->size - 1))) {
		coproData = data->data;
		coproDataWords = data->size / 4;
	}
	m1.v60Halt.at = m1.tgpHalt.at = m1.irqSyncAt = NEVER_AT;
	// MAME's screen starts at the top of its vertical blank, but its first blank begins a whole field in
	// (with the first vertical blank interrupt), and only a blank's beginning sets the time its end draws
	// the field: the first field is drawn a field and 40 lines in.
	m1.line = M1_VBLANK_LINE;
	m1.blankEnds = false;
	m1.lineAt = M1_LINE_UNITS;
	m1.edgeAt = M1_EDGE_UNITS;
	m1.timerAt[0] = m1.timerAt[1] = NEVER_AT;
	rareChanged();
	running = RUN_NONE;
	runCycles = 0;
	// The I/O board, of either kind, with the cabinet's controls at rest.
	struct Model1IoInputs* in = &model1ioInputs;
	memcpy(in->digital, mdlGame.set->digital, sizeof(in->digital));
	memcpy(in->analog, mdlGame.set->analog, sizeof(in->analog));
	in->buttons = 0x0f;
	memset(in->dsw, 0xff, sizeof(in->dsw));
	const struct MdlRegionData* bios = &mdlGame.region[MDL_REGION_IOBOARD_IOCPU];
	const struct MdlRegionData* eeprom = &mdlGame.region[MDL_REGION_IOBOARD_EEPROM];
	model1ioInstructions = 0;
	model1ioPower(mdlGame.set->features & MDL_IO2, mdlGame.set->features & MDL_R360, bios->data, bios->size, eeprom->data,
		eeprom->size, m1.dpram);
	// The one set with a tracker board for its headset, which isn't emulated: MAME 0.289 puts a pose in
	// the shared RAM at reset, the camera looking ahead (12868 a quarter turn), as the tracker would;
	// 0.285 doesn't. The look then goes in each field (headsetLook).
	if ((mdlGame.set->features & MDL_TRACKER) && !model1Mame285) {
		static const int16_t pose[6] = {0, 0, 0, 12868, 25736, 12868};
		for (int i = 0; i < 6; i++) {
			m1.dpram[0x80 + i * 2] = (uint8_t) pose[i];
			m1.dpram[0x81 + i * 2] = (uint8_t) ((uint16_t) pose[i] >> 8);
		}
	}
	// The link, in MAME's order: the chips made, the sound board reset (with its end of the link), then
	// the main board's end, then the main board's own reset holds its CTS low.
	i8251Lines[0] = (struct I8251Lines) {uartTxd, uartReadyLine, uartReadyLine};
	i8251Power(&m1.uart, 0);
	model1sndPower();
	i8251Reset(&m1.uart);
	i8251WriteCts(&m1.uart, 0);
	// The digital sound board, where there is one (made last).
	dsbPower();
}

// The headset's look (model1.h) into the shared RAM, at the start of each field, over the pose's yaw and
// pitch (the words at 0x86 and 0x8a): as MAME's pull request 17027 has it, up to about 35 degrees each
// way of ahead (the set turns 25736 units through 180 degrees); centred, the pose put there at reset.
static void headsetLook(void) {
	int const yaw = 12868 + ((int) model1Headset[0] - 0x80) * 5000 / 128;
	int const pitch = 12868 + ((int) model1Headset[1] - 0x80) * 5000 / 128;
	m1.dpram[0x86] = (uint8_t) yaw;
	m1.dpram[0x87] = (uint8_t) (yaw >> 8);
	m1.dpram[0x8a] = (uint8_t) pitch;
	m1.dpram[0x8b] = (uint8_t) (pitch >> 8);
}

// The V60's cycles; the cycles it ran.
static OUT_OF_LINE int32_t v60RunCycles(int32_t cycles) {
	running = RUN_V60;
	runCycles = cycles;
	v60.icount = 0;
	v60Run(cycles);
	running = RUN_NONE;
	return runCycles - v60.icount;
}

// The V60's part of a slice: to the target, or (halted) letting the time pass. It returns the slice's end,
// the target or where it stopped short of it.
static uint64_t runV60(uint64_t target) {
	uint64_t const local = m1.v60Total * M1_V60_UNITS;
	if (target < local + M1_V60_UNITS) {
		return target;
	}
	int32_t const cycles = (int32_t) ((target - local) / M1_V60_UNITS);
	int32_t ran = cycles;
	if (!m1.v60Halted && !m1.stopped) {
		ran = v60RunCycles(cycles);
		model1Counts.instructions += (uint64_t) ran / 8;
	} else if (m1.v60Halted) {
		model1Counts.v60Halted += (uint64_t) ran;
	}
	m1.v60Total += (uint64_t) ran;
	uint64_t const now = m1.v60Total * M1_V60_UNITS;
	if (now < target) {
		return now > m1.time ? now : m1.time;
	}
	return target;
}

// The TGP's cycles; the cycles it ran. (Out of line, as the TGP is halted most of the time: its part of a
// slice is then only its time.)
static OUT_OF_LINE int32_t tgpRunCycles(int32_t cycles) {
	running = RUN_TGP;
	runCycles = cycles;
	tgp.icount = cycles;
	mb86233Run();
	running = RUN_NONE;
	return runCycles - tgp.icount;
}

// A halted TGP's part (or an absent one's): its cycles let pass, to the target. Its slices one by one or
// all at once come to the same count (it reaches the target's last whole cycle, or stays where it ran past
// it), so where the slice's end is known without it (runSliceCpus) it waits, until the TGP's count is next
// needed (tgpPassTo).
static void tgpPass(uint64_t target) {
	int64_t const left = tgpFineTo(target, m1.tgpTotal);
	if (left >= M1_TGP_FINE) {
		uint64_t const n = (uint64_t) left / M1_TGP_FINE;
		model1Counts.tgpHalted += n;
		m1.tgpTotal += n;
	}
}

static inline void tgpCatchUp(void) {
	if (tgpPassTo) {
		tgpPass(tgpPassTo);
		tgpPassTo = 0;
	}
}

// The TGP's part, the same way, with its cycle as MAME's scheduler has it. A target it ends short of goes
// back to its time rounded down, which brings the same cycles for the V60, whose time is whole units.
static uint64_t runTgp(uint64_t target) {
	tgpCatchUp();
	int64_t const left = tgpFineTo(target, m1.tgpTotal);
	if (left < M1_TGP_FINE) {
		return target;
	}
	int32_t const cycles = (int32_t) ((uint64_t) left / M1_TGP_FINE);
	int32_t ran = cycles;
	if (!m1.tgpHalted && tgpPresent) {
		ran = tgpRunCycles(cycles);
		model1Counts.tgpCycles += (uint64_t) ran;
	} else {
		model1Counts.tgpHalted += (uint64_t) ran;
	}
	m1.tgpTotal += (uint64_t) ran;
	// (What is left is tgpFineTo(target, m1.tgpTotal), less the cycles run.)
	if (left - (int64_t) ran * M1_TGP_FINE > 0) {
		uint64_t const now = tgpUnits(m1.tgpTotal);
		return now > m1.time ? now : m1.time;
	}
	return target;
}

static bool frameDone;

static inline uint64_t earliest(uint64_t a, uint64_t b) {
	return a < b ? a : b;
}

// The board's next event: the link's clock's next edge (every 80 units: it runs at 500 kHz), a line, a
// timer, or a sync due.
static uint64_t rareEventAt(void) {
	if (rareStale) {
		uint64_t at = NEVER_AT;
		for (int i = 0; i < 2; i++) {
			if (m1.timerPeriod[i]) {
				at = earliest(at, m1.timerAt[i]);
			}
		}
		at = earliest(at, m1.fifoIn.syncEmptyAt);
		at = earliest(at, m1.fifoIn.syncFullAt);
		at = earliest(at, m1.fifoOut.syncEmptyAt);
		at = earliest(at, m1.fifoOut.syncFullAt);
		at = earliest(at, m1.v60Halt.at);
		at = earliest(at, m1.tgpHalt.at);
		at = earliest(at, m1.irqSyncAt);
		rareAt = at;
		rareStale = false;
	}
	return rareAt;
}

static uint64_t nextEventAt(void) {
	return earliest(earliest(m1.edgeAt, m1.lineAt), rareEventAt());
}

// ---- The drawing, here or on a thread of its own

// On its thread the drawing works from a copy of what it reads, made as the field is drawn (with the
// list control register's change made first), while the board runs on: drawPages' pages in their order
// (only those written since the last copy are copied again), and the list control register.
static uint8_t drawCopy[DRAW_PAGES << PAGE_SHIFT];
static uint16_t drawCopyCtl[2];
static struct Model1VideoRam drawRam;

static void drawJob(void) {
	model1VideoRender(&drawRam, mdlVideo);
}

void model1SetDrawing(int lines, bool thread) {
	drawWait();
	drawPagesOpen();
	frameLines = lines > 0 && lines < M1_LINES ? lines : 0;
	if (thread) {
		drawThreaded = mdlThreadStart(MDL_THREAD_DRAW);
	} else {
		mdlThreadStop(MDL_THREAD_DRAW);
		drawThreaded = false;
	}
}

static void renderField(void) {
	model1VideoSelectList(m1.listctl);
	const struct MdlRegionData* poly = &mdlGame.region[MDL_REGION_POLYGONS];
	struct Model1VideoRam ram = {
		.tile = m1.tile,
		.chars = m1.chars,
		.palette = m1.palette,
		.colorXlat = m1.colorXlat,
		.list = {m1.list[0], m1.list[1]},
		.listctl = m1.listctl,
		.polyRom = poly->data,
		.polyRomSize = poly->data ? poly->size : 0,
		.frame = m1.frame,
	};
	if (!drawThreaded) {
		model1VideoRender(&ram, mdlVideo);
		return;
	}
	_Static_assert(sizeof(m1.list) == 2 << PAGE_SHIFT && sizeof(m1.tile) == 1 << PAGE_SHIFT &&
			sizeof(m1.chars) == 8 << PAGE_SHIFT && sizeof(m1.palette) == 1 << PAGE_SHIFT &&
			sizeof(m1.colorXlat) == 1 << PAGE_SHIFT,
		"drawPages: the drawing's memory, page by page");
	for (int i = 0; i < DRAW_PAGES; i++) {
		if (drawDirty >> i & 1) {
			uint32_t const page = drawPages[i];
			memcpy(drawCopy + (i << PAGE_SHIFT), readPage[page], 1 << PAGE_SHIFT);
			writePage[page] = NULL;
			guardOf[page] = (int8_t) i;
		}
	}
	drawDirty = 0;
	memcpy(drawCopyCtl, m1.listctl, sizeof(m1.listctl));
	ram.list[0] = drawCopy;
	ram.list[1] = drawCopy + (1 << PAGE_SHIFT);
	ram.tile = drawCopy + (2 << PAGE_SHIFT);
	ram.chars = drawCopy + (3 << PAGE_SHIFT);
	ram.palette = drawCopy + (11 << PAGE_SHIFT);
	ram.colorXlat = drawCopy + (12 << PAGE_SHIFT);
	ram.listctl = drawCopyCtl;
	drawRam = ram;
	mdlThreadRun(MDL_THREAD_DRAW, drawJob);
}

// What is due when a slice ends: the board's events (MAME's timers), then the syncs. Each slice ends at an
// edge of the link's clock, so the edge is here and the rest, far rarer, out of line: it keeps the slice's
// own path short. (The timers and the syncs are among the rarer events: none is due before rareEventAt.)
// (Not marked cold: the compiler would take what only they call, the drawing, as cold too.)
static OUT_OF_LINE void runTimers(uint64_t now);
static OUT_OF_LINE void runLine(void);
static OUT_OF_LINE void runSyncs(uint64_t now);

// (Out of line itself, as one copy that takes in the chips' edges, where its callers would each call them.)
static OUT_OF_LINE void runEvents(void) {
	uint64_t const now = m1.time;
	if (rareEventAt() <= now) {
		runTimers(now);
	}
	if (m1.edgeAt <= now) {
		// The link's clocks (the sound board's first, as MAME made them): TxC then RxC on each chip. Each
		// sends a bit on a falling edge and samples one on a rising edge.
		// The digital sound board, last in MAME's order of processors and of the link's clocks, runs its
		// part of the slice first, then takes the edge after the others.
		int const level = (int) ((m1.edgeAt / M1_EDGE_UNITS) & 1);
		dsbRunTo(m1.edgeAt);
		m1.edgeAt += M1_EDGE_UNITS;
		model1sndEdge(level);
		i8251Txc(&m1.uart, level);
		i8251Rxc(&m1.uart, level);
		dsbEdge(level);
	}
	if (m1.lineAt <= now) {
		runLine();
	}
	if (rareEventAt() <= now) {
		runSyncs(now);
	}
}

static void runTimers(uint64_t now) {
	for (int i = 0; i < 2 && rareEventAt() <= now; i++) {
		if (m1.timerPeriod[i] && m1.timerAt[i] <= now) {
			if (!(m1.irqMask & 1)) {
				irqRaise(0);
			}
			m1.timerAt[i] += (uint64_t) 0x800 * m1.timerPeriod[i] * M1_V60_UNITS;
			rareChanged();
		}
	}
}

// A line's end: the field drawn at the end of the vertical blank, which begins at M1_VBLANK_LINE with its
// interrupt.
static void runLine(void) {
	m1.lineAt += M1_LINE_UNITS;
	if (++m1.line == M1_LINES) {
		m1.line = 0;
	}
	if (m1.line == 0 && m1.blankEnds) {
		// MAME draws the field when the vertical blank ends, before the field's number goes up.
		m1.blankEnds = false;
		renderField();
		m1.frame++;
		model1Counts.pc = PC;
		fieldDrawn = true;
	}
	if (fieldDrawn && m1.line == frameLines) {
		fieldDrawn = false;
		frameDone = true;
	}
	if (m1.line == 0 && (mdlGame.set->features & MDL_TRACKER) && !model1Mame285) {
		headsetLook();
	}
	if (m1.line == M1_VBLANK_LINE) {
		m1.blankEnds = true;
		// MAME 0.285 raises it whatever the mask holds, as it does its sound interrupt.
		if (!(m1.irqMask & 2) || model1Mame285) {
			irqRaise(1);
		}
		// MAME's end_frame: the display lists swap every other field when bit 2 says so.
		if ((m1.listctl[0] & 4) && (m1.frame & 1)) {
			m1.listctl[0] ^= 0x40;
		}
	} else if (m1.line == M1_VBLANK_LINE / 2 && model1Mame285) {
		// MAME 0.285's sound interrupt, unmasked: level 0 for one set by its own name (not its
		// clones'), level 3 for the rest.
		irqRaise(mdlGame.set->name == 0xf33db1e4 ? 0 : 3);
	}
}

// The syncs, until none is due (a FIFO's check can ask for a halt, due at once).
static void runSyncs(uint64_t now) {
	for (bool again = true; again;) {
		again = false;
		if (m1.fifoIn.syncEmptyAt <= now) {
			fifoSyncEmpty(&m1.fifoIn, &m1.tgpHalt);
			again = true;
		}
		if (m1.fifoIn.syncFullAt <= now) {
			fifoSyncFull(&m1.fifoIn, &m1.v60Halt);
			again = true;
		}
		if (m1.fifoOut.syncEmptyAt <= now) {
			fifoSyncEmpty(&m1.fifoOut, &m1.v60Halt);
			again = true;
		}
		if (m1.fifoOut.syncFullAt <= now) {
			fifoSyncFull(&m1.fifoOut, &m1.tgpHalt);
			again = true;
		}
		if (m1.v60Halt.at <= now) {
			m1.v60Halted = m1.v60Halt.state;
			m1.v60Halt.at = NEVER_AT;
			rareChanged();
			again = true;
		}
		if (m1.tgpHalt.at <= now) {
			m1.tgpHalted = m1.tgpHalt.state;
			m1.tgpHalt.at = NEVER_AT;
			rareChanged();
			again = true;
		}
		if (m1.irqSyncAt <= now) {
			m1.irqSyncAt = NEVER_AT;
			rareChanged();
			for (int i = 0; i < m1.irqQueued; i++) {
				v60SetIrq(m1.irqQueue[i]);
			}
			m1.irqQueued = 0;
		}
	}
}

// A slice runs in two parts: the V60 and the TGP up to the board's next event (or a sync), then what is
// due at its end. The I/O board's Z80 and the sound board's 68000 come after them in MAME's order; here
// they lead, each an instruction at a time, and have the board catch up: the Z80 needs the V60 to have run
// the slice that holds each of its accesses (it sees the V60 through the RAM they share), and the 68000
// needs the board's events done up to each of its instructions and accesses, and none after (it sees the
// link's clock and the main board's end of the link). So a slice's events wait until the 68000 has passed
// them.
static void runSliceCpus(void) {
	uint64_t const end = nextEventAt();
	headAt = end;
	// MAME runs the processors in its order, the V60 then the TGP, but a halted one after those that
	// aren't (its list of them puts a suspended one at the end).
	uint64_t target;
	if (m1.v60Halted && !m1.tgpHalted) {
		target = runV60(runTgp(end));
	} else {
		target = runV60(end);
		// The commonest slice: the V60 to the event, with no sync asked for, and the TGP halted. The
		// slice ends at the event whatever the TGP's cycle (the V60 is less than one of its own short, and
		// the TGP is less than one short or past it: see below), so the TGP's part waits.
		if (target == end && headAt == end && (m1.tgpHalted || !tgpPresent) && nextEventAt() == end) {
			tgpPassTo = end;
			m1.cpuAt = end;
			m1.eventsWaiting = true;
			return;
		}
		target = runTgp(target);
	}
	// MAME pulls the slice back to where the TGP's last whole cycle ended (most slices: a cycle is
	// 5.9999997 units), and its next slice, up to the event, then runs neither processor. With no sync
	// asked for and the V60 and the TGP each less than a cycle short of the event, that empty slice is taken
	// with this one: nothing else sees the board's time between (the other boards reach it only through
	// model1SyncTo and model1SyncEvents, which run on to the same place).
	if (target < end && headAt == end && nextEventAt() == end && m1.v60Total * M1_V60_UNITS + M1_V60_UNITS > end &&
		tgpFineTo(end, m1.tgpTotal) < M1_TGP_FINE) {
		target = end;
	}
	m1.cpuAt = target;
	m1.eventsWaiting = true;
}

static void runSliceEvents(void) {
	m1.time = m1.cpuAt;
	m1.eventsWaiting = false;
	runEvents();
}

void model1SyncTo(uint64_t time) {
	if (model2Active) {
		model2SyncTo(time);
		return;
	}
	while (m1.cpuAt <= time) {
		if (!m1.eventsWaiting) {
			runSliceCpus();
		} else if (model1sndRunning() && model1sndTime() < m1.cpuAt) {
			model1sndStep();
		} else {
			runSliceEvents();
		}
	}
}

void model1SyncEvents(uint64_t time) {
	if (model2Active) {
		model2SyncEvents(time);
		return;
	}
	for (;;) {
		if (m1.eventsWaiting) {
			if (m1.cpuAt > time) {
				return;
			}
			runSliceEvents();
		} else {
			if (nextEventAt() > time) {
				return;
			}
			runSliceCpus();
		}
	}
}

// ---- What is kept with the power off

_Static_assert(M1_NVRAM_BYTES == sizeof(m1.ramA) + M1IO_EEPROM_BYTES, "the kept memory's size");

void model1NvramSave(uint8_t* data) {
	memcpy(data, m1.ramA, sizeof(m1.ramA));
	model1ioEepromSave(data + sizeof(m1.ramA));
}

void model1NvramLoad(const uint8_t* data) {
	memcpy(m1.ramA, data, sizeof(m1.ramA));
	model1ioEepromLoad(data + sizeof(m1.ramA));
}

// ---- Save states

enum { STATE_PARTS = 5 };

static void stateSizes(uint32_t sizes[STATE_PARTS]) {
	sizes[0] = (uint32_t) sizeof(m1);
	sizes[1] = (uint32_t) model1VideoStateSize();
	sizes[2] = (uint32_t) model1ioStateSize();
	sizes[3] = (uint32_t) model1sndStateSize();
	sizes[4] = (uint32_t) dsbStateSize();
}

size_t model1StateSize(void) {
	uint32_t sizes[STATE_PARTS];
	stateSizes(sizes);
	return sizeof(sizes) + (size_t) sizes[0] + sizes[1] + sizes[2] + sizes[3] + sizes[4];
}

void model1StateSave(void* data) {
	drawWait();
	uint32_t sizes[STATE_PARTS];
	stateSizes(sizes);
	uint8_t* p = data;
	memcpy(p, sizes, sizeof(sizes));
	p += sizeof(sizes);
	memcpy(p, &m1, sizeof(m1));
	p += sizes[0];
	model1VideoStateSave(p);
	p += sizes[1];
	model1ioStateSave(p);
	p += sizes[2];
	model1sndStateSave(p);
	p += sizes[3];
	dsbStateSave(p);
}

bool model1StateLoad(const void* data, size_t size) {
	drawWait();
	uint32_t sizes[STATE_PARTS], saved[STATE_PARTS];
	stateSizes(sizes);
	if (size < model1StateSize()) {
		return false;
	}
	const uint8_t* p = data;
	memcpy(saved, p, sizeof(saved));
	if (memcmp(saved, sizes, sizeof(sizes))) {
		return false;
	}
	p += sizeof(sizes);
	memcpy(&m1, p, sizeof(m1));
	p += sizes[0];
	model1VideoStateLoad(p);
	p += sizes[1];
	model1ioStateLoad(p);
	p += sizes[2];
	model1sndStateLoad(p);
	p += sizes[3];
	dsbStateLoad(p);
	// What isn't state: the memory map's bank, and a slice's bookkeeping (none runs between frames).
	mapBank();
	running = RUN_NONE;
	runCycles = 0;
	headAt = NEVER_AT;
	tgpPassTo = 0;
	fieldDrawn = false;
	drawDirty = DRAW_ALL;
	rareChanged();
	return true;
}

static OUT_OF_LINE void runFrame(void) {
	while (!frameDone) {
		bool const io = model1ioRunning(), snd = model1sndRunning();
		if (io && (!snd || model1ioTime() <= model1sndTime())) {
			// The V60 runs the slice the Z80 has reached, then the Z80 an instruction.
			model1SyncTo(model1ioTime());
			if (!frameDone) {
				model1ioStep();
			}
		} else if (snd) {
			model1sndStep();  // it has the board catch up first
		} else if (m1.eventsWaiting) {
			runSliceEvents();
		} else {
			runSliceCpus();
		}
	}
}

bool model1Stopped(void) {
	return m1.stopped;
}

void model1RunFrame(void) {
	if (m1.stopped) {
		return;
	}
	frameDone = false;
	if (FATAL_SET()) {
		// What was running stops where it was, the frame unfinished.
		m1.stopped = true;
		model1Counts.fatal++;
		running = RUN_NONE;
		tgpCatchUp();
		drawWait();
		return;
	}
	runFrame();
	drawWait();
	tgpCatchUp();
}
