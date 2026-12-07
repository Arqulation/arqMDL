/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * The memory map, interrupts and coprocessor interface follow MAME 0.289's model1.cpp and model1_m.cpp
 * (BSD-3-Clause, copyright Olivier Galibert); see LICENSES/BSD-3-Clause-MAME.txt. */

#include "model1.h"
#include "model1io.h"

#include "cpu/v60/v60.h"
#include "mdl.h"

#include <setjmp.h>
#include <string.h>

struct Model1Counts model1Counts;
bool model1Mame285;

// A 16-entry FIFO of words, as the coprocessor's two are.
struct Fifo {
	uint32_t data[16];
	uint8_t head, count;
};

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

	// The coprocessor interface: its RAM, read and written by the V60 through an address register
	// (MAME's v60_copro_ram_*), and its FIFOs.
	uint32_t coproRam[0x2000];
	uint16_t coproRamAdr;
	uint16_t coproRamLatch[2];
	uint32_t fifoReadLatch, fifoWriteLatch;
	struct Fifo fifoIn, fifoOut;

	// The glue: interrupts, the data ROM bank, the two timers.
	uint8_t irqStatus, lastIrq, irqMask;
	uint8_t bank;
	uint16_t timerMode, timerPeriod[2], timerVal[2];
	int64_t timerLeft[2];  // ticks until each fires (when its period isn't 0)

	// The serial link to the sound board: a uPD71051 (MAME's i8251).
	struct {
		uint8_t mode, command, status, next, txData, factor;
		uint8_t shiftBits;  // bits of a byte still being sent
		uint8_t shiftData;
		int32_t clockLeft;  // ticks to the next bit time
	} uart;

	// Where the field is, and the V60's clock ticks since power-on.
	int line;
	int32_t lineLeft;  // ticks to the next line
	uint64_t frame;
	uint64_t time;
	uint64_t v60Given;  // ticks given to the V60 to run: less its icount, the ticks it has run
	bool stopped;  // at an instruction the V60 doesn't have
} m1;

#define v60 (m1.cpu)

// ---- The memory map

// 64 KB pages over the V60's 24-bit address space: a page that is memory points at it; NULL pages
// are the board's registers (or nothing).
enum { PAGE_SHIFT = 16, PAGES = 1 << (24 - PAGE_SHIFT) };
static uint8_t* readPage[PAGES];
static uint8_t* writePage[PAGES];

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

// ---- The FIFOs

static bool fifoPush(struct Fifo* f, uint32_t v) {
	if (f->count == 16) {
		return false;
	}
	f->data[(f->head + f->count) & 15] = v;
	f->count++;
	return true;
}

static bool fifoPop(struct Fifo* f, uint32_t* v) {
	if (!f->count) {
		return false;
	}
	*v = f->data[f->head];
	f->head = (f->head + 1) & 15;
	f->count--;
	return true;
}

// ---- Interrupts (MAME's irq_raise, irq_callback, irq_control_w)

static void v60SetIrq(int state);
static void v60Stall(void);

static void irqRaise(int level) {
	m1.irqStatus |= (uint8_t) (1 << level);
	v60SetIrq(V60_LINE_ASSERT);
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
		v60SetIrq(V60_LINE_CLEAR);
	} else if (data == 0x20) {
		m1.irqStatus &= (uint8_t) ~(1 << m1.lastIrq);
		if (!m1.irqStatus) {
			v60SetIrq(V60_LINE_CLEAR);
		}
	}
}

// ---- The serial link (MAME's i8251, at the byte level; the sound board isn't there yet)

enum { UART_TX_READY = 0x01, UART_RX_READY = 0x02, UART_TX_EMPTY = 0x04 };
enum { UART_NEXT_MODE, UART_NEXT_SYNC1, UART_NEXT_SYNC2, UART_NEXT_COMMAND };

static void uartReset(void) {
	m1.uart.next = UART_NEXT_MODE;
	m1.uart.status = UART_TX_EMPTY | UART_TX_READY;
	m1.uart.command = 0;
	m1.uart.factor = 1;
	m1.uart.shiftBits = 0;
}

static bool uartTxReady(void) {
	return (m1.uart.command & 1) && (m1.uart.status & UART_TX_READY);
}

static bool uartRxReady(void) {
	return (m1.uart.command & 4) && (m1.uart.status & UART_RX_READY);
}

// MAME's sound_ready_w: level 3 while the link can take or give a byte.
static void soundReady(void) {
	if ((uartTxReady() || uartRxReady()) && !(m1.irqMask & 8)) {
		irqRaise(3);
	}
}

static void uartStartTx(void) {
	// A start bit, the data bits, the parity bit and the stop bits (1.5 counted as 2).
	uint8_t const mode = m1.uart.mode;
	m1.uart.shiftBits = (uint8_t) (1 + 5 + ((mode >> 2) & 3) + ((mode >> 4) & 1) + ((mode >> 6) >= 2 ? 2 : 1));
	m1.uart.shiftData = m1.uart.txData;
	m1.uart.status &= (uint8_t) ~UART_TX_EMPTY;
	m1.uart.status |= UART_TX_READY;
}

// A bit time: the transmitter takes the next byte or goes empty, and sends a bit.
static void uartBit(void) {
	if (!m1.uart.shiftBits) {
		if (!(m1.uart.status & UART_TX_READY) && (m1.uart.command & 1)) {
			uartStartTx();
		} else {
			m1.uart.status |= UART_TX_EMPTY;
		}
		// MAME 0.285 raises level 3 only when the link's registers are written (as its traces show).
		if (!model1Mame285) {
			soundReady();
		}
	}
	if (m1.uart.shiftBits && !--m1.uart.shiftBits) {
		model1Counts.soundBytes++;
	}
}

static uint8_t uartRead(int offset) {
	if (offset) {
		return (uint8_t) (0x80 | m1.uart.status);  // DSR (bit 7) isn't driven: MAME's default
	}
	m1.uart.status &= (uint8_t) ~UART_RX_READY;
	return 0;
}

static void uartWrite(int offset, uint8_t data) {
	if (!offset) {
		m1.uart.txData = data;
		m1.uart.status &= (uint8_t) ~UART_TX_READY;
		if ((m1.uart.command & 1) && (m1.uart.status & (UART_TX_EMPTY | UART_TX_READY)) == UART_TX_EMPTY) {
			uartStartTx();
		}
		soundReady();
		return;
	}
	switch (m1.uart.next) {
	case UART_NEXT_MODE:
		m1.uart.mode = data;
		m1.uart.factor = (data & 3) == 2 ? 16 : (data & 3) == 3 ? 64 : 1;
		m1.uart.next = (data & 3) ? UART_NEXT_COMMAND : UART_NEXT_SYNC1;
		break;
	case UART_NEXT_SYNC1:
		m1.uart.next = (m1.uart.mode & 0x80) ? UART_NEXT_COMMAND : UART_NEXT_SYNC2;
		break;
	case UART_NEXT_SYNC2:
		m1.uart.next = UART_NEXT_COMMAND;
		break;
	default:
		m1.uart.command = data;
		if (data & 0x40) {
			uartReset();
		} else if (data & 0x10) {
			m1.uart.status &= (uint8_t) ~0x38;
		}
		soundReady();
		break;
	}
}

// ---- The timers (MAME's timer_r and timer_period_w): a period counts 0x800 ticks

// How far the V60 is into the slice it is running: the time of what it reads or writes now.
static int64_t v60IntoSlice(void) {
	return (int64_t) (m1.v60Given - (uint64_t) (int64_t) v60.icount - m1.time);
}

static uint16_t timerRead(int i) {
	if (m1.timerPeriod[i]) {
		m1.timerVal[i] = (uint16_t) ((m1.timerLeft[i] - v60IntoSlice()) / 0x800);
	}
	return m1.timerVal[i];
}

// A timer counts from when the V60 writes its period. (timerLeft counts from the start of the slice.)
// MAME 0.285 has no timers: they came with 0.289's readable mask.
static void timerSetPeriod(int i, uint16_t period) {
	if (model1Mame285) {
		return;
	}
	m1.timerPeriod[i] = period;
	m1.timerLeft[i] = (int64_t) 0x800 * period + v60IntoSlice();
}

// ---- The board's registers

static uint16_t ioRead16(uint32_t a) {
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
		return a < 0xc40004 ? uartRead((a >> 1) & 1) : 0;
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
			if (!fifoPop(&m1.fifoOut, &m1.fifoReadLatch)) {
				model1Counts.fifoEmptyReads++;
				v60Stall();
			}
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
			if (!fifoPush(&m1.fifoIn, m1.fifoWriteLatch)) {
				model1Counts.fifoFullWrites++;
			}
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
				soundReady();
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
	return (p >> 16) >= 0xd0 && (p >> 16) <= 0xdd ? ioRead16(p & ~1u) : 0;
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
	return (uint8_t) (ioRead16(a & ~1u) >> ((a & 1) * 8));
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
		return ioRead16(a);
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

static jmp_buf fatalJump;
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
	(snprintf(model1Counts.fatalText, sizeof(model1Counts.fatalText), __VA_ARGS__), longjmp(fatalJump, 1))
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
	fprintf(traceFile, " %llu\n", (unsigned long long) (m1.v60Given - (uint64_t) (int64_t) v60.icount));
}

void model1Trace(FILE* file) {
	traceFile = file;
}

// ---- Running

void model1Power(void) {
	memset(&m1, 0, sizeof(m1));
	memset(&model1Counts, 0, sizeof(model1Counts));
	// The battery-backed RAM starts all ones (MAME: "vf (at least) depends on default being
	// 1-filled"), or as the set's own default.
	const uint8_t* nvram = region(MDL_REGION_NVRAM, 0, sizeof(m1.ramA));
	if (nvram) {
		memcpy(m1.ramA, nvram, sizeof(m1.ramA));
	} else {
		memset(m1.ramA, 0xff, sizeof(m1.ramA));
	}
	m1.irqMask = 0xff;
	m1.lineLeft = M1_LINE_TICKS;
	uartReset();
	mapMemory();
	v60Power();
	// The I/O board, with the cabinet's controls at rest. The second kind (MDL_IO2) isn't emulated yet.
	struct Model1IoInputs* in = &model1ioInputs;
	memcpy(in->digital, mdlGame.set->digital, sizeof(in->digital));
	memcpy(in->analog, mdlGame.set->analog, sizeof(in->analog));
	in->buttons = 0x0f;
	memset(in->dsw, 0xff, sizeof(in->dsw));
	const struct MdlRegionData* bios = &mdlGame.region[MDL_REGION_IOBOARD_IOCPU];
	const struct MdlRegionData* eeprom = &mdlGame.region[MDL_REGION_IOBOARD_EEPROM];
	model1ioInstructions = 0;
	model1ioPower(mdlGame.set->features & MDL_IO2 ? NULL : bios->data, bios->size, eeprom->data, eeprom->size, m1.dpram);
}

// Runs the V60 for a slice of ticks; an instruction it doesn't have stops it for good.
static void v60Slice(int32_t slice) {
	if (setjmp(fatalJump)) {
		m1.stopped = true;
		model1Counts.fatal++;
		return;
	}
	int32_t const before = v60.icount + slice;
	m1.v60Given += (uint64_t) slice;
	v60Run(slice);
	model1Counts.instructions += (uint64_t) (before - v60.icount) / 8;
}

// The board runs a slice at a time: the V60 first, to the slice's end, then the I/O board's Z80 within
// it, as MAME's timeslices run them. A slice ends at each of the board's events (the two timers, the
// serial link's bit times, the start of each line) and at each edge of the link's 500 kHz clock, every
// 16 ticks. So the Z80 sees what the V60 wrote in a slice in that slice, and the V60 what the Z80 wrote
// in the slices before.
//
// The Z80 is run an instruction at a time and leads: the V60 runs a slice when the Z80 reaches it. MAME
// leaves a Z80 instruction partway at the end of a slice and goes on with it in the next, so each of its
// accesses happens in the slice that holds its own clock; here an instruction is run whole, and when one
// of its accesses to the I/O controller falls past the slices the V60 has run (model1SyncTo), the V60 is
// run on to it first. The I/O controller is all the Z80 shares with the V60, so it sees what it would.
enum { EDGE_TICKS = 16 };

static bool frameDone;

// The next slice: the V60 runs it, then the events at its end.
static void runSlice(void) {
	int32_t slice = EDGE_TICKS - (int32_t) (m1.time % EDGE_TICKS);
	if (m1.lineLeft < slice) {
		slice = m1.lineLeft;
	}
	for (int i = 0; i < 2; i++) {
		if (m1.timerPeriod[i] && m1.timerLeft[i] < slice) {
			slice = (int32_t) (m1.timerLeft[i] > 0 ? m1.timerLeft[i] : 1);
		}
	}
	if (m1.uart.clockLeft < slice) {
		slice = m1.uart.clockLeft > 0 ? m1.uart.clockLeft : 1;
	}
	if (!m1.stopped) {
		v60Slice(slice);
	}
	m1.time += (uint64_t) slice;
	for (int i = 0; i < 2; i++) {
		if (m1.timerPeriod[i] && (m1.timerLeft[i] -= slice) <= 0) {
			if (!(m1.irqMask & 1)) {
				irqRaise(0);
			}
			m1.timerLeft[i] += (int64_t) 0x800 * m1.timerPeriod[i];
		}
	}
	if ((m1.uart.clockLeft -= slice) <= 0) {
		m1.uart.clockLeft += 32 * m1.uart.factor;  // the link's clock is 500 kHz
		uartBit();
	}
	if ((m1.lineLeft -= slice) == 0) {
		m1.lineLeft = M1_LINE_TICKS;
		if (++m1.line == M1_LINES) {
			m1.line = 0;
			m1.frame++;
			model1Counts.pc = PC;
			frameDone = true;
		}
		if (m1.line == M1_VBLANK_LINE) {
			if (!(m1.irqMask & 2)) {
				irqRaise(1);
			}
			// MAME's end_frame: the display lists swap every other field when bit 2 says so.
			if ((m1.listctl[0] & 4) && (m1.frame & 1)) {
				m1.listctl[0] ^= 0x40;
			}
		}
	}
}

void model1SyncTo(uint64_t ticks) {
	while (m1.time <= ticks) {
		runSlice();
	}
}

void model1RunFrame(void) {
	frameDone = false;
	while (!frameDone) {
		if (model1ioRunning()) {
			// The V60 runs the slice the Z80 has reached, then the Z80 an instruction.
			model1SyncTo(model1ioTime());
			if (!frameDone) {
				model1ioStep();
			}
		} else {
			runSlice();
		}
	}
}
