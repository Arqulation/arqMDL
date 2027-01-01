/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * The memory map, interrupts, timers and coprocessor interface follow MAME 0.289's model2.cpp and
 * m2comm.cpp (BSD-3-Clause, copyright R. Belmont, Olivier Galibert, ElSemi, Angelo Salese and others),
 * the FIFOs its gen_fifo.cpp (copyright Olivier Galibert) and the scheduling its emu/schedule.cpp
 * (copyright Aaron Giles); see LICENSES/BSD-3-Clause-MAME.txt. */

// The original Model 2 board, run as MAME 0.289 runs it, so that a trace of it can be compared with
// MAME's instruction for instruction (tools/tracecmp.py). Where Sega's board is known to do otherwise
// (docs/OPEN-QUESTIONS.md), that is noted where it falls.
//
// It is Model 1's board in its parts and its schedule (model1.c): the main processor (here the i960) and
// the TGP (here an MB86234, a 50 MHz MB86233) take a slice in turn up to the board's next event, the I/O
// board's Z80 and the sound board's 68000 (both Model 1's) lead them an instruction at a time, and the
// FIFOs between the main processor and the TGP stall and halt each side as MAME's do.

#include "model2.h"
#include "i8251.h"
#include "inline.h"
#include "model1io.h"
#include "model1snd.h"
#include "model2snd.h"
#include "eeprom93c46.h"
#include "crypt5881.h"
#include "crc32.h"
#include "driveboard.h"
#include "skiboard.h"
#include "dsb.h"
#include "dsb2.h"
#include "model2video.h"

#include "cpu/i960/i960.h"
#include "cpu/mb86233/mb86233.h"
#include "cpu/sharc/sharc.h"
#include "cpu/mb86235/mb86235.h"
#include "mdl.h"
#include "mdlthread.h"

#include <setjmp.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct Model2Counts model2Counts;
bool model2Active;

#define NEVER_AT UINT64_MAX

// A change to a processor's halt line, made when the board next syncs (MAME's synced input line).
struct HaltLine {
	uint64_t at;
	bool state;
};

// One of the 8-word FIFOs between the i960 and the TGP (MAME's generic_fifo_u32_device, as model2.cpp
// sets them up): as Model 1's, but half as deep.
// (8 words on the TGP's boards, 16 on 2B-CRX's; MAME keeps any number pushed while one is full, which
// only the SHARC can do in numbers, as nothing stops it: a block of its results, a hundred words or
// more, comes out faster than the i960 reads it. 2048 are kept here; any more are counted as lost.)
enum { FIFO_DEPTH = 16, FIFO_EXTRA = 2048 };  // (FIFO_EXTRA a power of two)
struct Fifo {
	uint32_t data[FIFO_DEPTH];
	uint32_t extra[FIFO_EXTRA];  // pushed while it was full: a ring, from extraHead
	uint8_t size, head, count;
	uint16_t extraHead, extraCount;
	bool emptyTriggered, fullTriggered;
	uint64_t syncEmptyAt, syncFullAt;
};

// The i960's interrupt lines' changes waiting for a sync: each the line (bits 1-2) and its state (bit 0).
enum { IRQ_QUEUE = 64 };

// The board's state: no pointers, so that a save state is a copy of it.
static struct {
	struct I960 cpu;

	uint8_t workRam[0x100000];   // 0x500000
	uint8_t lowRam[0x40000];     // 0x200000 (the original board's 128 KB, 2A-CRX's 256 KB)
	uint8_t bufferRam[0x20000];  // 0x900000: the geometrizer's buffer, which the TGP sees too
	uint8_t backup[0x10000];     // 0x1d00000 (0x4000 used), battery-backed
	uint8_t tile[0x10000];       // 0x1000000: the System 24 tile layers' RAM
	uint8_t chars[0x80000];      // 0x1080000: their characters
	uint8_t palette[0x10000];    // 0x1800000 (0x4000 used)
	uint8_t colorXlat[0x10000];  // 0x1810000 (0xc000 used)
	uint8_t luma[0x8000];        // 0x12800000, a byte in each word
	uint8_t texture[2][0x200000];  // 0x12000000 and 0x12400000
	uint8_t frameBuffer[2][0x80000];  // 0x11600000 and 0x11680000
	uint8_t dpram[0x800];        // 0x1c00000: the RAM shared with the I/O board
	uint8_t comm[0x4000];        // 0x1a00000: the link board's shared RAM (no link board behind it)
	uint8_t commCn, commFg, commZfg;  // commZfg: the board's own flag
	struct {
		uint8_t enable, alive, timer, id, count, zfgDelay;
		uint8_t frame[0x1000];   // MAME's m_buffer0: the frame being read or sent
		uint8_t ring[0x4000];    // what the board has sent and not yet read back (its own output)
		uint32_t ringHead, ringCount;
	} link;
	uint32_t cpuCtl[0x38 / 4];   // 0xe00000: the bus's wait states (kept, not acted on, as in MAME)
	uint32_t zclip;
	uint16_t xhout, xvout;       // the tile chip's sync registers
	uint8_t renderTest, renderMode, renderUnk;
	uint32_t videoControl;

	// The geometrizer's side, as far as MAME's model2.cpp has it: where the i960's words go in the buffer
	// and its program's upload.
	uint32_t geoWriteStart, geoReadStart, geoCtl, geoCnt;

	// The TGP: its program (uploaded by the i960), its two banks of RAM, the bank of the buffer or data
	// ROM its external bus sees, its lookups in the table ROM, and the FIFOs, i960 to TGP (in) and back.
	struct MB86233 tgp;
	uint32_t tgpProgram[0x1000];
	uint32_t tgpRam[0x400];
	uint32_t tgpBank;
	uint32_t sincosBase, invBase, isqrtBase, atanBase[4];
	uint32_t coproCtl, coproCnt;
	struct Fifo fifoIn, fifoOut;

	// 2B-CRX's SHARC in the TGP's place (its internal memory in its struct), and its flag inputs' changes
	// waiting for a sync (MAME's m_flag_pending): bit n for flag n, and the values they take.
	struct SHARC dsp;
	uint64_t flagSyncAt;
	uint8_t flagPending, flagPendingVal;

	// 2C-CRX's MB86235 (TGPx4) in the TGP's place, with its two internal RAMs in its struct, and its
	// program of 64-bit words, which the i960 uploads 32 bits at a time, the low half first.
	struct MB86235 tgpx4;
	uint64_t tgpx4Program[MB86235_PROGRAM_WORDS];

	// Interrupts: those requested and those enabled (a write to the enables takes 80 ns: MAME's
	// irq_mask_delayed_update), and the four timers, which count down at 25 MHz.
	uint32_t intReq, intEna, intEnaNext;
	uint64_t intEnaAt;
	uint32_t timerVal[4], timerOrig[4];
	uint64_t timerStart[4], timerAt[4];
	bool timerRun[4];

	struct I8251 uart;

	// 2A-CRX's 315-5649 I/O chip (MAME's sega_315_5649_device): seven ports, each an input or an output,
	// its mode and the analog input read next; and the 93C46 on its port A, whose port B then reads it
	// (MAME's eeprom_w and in0_r).
	uint8_t ioPortValue[7], ioPortConfig, ioMode, ioAnalog;
	bool ctrlMode;
	uint8_t gunMux;  // which byte of the light guns its second serial channel reads (MAME's lightgun_mux_w)
	struct Eeprom93c46 eeprom;

	// The 315-5881 or the 315-5838 on some sets' boards, with the RAM it reads (0x1d80000; the
	// 315-5838's is 32 KB of it). The 315-5838 as far as MAME has it for its 2A-CRX sets: where it
	// reads from, and a status bit that changes at each read (MAME's status read for these sets).
	uint8_t protRam[0x10000];
	struct Crypt5881 crypt;
	uint32_t compSource;
	bool compStatus;

	// Time, in M2_UNIT_HZ units: as model1.c keeps it.
	uint64_t time, cpuAt;
	bool eventsWaiting;
	uint64_t i960Total, tgpTotal;
	uint64_t tgpResetAt;  // tgpTotal at the TGP's last reset, which MAME's count of its cycles starts from
	bool i960Halted, tgpHalted, tgpResetDue;
	struct HaltLine i960Halt, tgpHalt;
	uint64_t irqSyncAt;
	uint8_t irqQueue[IRQ_QUEUE], irqQueued;
	uint64_t lineAt, edgeAt;
	int line;
	uint64_t frame, frameNum;
	bool blankEnds;
	bool stopped;
	// What one set or another has and the rest don't, in the same place, so that states keep their size.
	union {
		struct SkiBoard ski;   // a ski cabinet's drive board
		bool seatReady;        // a motorbike cabinet's (seatAnswer)
		uint8_t bootPicReads;  // a protection PIC's 16-bit reads so far, of 16 (bootPicRead)
		uint8_t overlayBank;   // a data ROM overlay's bank (overlayRead)
	};
} m2;

// What the video reads of the board (pointers into m2, so set once, at power).
static struct Model2VideoRam videoRam;

// How frames end (model2SetDrawing): frameLines lines after the field is drawn, which drawThreaded has
// done on a thread of its own; fieldDrawn says one has been since the last frame ended. texDirty marks
// the texture sheets' 64 KB pages written since the drawing's last copy of them (a bit a page, the
// first sheet's in the low half). Not state: frames end with none drawn, and with the drawing done, and
// a load or a change of drawing marks every page.
static int frameLines;
static bool drawThreaded;
static bool fieldDrawn;
static uint64_t texDirty = ~0ull;

#define i960 (m2.cpu)
#define tgp (m2.tgp)
#define sharc (m2.dsp)
#define mb86235 (m2.tgpx4)

// ---- What is read from the set at power-on (not state)

static bool crx;  // a 2A-CRX or 2B-CRX board, not the original
static bool sharcBoard;  // 2B-CRX: a SHARC in the TGP's place
static bool tgpx4Board;  // 2C-CRX: an MB86235 (TGPx4) in the TGP's place
static bool newMap;      // 2B- or 2C-CRX: texture RAM at 0x11000000, luma RAM at 0x11400000
static int64_t coproFine = M2_TGP_FINE;  // the geometry processor's cycle, in fine units
static uint32_t cryptKey;  // the 315-5881's key, 0 for none
static bool comp5838;      // the 315-5838
enum { OVERLAY_AT = 0x2c00000 };
static bool bootPic;       // a modified set's protection PIC
static const uint8_t* overlay;  // another's data ROM overlay, three banks of a megabyte, or NULL
static bool sndBoth;       // Model 1's sound board beside 2A-CRX's
static bool extraSnd;      // a digital sound board (the Z80 one or the 68000 one) beside 2A-CRX's
static bool fourPlayers;   // players 3 and 4 on ports C and D when port F's bit 7 is set
static bool serialGuns;    // light guns on the 315-5649's second serial channel
static bool driveEcho;            // MAME's stand-in for a motion board on ports D and E
static bool skiBoard, seatBoard;  // a ski cabinet's drive board, a motorbike cabinet's
static uint8_t compText[50];  // what it gives (compFind)
static const uint8_t* mainRom;      // 2 MB
static const uint8_t* mainData;     // 32 MB
static uint32_t mainDataSize;
static const uint8_t* coproData;
static uint32_t coproDataWords;
static uint32_t tgpTables[0x10000];

static inline uint32_t le32(const uint8_t* p) {
	uint32_t v;
	memcpy(&v, p, 4);
	return v;
}

// ---- The memory map: 64 KB pages over the i960's 4 GB, as model1.c's over the V60's 16 MB. A page that
// is memory points at it (reads, writes or both); the others go to the board's registers.

enum { PAGE_SHIFT = 16, PAGES = 1 << (32 - PAGE_SHIFT) };
static const uint8_t* readPage[PAGES];
static uint8_t* writePage[PAGES];
static uint8_t burstPage[PAGES];  // MAME's BURST flag: a load of several words goes from word to word

static void mapRead(uint32_t at, uint32_t size, const uint8_t* data) {
	for (uint32_t p = 0; p < size >> PAGE_SHIFT; p++) {
		readPage[(at >> PAGE_SHIFT) + p] = data + ((size_t) p << PAGE_SHIFT);
		burstPage[(at >> PAGE_SHIFT) + p] = 1;
	}
}

static void mapRam(uint32_t at, uint32_t size, uint8_t* data) {
	mapRead(at, size, data);
	for (uint32_t p = 0; p < size >> PAGE_SHIFT; p++) {
		writePage[(at >> PAGE_SHIFT) + p] = data + ((size_t) p << PAGE_SHIFT);
	}
}

static void mapMemory(void) {
	memset(readPage, 0, sizeof(readPage));
	memset(writePage, 0, sizeof(writePage));
	memset(burstPage, 0, sizeof(burstPage));
	mapRead(0x000000, 0x200000, mainRom);  // writes go nowhere (MAME's nopw)
	if (cryptKey) {
		mapRam(0x1d80000, 0x10000, m2.protRam);
	}
	// (The 315-5838's RAM shares its page with its registers: regRead and regWrite have both.)
	if (crx) {
		mapRam(0x200000, 0x40000, m2.lowRam);
	} else {
		mapRam(0x200000, 0x20000, m2.lowRam);
		mapRead(0x220000, 0x20000, mainRom + 0x20000);
	}
	mapRam(0x500000, 0x100000, m2.workRam);
	for (uint32_t m = 0; m < 0x80000; m += 0x20000) {
		mapRam(0x900000 + m, 0x20000, m2.bufferRam);
	}
	for (uint32_t m = 0; m < 4; m++) {
		uint32_t const mirror = (m & 1 ? 0x10000 : 0) | (m & 2 ? 0x100000 : 0);
		mapRam(0x1000000 + mirror, 0x10000, m2.tile);
	}
	mapRam(0x1080000, 0x80000, m2.chars);
	mapRam(0x1180000, 0x80000, m2.chars);
	// Partly used pages: read straight (the unused part stays 0, as nothing writes it), written through
	// the registers.
	mapRead(0x1800000, 0x10000, m2.palette);
	mapRead(0x1810000, 0x10000, m2.colorXlat);
	mapRead(0x1d00000, 0x10000, m2.backup);
	mapRead(0x2000000, 0x2000000, mainData);
	mapRead(0x6000000, 0x1000000, mainData + 0x1000000);
	if (overlay) {
		memset(&readPage[OVERLAY_AT >> PAGE_SHIFT], 0, sizeof(readPage[0]) * (0x100000 >> PAGE_SHIFT));  // overlayRead
	}
	mapRam(0x11600000, 0x80000, m2.frameBuffer[0]);
	mapRam(0x11680000, 0x80000, m2.frameBuffer[1]);
	for (int t = 0; t < 2; t++) {
		if (newMap) {
			// Read as RAM, written through regWrite (texDirty), each sheet's megabyte twice.
			mapRead(0x11000000 + 0x200000 * (uint32_t) t, 0x100000, m2.texture[t]);
			mapRead(0x11100000 + 0x200000 * (uint32_t) t, 0x100000, m2.texture[t]);
			continue;
		}
		// Read as RAM; a write puts its low half in half of a word (MAME's tex0_w and tex1_w).
		mapRead(0x12000000 + 0x400000 * (uint32_t) t, 0x200000, m2.texture[t]);
		mapRead(0x12200000 + 0x400000 * (uint32_t) t, 0x200000, m2.texture[t]);
	}
	// What MAME's map leaves without BURST in pages that are otherwise registers: these are FIFOs or
	// registers, so a load of several words reads the same address again (burstAt).
	burstPage[0x1800000 >> PAGE_SHIFT] = burstPage[0x1810000 >> PAGE_SHIFT] = 1;
	burstPage[0x1d00000 >> PAGE_SHIFT] = 1;
	burstPage[0x1a00000 >> PAGE_SHIFT] = burstPage[0x1a10000 >> PAGE_SHIFT] = 1;
	if (newMap) {
		burstPage[0x11400000 >> PAGE_SHIFT] = 1;
	} else {
		burstPage[0x12800000 >> PAGE_SHIFT] = burstPage[0x12810000 >> PAGE_SHIFT] = 1;
	}
}

// Within a page, MAME's BURST flag is per range.
static bool burstAt(uint32_t a) {
	if (!burstPage[a >> PAGE_SHIFT]) {
		switch (a >> PAGE_SHIFT) {
		case 0x80:
			return a >= 0x804000 && !newMap;  // the geometrizer's program port, not its registers
		case 0x88:
			return a < 0x884000 && !newMap;   // the function port, not the FIFO
		case 0x101:
		case 0x111:
			return false;
		case 0x102:
		case 0x112:
			return a < 0x1020004;  // ABSEL
		}
		return false;
	}
	switch (a >> PAGE_SHIFT) {
	case 0x181:
		return a < 0x181c000;  // not the z-clip register
	case 0x1a0:
	case 0x1a1:
		return (a & 0xffff) < 0x4000;  // not the link board's registers
	}
	return true;
}

// ---- The board's time (model1.c's, in M2_UNIT_HZ units)

enum { RUN_NONE, RUN_I960, RUN_TGP };
static int running;
static int32_t runCycles;
static uint64_t headAt;
static uint64_t rareAt;
static bool rareStale = true;
static uint64_t tgpPassTo;

static inline void rareChanged(void) {
	rareStale = true;
}

// The TGP's time after n cycles, in units, rounded down (n cycles are 24n units less 12n/25,000,000);
// the SHARC's, at 32 MHz, 12.5n units.
static inline uint64_t tgpUnits(uint64_t n) {
	if (sharcBoard) {
		return 25 * n / 2;
	}
	if (tgpx4Board) {
		return 20 * n;
	}
	return 24 * n - (12 * n + M2_FINE_PER_UNIT - 1) / M2_FINE_PER_UNIT;
}

// The fine units from n cycles to a time.
static inline int64_t tgpFineTo(uint64_t time, uint64_t n) {
	if (sharcBoard) {
		return ((int64_t) (2 * time) - (int64_t) (25 * n)) * (M2_FINE_PER_UNIT / 2);
	}
	if (tgpx4Board) {
		return ((int64_t) time - (int64_t) (20 * n)) * M2_FINE_PER_UNIT;
	}
	return ((int64_t) time - (int64_t) (24 * n)) * M2_FINE_PER_UNIT + (int64_t) (12 * n);
}

// The geometry processor's cycles left in its slice.
static inline int32_t* coproIcount(void) {
	return sharcBoard ? &sharc.icount : tgpx4Board ? &mb86235.icount : &tgp.icount;
}

static uint64_t nowAt(void) {
	switch (running) {
	case RUN_I960:
		return (m2.i960Total + (uint64_t) (int64_t) (runCycles - i960.icount)) * M2_I960_UNITS;
	case RUN_TGP:
		return tgpUnits(m2.tgpTotal + (uint64_t) (int64_t) (runCycles - *coproIcount()));
	}
	return m2.time;
}

static uint64_t syncNow(void) {
	uint64_t const now = nowAt();
	if (now < headAt) {
		headAt = now;
		switch (running) {
		case RUN_I960:
			runCycles -= i960.icount;
			i960.icount = 0;
			break;
		case RUN_TGP:
			runCycles -= *coproIcount();
			*coproIcount() = 0;
			break;
		}
	}
	return now;
}

static void haltLine(struct HaltLine* line, bool state) {
	if (!line) {
		return;  // (MAME's callback that does nothing)
	}
	if (line->at == NEVER_AT) {
		line->at = syncNow();
		rareChanged();
	}
	line->state = state;
}

// ---- The FIFOs (model1.c's)

static void i960StallNow(void);
static inline void mb86233Stall(void);
static void mb86235Stall(void);

static void fifoReset(struct Fifo* f, uint8_t size) {
	memset(f, 0, sizeof(*f));
	f->size = size;
	f->syncEmptyAt = f->syncFullAt = NEVER_AT;
	rareChanged();
}

static void fifoMoved(struct Fifo* f);

// The TGP's side of the FIFOs halts it when it waits on one; the SHARC's side does nothing (MAME's
// model2b_state::machine_start), as its program tests its flags first.
static inline struct HaltLine* fifoTgpHalt(void) {
	return sharcBoard ? NULL : &m2.tgpHalt;
}

// The oldest word pushed while the FIFO was full.
static inline uint32_t fifoExtraTake(struct Fifo* f) {
	uint32_t const v = f->extra[f->extraHead];
	f->extraHead = (f->extraHead + 1) & (FIFO_EXTRA - 1);
	f->extraCount--;
	return v;
}

static uint32_t fifoPop(struct Fifo* f, bool readerIsI960, struct HaltLine* writer) {
	if (!f->count) {
		f->syncEmptyAt = syncNow();
		rareChanged();
		if (readerIsI960) {
			model2Counts.fifoEmptyReads++;
			i960StallNow();
		} else if (tgpx4Board) {
			mb86235Stall();
		} else if (!sharcBoard) {
			mb86233Stall();  // (the SHARC reads a 0 and goes on)
		}
		return 0;
	}
	uint32_t const v = f->data[f->head];
	f->head = (f->head + 1) % FIFO_DEPTH;
	f->count--;
	if (f->extraCount) {
		f->data[(f->head + f->count) % FIFO_DEPTH] = fifoExtraTake(f);
		f->count++;
		if (!f->extraCount && f->fullTriggered) {
			f->fullTriggered = false;
			haltLine(writer, false);
		}
	}
	if (sharcBoard) {
		fifoMoved(f);
	}
	return v;
}

static void fifoPush(struct Fifo* f, uint32_t v, bool writerIsI960, struct HaltLine* reader) {
	if (f->extraCount || f->count >= f->size) {
		if (writerIsI960) {
			model2Counts.fifoFullWrites++;
		}
		if (f->extraCount < FIFO_EXTRA) {
			f->extra[(f->extraHead + f->extraCount++) & (FIFO_EXTRA - 1)] = v;
		} else {
			model2Counts.fifoLost++;
		}
		if (f->extraCount == 1) {
			f->syncFullAt = syncNow();
			rareChanged();
		}
	} else {
		f->data[(f->head + f->count) % FIFO_DEPTH] = v;
		f->count++;
		if (f->emptyTriggered) {
			f->emptyTriggered = false;
			haltLine(reader, false);
		}
	}
	if (sharcBoard) {
		fifoMoved(f);
	}
}

// MAME's clear (the TGPx4's CLRFI and CLRFO): emptied, its syncs called off, and its writer let go if it
// was held for want of room (its reader stays as it was).
static void fifoClear(struct Fifo* f, struct HaltLine* writer) {
	f->head = f->count = 0;
	f->extraHead = f->extraCount = 0;
	f->syncEmptyAt = f->syncFullAt = NEVER_AT;
	rareChanged();
	if (f->fullTriggered) {
		f->fullTriggered = false;
		haltLine(writer, false);
	}
}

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
	while (f->extraCount && f->count < f->size) {
		f->data[(f->head + f->count) % FIFO_DEPTH] = fifoExtraTake(f);
		f->count++;
	}
	if (f->extraCount && !f->fullTriggered) {
		f->fullTriggered = true;
		haltLine(writer, true);
	}
}

// ---- Interrupts (MAME's irq_update, irq_ack_w, irq_enable_w): bit 0 the vertical blank, 2 to 5 the
// timers, 10 the link. The i960's line 0 is bit 0, line 1 bit 1, line 2 bits 2 to 9, line 3 bits 10 and
// 11. Each line is set on every update, changed or not, and each setting waits for the sync it asks for,
// as MAME's set_input_line queues them (model1.c's irqLine).

static void i960SetInput(int irqline, int state);
static void edgesToNow(void);

static void irqLine(int line, int state) {
	uint8_t const event = (uint8_t) (line << 1 | state);
	if (running == RUN_I960 || m2.irqQueued) {
		if (m2.irqQueued < IRQ_QUEUE) {
			m2.irqQueue[m2.irqQueued++] = event;
		}
	} else {
		i960SetInput(line, state);
	}
	if (m2.irqSyncAt == NEVER_AT) {
		m2.irqSyncAt = syncNow();
		rareChanged();
	}
}

static void irqUpdate(void) {
	irqLine(0, (m2.intReq & 0x001) != 0);
	irqLine(1, (m2.intReq & 0x002) != 0);
	irqLine(2, (m2.intReq & 0x3fc) != 0);
	irqLine(3, (m2.intReq & 0xc00) != 0);
}

static void irqRequest(uint32_t bit) {
	if (m2.intEna & bit) {
		m2.intReq |= bit;
		irqUpdate();
	}
}

// ---- The serial link to Model 1's sound board (MAME's i8251 and sound_ready_w)

static void soundReady(void) {
	if (i8251TxReady(&m2.uart) || i8251RxReady(&m2.uart)) {
		irqRequest(1u << 10);
	}
}

static void uartReadyLine(int state) {
	(void) state;
	soundReady();
}

static void uartTxd(int state) {
	if (crx) {
		model2sndRxd(state);
	}
	if (!crx || sndBoth) {
		model1sndRxd(state);
	}
	if (extraSnd) {
		dsbRxd(state);
		dsb2Rxd(state);
	}
}

// The sound board the set has: Model 1's or 2A-CRX's, or for one set both (10bb489c, as MAME has it: Model 1's
// board beside its own, on the same link, each answering on the main board's RxD, where the last to
// change it counts). With both, the one that is behind runs.
static inline bool sndM1First(void) {
	return model1sndRunning() && (!model2sndRunning() || model1sndTime() <= model2sndTime());
}

static inline bool sndRunning(void) {
	if (sndBoth) {
		return model1sndRunning() || model2sndRunning();
	}
	return crx ? model2sndRunning() : model1sndRunning();
}

static inline uint64_t sndTime(void) {
	if (sndBoth) {
		return sndM1First() ? model1sndTime() : model2sndTime();
	}
	return crx ? model2sndTime() : model1sndTime();
}

static inline void sndStep(void) {
	if (sndBoth ? !sndM1First() : crx) {
		model2sndStep();
	} else {
		model1sndStep();
	}
}

// ---- The 315-5838 (317-0229) on some sets' boards
//
// MAME doesn't know its cipher for these sets (MAME's hack mode for them): its stand-in gives the one thing they
// ask of it, at power-on, two bytes and then the 48 the program checks them against, and nothing more.
// arqMDL gives the same, taking the 48 from the program itself (found by their CRC-32, a run of printable
// bytes with a zero byte each side), so it keeps no copy of them; MAME's two first bytes are spaces.

static void compFind(void) {
	memset(compText, 0, sizeof(compText));
	const struct MdlRegionData* rom = &mdlGame.region[MDL_REGION_MAINCPU];
	if (!rom->data) {
		return;
	}
	const uint8_t* p = rom->data;
	for (size_t i = 1; i + 49 <= rom->size; i++) {
		if (p[i - 1] || p[i + 48]) {
			continue;
		}
		size_t n = 0;
		while (n < 48 && p[i + n] >= 0x20 && p[i + n] < 0x7f) {
			n++;
		}
		if (n == 48 && arqCrc32(p + i, 48) == 0xf45606afu) {
			compText[0] = compText[1] = ' ';
			memcpy(compText + 2, p + i, 48);
			return;
		}
		i += n;
	}
}

// A byte of what it gives (MAME's get_decompressed_byte in that hack mode).
static uint8_t compByte(void) {
	uint8_t const b = m2.compSource < sizeof(compText) ? compText[m2.compSource] : 0;
	m2.compSource = (m2.compSource + 1) & 0x7fffff;
	return b;
}

// Two of them, the first in the high byte (MAME's data_r, as its compilers order the two reads).
static uint16_t compWord(void) {
	uint16_t const high = compByte();
	return (uint16_t) (high << 8 | compByte());
}

// ---- 2A-CRX's 315-5649 (MAME's sega_315_5649_device, with model2a's port callbacks)

// What the 315-5881 reads: a word of its RAM, high byte first (MAME's crypt_read_callback).
static uint16_t cryptRead(uint32_t address) {
	uint32_t const o = 2 * address;
	return o + 1 < sizeof(m2.protRam) ? (uint16_t) (m2.protRam[o] << 8 | m2.protRam[o + 1]) : 0;
}

static int eeDataOut(void) {
	return ee93c46DataOut(&m2.eeprom, nowAt());
}

// The motorbike cabinets' drive board, which tilts the deluxe one's seat. Its program isn't in the sets
// (MAME has no board, and the deluxe sets stop on their check of it), so this follows what the games ask
// of it, with a seat at rest and nothing at fault. The main board writes it a command on port E, each bit
// inverted, and reads its answer on port D. It reports CE, the seat centred, until it's sent the seat's
// centre (a command from 70 to 8F), and then CD, ready; command C0 starts it over. E0 to EF check the
// wires: each is answered with one bit low, the command's low three bits' own. B0 to B7 would be faults.
static bool seatSet(uint32_t name) {
	return name == 0x3cda53d5 || name == 0xf03c2367 || name == 0x10bb489c || name == 0xae2045eb ||
			name == 0xa5aa744a;
}

static void seatCommand(uint8_t port) {
	uint8_t const command = (uint8_t) ~port;
	if (command == 0xc0) {
		m2.seatReady = false;
	} else if (command >= 0x70 && command < 0x90) {
		m2.seatReady = true;
	}
}

static uint8_t seatAnswer(uint8_t port) {
	uint8_t const command = (uint8_t) ~port;
	if (command >= 0xe0 && command < 0xf0) {
		return (uint8_t) ~(1 << (command & 7));
	}
	return m2.seatReady ? 0xcd : 0xce;
}

static uint8_t ioRead(int offset) {
	switch (offset) {
	case 0x06:
		if (m2.ioMode & 0x80) {
			// Port G's four 16-bit counters, a byte at a time, its value the next byte's number (for a
			// set's light guns or wheels: none here yet, so MAME's 0)
			m2.ioPortValue[6] = (uint8_t) ((m2.ioPortValue[6] & 0xf8) | ((m2.ioPortValue[6] + 1) & 7));
			return 0;
		}
		// fall through
	case 0x00: case 0x01: case 0x02: case 0x03: case 0x04: case 0x05:
		if (!(m2.ioPortConfig >> offset & 1)) {
			return m2.ioPortValue[offset];
		}
		// One set's ports C and D, and its start buttons, are players 3 and 4's when port F's bit 7 is set:
		// at rest here, with two pads (MAME's driver class for it).
		bool const otherPlayers = fourPlayers && (m2.ioPortValue[5] & 0x80);
		switch (offset) {
		case 1: {
			// IN0, or with the EEPROM's mode on, its DO in bit 5 (MAME's in0_r)
			uint8_t const in0 = (uint8_t) (model1ioInputs.digital[0] | (otherPlayers ? 0x30 : 0));
			return m2.ctrlMode ? (uint8_t) (0xc0 | eeDataOut() << 5 | 0x10 | (in0 & 0x0f)) : in0;
		}
		case 3:
			if (skiBoard) {
				return skiAnswer(&m2.ski, nowAt(), M2_UNIT_HZ, model1ioInputs.digital[2]);
			}
			if (seatBoard) {
				return seatAnswer(m2.ioPortValue[4]);
			}
			if (driveEcho) {
				// MAME's stand-in for one set's motion board (rchase2_drive_board_r): a bit low for each
				// of four commands written to port E
				uint8_t const cmd = m2.ioPortValue[4];
				uint8_t r = 0xff;
				r &= (uint8_t) ~(cmd == 0xe0 || cmd == 0x0e ? 1 : 0);
				r &= (uint8_t) ~(cmd == 0xd0 || cmd == 0x0d ? 2 : 0);
				r &= (uint8_t) ~(cmd == 0xb0 || cmd == 0x0b ? 4 : 0);
				r &= (uint8_t) ~(cmd == 0x70 || cmd == 0x07 ? 8 : 0);
				return r;
			}
			// fall through
		case 2:
			return otherPlayers ? 0xff : model1ioInputs.digital[offset - 1];  // IN1 and IN2
		case 6:
			return model1ioInputs.dsw[0];  // SW
		default:
			return 0xff;  // A, E and F are outputs
		}
	case 0x0b:
		return 0;  // the first RS-422 channel: nothing behind it (MAME's 0)
	case 0x0c:
		// The second: a set's light guns, or nothing
		return serialGuns ? model1ioGunRead(m2.gunMux < 8 ? m2.gunMux : 8) : 0;
	case 0x0d:
		return 0x0c;  // their status: MAME's (receive buffers full, transmit buffers empty)
	case 0x0f: {
		uint8_t const v = model1ioInputs.analog[m2.ioAnalog];
		m2.ioAnalog = (m2.ioAnalog + 1) & 7;
		return v;
	}
	}
	return 0xff;
}

static void ioWrite(int offset, uint8_t data) {
	switch (offset) {
	case 0x00: case 0x01: case 0x02: case 0x03: case 0x04: case 0x05: case 0x06:
		m2.ioPortValue[offset] = data;
		if (offset == 4) {
			driveCommand(data, nowAt());  // port E: the drive board's command (MAME's drive_board_w)
			if (skiBoard) {
				skiCommand(&m2.ski, data, nowAt(), M2_UNIT_HZ);
			}
			if (seatBoard) {
				seatCommand(data);
			}
		}
		if (offset == 0) {
			// MAME's eeprom_w
			m2.ctrlMode = data & 1;
			ee93c46Lines(&m2.eeprom, nowAt(), M2_UNIT_HZ, data >> 7 & 1, data >> 5 & 1, data >> 6 & 1);
		}
		break;  // (E drives the billboard, F the lamps)
	case 0x08:
		m2.ioPortConfig = data;
		break;
	case 0x0a:
		if (serialGuns) {
			m2.gunMux = data;
		}
		break;
	case 0x0e:
		m2.ioMode = data;
		break;
	case 0x0f:
		m2.ioAnalog = data & 7;
		break;
	}
}

void model2Rxd(int state) {
	i8251WriteRxd(&m2.uart, state);
}

// ---- The timers (MAME's timers_r, timers_w, model2_timer_cb): a write starts a count down from the value
// written, at 25 MHz, which ends (once) with an interrupt, if enabled then, and a value of 0xfffff.

static uint32_t timerRead(int i) {
	if (m2.timerRun[i]) {
		uint64_t const elapsed = nowAt() - m2.timerStart[i];
		m2.timerVal[i] = m2.timerOrig[i] - (uint32_t) (elapsed / M2_I960_UNITS);
	}
	return m2.timerVal[i];
}

static void timerWrite(int i, uint32_t data, uint32_t mask) {
	m2.timerVal[i] = (m2.timerVal[i] & ~mask) | (data & mask);
	m2.timerOrig[i] = m2.timerVal[i];
	m2.timerStart[i] = nowAt();
	m2.timerAt[i] = m2.timerStart[i] + (uint64_t) m2.timerOrig[i] * M2_I960_UNITS;
	m2.timerRun[i] = true;
	rareChanged();
}

// ---- 2B-CRX's SHARC (MAME's copro_sharc_map, and model2b_state's FIFO callbacks)

// Its data bus outside its own memory: the FIFO from the i960, the FIFO to it, the buffer RAM and the
// data ROM, each over a range of addresses (the buffer RAM's 32 KB repeated).
static uint32_t sharcDmRead(uint32_t a) {
	if (a >= 0x400000 && a < 0xc00000) {
		return fifoPop(&m2.fifoIn, false, &m2.i960Halt);
	}
	if (a >= 0x1400000 && a < 0x1c00000) {
		return le32(m2.bufferRam + 4 * (a & 0x7fff));
	}
	if (a >= 0x1c00000 && a < 0x1e00000) {
		return coproData ? le32(coproData + 4 * ((a - 0x1c00000) & (coproDataWords - 1))) : 0;
	}
	model2Counts.unmapped++;
	model2Counts.unmappedAt = a;
	return 0;
}

static void sharcDmWrite(uint32_t a, uint32_t v) {
	if (a >= 0xc00000 && a < 0x1400000) {
		fifoPush(&m2.fifoOut, v, false, &m2.i960Halt);
		return;
	}
	if (a >= 0x1400000 && a < 0x1c00000) {
		memcpy(m2.bufferRam + 4 * (a & 0x7fff), &v, 4);
		return;
	}
	model2Counts.unmapped++;
	model2Counts.unmappedAt = a;
}

// What MAME logs of the SHARC, on the standard error when ARQMDL_SHARCLOG is set (the first 200 lines).
static int sharcLogLeft;
#define SHARC_LOG(...) (sharcLogLeft > 0 ? (sharcLogLeft--, fprintf(stderr, __VA_ARGS__)) : 0)
#define SHARC_DM_READ(a) sharcDmRead(a)
#define SHARC_DM_WRITE(a, v) sharcDmWrite((a), (v))

#include "cpu/sharc/sharc.inc"

// Its flag inputs, set as MAME's set_flag_input sets them: at once while the SHARC runs (or nothing
// does), or else when the board next syncs, as is any change to a flag already waiting for it.
static void sharcFlag(int n, bool state) {
	uint8_t const bit = (uint8_t) (1u << n);
	if (running == RUN_I960 || (m2.flagPending & bit)) {
		if ((m2.flagPending & bit) || (sharc.flag[n] != 0) != state) {  // (MAME's m_core->flag)
			m2.flagPendingVal = (uint8_t) ((m2.flagPendingVal & ~bit) | (state ? bit : 0));
			m2.flagPending |= bit;
			if (m2.flagSyncAt == NEVER_AT) {
				m2.flagSyncAt = syncNow();
				rareChanged();
			}
		}
	} else {
		sharcSetFlagInput(n, state);
	}
}

// A push to a FIFO or a pop from one: flag 0 says whether the FIFO to the SHARC is empty, flag 1 whether
// it is full (in MAME, as here, flag 1 follows the FIFO to the SHARC, though it is set when the one from
// it moves).
static void fifoMoved(struct Fifo* f) {
	if (f == &m2.fifoIn) {
		sharcFlag(0, !m2.fifoIn.count);
	} else {
		sharcFlag(1, m2.fifoIn.count >= m2.fifoIn.size);
	}
}

// ---- The TGP's side (MAME's copro_* for model2_tgp_state)

static inline void tgpHaltNow(bool state) {
	haltLine(&m2.tgpHalt, state);
}

// The i960 starts an upload of the TGP's program (bit 31 set, the TGP halted) or ends it (bit 31 clear:
// the TGP let go and reset), when only bit 31 changes. The SHARC is halted only at reset, and let go
// (not reset) at the end of its program's upload, which it takes in as a host's DMA.
static void coproCtlWrite(uint32_t data, uint32_t mask) {
	if ((data ^ m2.coproCtl) == 0x80000000) {
		if (data & 0x80000000) {
			m2.coproCnt = 0;
			if (!sharcBoard && !tgpx4Board) {
				tgpHaltNow(true);
			}
		} else {
			tgpHaltNow(false);
			m2.tgpResetDue = !sharcBoard && !tgpx4Board;
		}
	}
	m2.coproCtl = (m2.coproCtl & ~mask) | (data & mask);
}

static void coproFifoWrite(uint32_t data) {
	if (m2.coproCtl & 0x80000000) {
		if (sharcBoard) {
			sharcExternalDmaWrite(m2.coproCnt, data & 0xffff);
		} else if (tgpx4Board) {
			uint64_t* const w = &m2.tgpx4Program[(m2.coproCnt / 2) & (MB86235_PROGRAM_WORDS - 1)];
			*w = m2.coproCnt & 1 ? (*w & 0xffffffffu) | (uint64_t) data << 32 : (*w & ~(uint64_t) 0xffffffffu) | data;
		} else {
			m2.tgpProgram[m2.coproCnt & 0xfff] = data;
		}
		m2.coproCnt++;
	} else {
		fifoPush(&m2.fifoIn, data, true, fifoTgpHalt());
	}
}

static uint32_t sincosRead(uint32_t offset) {
	uint32_t const ang = m2.sincosBase + offset * 0x4000;
	uint32_t index = ang & 0x3fff;
	if (ang & 0x4000) {
		int const i = 0x4000 - (int) index;
		index = i < 0x3fff ? (uint32_t) i : 0x3fff;
	}
	uint32_t result = tgpTables[index];
	if (ang & 0x8000) {
		result ^= 0x80000000;
	}
	return result;
}

static uint32_t invRead(uint32_t offset) {
	uint32_t const index = ((m2.invBase >> 9) & 0x3ffe) | (offset & 1);
	uint32_t result = tgpTables[index | 0x8000];
	uint8_t const bexp = (uint8_t) (m2.invBase >> 23);
	uint8_t const exp = (uint8_t) ((result >> 23) + (0x7f - bexp));
	result = (result & 0x007fffff) | (uint32_t) exp << 23;
	if ((m2.invBase & 0x80000000) && offset) {
		result |= 0x80000000;
	}
	return result;
}

static uint32_t isqrtRead(uint32_t offset) {
	uint32_t const index = 0x2000 ^ (((m2.isqrtBase >> 10) & 0x3ffe) | (offset & 1));
	uint32_t result = tgpTables[index | 0xc000];
	uint8_t const bexp = (uint8_t) ((m2.isqrtBase >> 24) & 0x7f);
	uint8_t const exp = (uint8_t) ((result >> 23) + (0x3f - bexp));
	result = (result & 0x807fffff) | (uint32_t) exp << 23;
	if (!(offset & 1)) {
		result &= 0x7fffffff;
	}
	return result;
}

static uint32_t atanRead(void) {
	uint8_t const ie = (uint8_t) (0x88 - (m2.atanBase[3] >> 23));
	bool const s0 = m2.atanBase[0] & 0x80000000;
	bool const s1 = m2.atanBase[1] & 0x80000000;
	bool const s2 = (m2.atanBase[0] & 0x7fffffff) <= (m2.atanBase[1] & 0x7fffffff);
	uint32_t const im = m2.atanBase[3] & 0x7fffff;
	uint32_t index = ie <= 0x17 ? (im | 0x800000) >> ie : 0;
	if (index == 0x4000) {
		index = 0x3fff;
	}
	uint32_t result = tgpTables[(index | 0x4000) & 0xffff];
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

// Its external bus: the bank of the buffer RAM or the data ROM while one is selected, otherwise the
// lookups. (MAME puts the bank in a view over the whole bus, set after the lookups in its map.)
static uint32_t tgpIoRead(uint16_t a) {
	if (m2.tgpBank & 0xc00000) {
		uint32_t adr = (m2.tgpBank & 0xff0000) | a;
		if (adr & 0x800000) {
			return coproData ? le32(coproData + 4 * (adr & (coproDataWords - 1))) : 0;
		}
		if (adr & 0x400000) {
			return le32(m2.bufferRam + 4 * (adr & 0x7fff));
		}
		return 0;
	}
	switch (a) {
	case 0x20:
	case 0x21:
	case 0x22:
	case 0x23:
		return sincosRead(a - 0x20u);
	case 0x24:
	case 0x25:
	case 0x26:
	case 0x27:
		return atanRead();
	case 0x28:
	case 0x29:
		return invRead(a - 0x28u);
	case 0x2a:
	case 0x2b:
		return isqrtRead(a - 0x2au);
	}
	return 0;
}

static void tgpIoWrite(uint16_t a, uint32_t v) {
	if (m2.tgpBank & 0xc00000) {
		uint32_t const adr = (m2.tgpBank & 0xff0000) | a;
		if (adr & 0x400000) {
			memcpy(m2.bufferRam + 4 * (adr & 0x7fff), &v, 4);
		}
		return;
	}
	if (a >= 0x20 && a < 0x24) {
		m2.sincosBase = v;
	} else if (a >= 0x24 && a < 0x28) {
		m2.atanBase[a - 0x24] = v;
		tgp.gpio[0] = (m2.atanBase[0] & 0x7fffffff) <= (m2.atanBase[1] & 0x7fffffff);
	} else if (a >= 0x28 && a < 0x2a) {
		m2.invBase = v;
	} else if (a >= 0x2a && a < 0x2c) {
		m2.isqrtBase = v;
	}
}

static uint32_t tgpRfRead(int r) {
	if (r == 1) {
		return fifoPop(&m2.fifoIn, false, &m2.i960Halt);
	}
	return 0;
}

static void tgpRfWrite(int r, uint32_t v) {
	if (r == 2) {
		fifoPush(&m2.fifoOut, v, false, &m2.i960Halt);
	} else if (r == 3) {
		m2.tgpBank = v;
	}
}

static FILE* tgpTraceFile;
static void tgpTraceLine(void);

#define MB86233_FETCH(a) ((a) < 0x1000 ? m2.tgpProgram[(a)] : 0u)
#define MB86233_PROGRAM(a) ((a) < 0x1000 ? m2.tgpProgram[(a)] : 0u)
#define MB86233_DATA_READ(a) ((a) < 0x100 || ((a) >= 0x200 && (a) < 0x400) ? m2.tgpRam[(a)] : 0u)
#define MB86233_DATA_WRITE(a, v) \
	do { \
		if ((a) < 0x100 || ((a) >= 0x200 && (a) < 0x400)) \
			m2.tgpRam[(a)] = (v); \
	} while (0)
#define MB86233_IO_READ(a) tgpIoRead(a)
#define MB86233_IO_WRITE(a, v) tgpIoWrite((a), (v))
#define MB86233_RF_READ(a) tgpRfRead(a)
#define MB86233_RF_WRITE(a, v) tgpRfWrite((a), (v))
#define MB86233_HOOK() \
	do { \
		if (tgpTraceFile) \
			tgpTraceLine(); \
	} while (0)

#include "cpu/mb86233/mb86233.inc"

// ---- 2C-CRX's TGPx4 (MAME's model2c_state: copro_tgpx4_map and copro_tgpx4_data_map)

// Its external bus: the buffer RAM at 0x400000, mirrored up to 0x7fffff, and the data ROM at 0x800000.
static uint32_t tgpx4ExtRead(uint32_t a) {
	if (a >= 0x800000 && a < 0xa00000) {
		return coproData ? le32(coproData + 4 * ((a - 0x800000) & (coproDataWords - 1))) : 0;
	}
	if (a >= 0x400000 && a < 0x800000) {
		return le32(m2.bufferRam + 4 * (a & 0x7fff));
	}
	return 0;
}

static void tgpx4ExtWrite(uint32_t a, uint32_t v) {
	if (a >= 0x400000 && a < 0x800000) {
		memcpy(m2.bufferRam + 4 * (a & 0x7fff), &v, 4);
	}
}

#define MB86235_PROGRAM_READ(a) (m2.tgpx4Program[(a) & (MB86235_PROGRAM_WORDS - 1)])
#define MB86235_EXT_READ(a) tgpx4ExtRead(a)
#define MB86235_EXT_WRITE(a, v) tgpx4ExtWrite((a), (v))
#define MB86235_FIFOIN_EMPTY() (m2.fifoIn.count == 0)
#define MB86235_FIFOIN_FULL() (m2.fifoIn.count >= m2.fifoIn.size)
#define MB86235_FIFOIN_POP() fifoPop(&m2.fifoIn, false, &m2.i960Halt)
#define MB86235_FIFOIN_CLEAR() fifoClear(&m2.fifoIn, &m2.i960Halt)
#define MB86235_FIFOOUT_EMPTY() (m2.fifoOut.count == 0)
#define MB86235_FIFOOUT_FULL() (m2.fifoOut.count >= m2.fifoOut.size)
#define MB86235_FIFOOUT_PUSH(v) fifoPush(&m2.fifoOut, (v), false, &m2.i960Halt)
#define MB86235_FIFOOUT_CLEAR() fifoClear(&m2.fifoOut, &m2.tgpHalt)

#include "cpu/mb86235/mb86235.inc"

static void tgpTraceLine(void) {
	fprintf(tgpTraceFile, "G %04X %08X %08X %08X %08X %08X %04X %04X %04X %04X %04X %04X %02X %02X %02X %llu\n",
		tgp.pc, tgp.st, tgp.a, tgp.b, tgp.d, tgp.p, tgp.b0, tgp.b1, tgp.x0, tgp.x1, tgp.i0, tgp.i1, tgp.c0, tgp.c1,
		tgp.r, (unsigned long long) (m2.tgpTotal - m2.tgpResetAt + (uint64_t) (int64_t) (runCycles - tgp.icount)));
}

void model2TraceTgp(FILE* file) {
	tgpTraceFile = file;
}

// ---- The geometrizer's ports (MAME's geo_r, geo_w, geo_prg_w, geo_ctl1_w): what the i960 gives it
// goes into the buffer RAM, which it reads at the vertical blank (not yet: docs/ROADMAP.md).

static void pushGeo(uint32_t data) {
	memcpy(m2.bufferRam + ((m2.geoWriteStart & ~3u) & 0x1ffff), &data, 4);
	m2.geoWriteStart += 4;
	model2Counts.geoWords++;
}

static void geoWrite(uint32_t address, uint32_t data) {
	if (address < 0x1000) {
		if (data & 0x80000000) {
			pushGeo((data & 0x800fffff) | ((address >> 4) & 0x3f) << 23);
		} else if ((address & 0xf) == 0) {
			uint32_t r = (data & 0x000fffff) | ((address >> 4) & 0x3f) << 23;
			if (((address >> 4) & 0xc0) && ((address >> 4) & 0x3f) == 1) {
				r |= ((address >> 10) & 3) << 29;
			}
			pushGeo(r);
		} else {
			pushGeo(data);
		}
	} else if (address == 0x1008) {
		m2.geoWriteStart = data & 0xfffff;
	} else if (address == 0x3008) {
		m2.geoReadStart = data & 0xfffff;
	} else {
		snprintf(model2Counts.fatalText, sizeof(model2Counts.fatalText), "geo_w: %08X = %08X", address, data);
	}
}

// ---- The board's registers: 32-bit words, with the lanes an access uses in mask.

static uint32_t unmappedRead(uint32_t a) {
	model2Counts.unmapped++;
	model2Counts.unmappedAt = a;
	return 0;
}

// ---- The link board (MAME 0.285's m2comm, as its M2COMM_SIMULATION runs it): a ring of one, its output
// cabled to its input, so that what it sends it reads back at once (MAME's sockets, looped back on the
// one machine, take as long as the host's network does). docs/OPEN-QUESTIONS.md has more.

enum { LINK_FRAME_START = 0x2000 };

static uint32_t linkFrameSize(void) {
	return (uint32_t) m2.comm[0x13] << 8 | m2.comm[0x12];
}

static uint32_t linkDataSize(void) {
	uint32_t const n = linkFrameSize() + 1;
	return n < sizeof(m2.link.frame) ? n : sizeof(m2.link.frame);
}

static void linkSendFrame(void) {
	uint32_t const n = linkDataSize();
	if (m2.link.ringCount + n > sizeof(m2.link.ring)) {
		return;
	}
	for (uint32_t i = 0; i < n; i++) {
		m2.link.ring[(m2.link.ringHead + m2.link.ringCount + i) % sizeof(m2.link.ring)] = m2.link.frame[i];
	}
	m2.link.ringCount += n;
}

// A frame read back into frame, or false if none has come.
static bool linkReadFrame(void) {
	uint32_t const n = linkDataSize();
	if (!m2.link.ringCount) {
		return false;
	}
	for (uint32_t i = 0; i < n; i++) {
		m2.link.frame[i] = i < m2.link.ringCount ? m2.link.ring[(m2.link.ringHead + i) % sizeof(m2.link.ring)] : 0;
	}
	uint32_t const used = n < m2.link.ringCount ? n : m2.link.ringCount;
	m2.link.ringHead = (m2.link.ringHead + used) % sizeof(m2.link.ring);
	m2.link.ringCount -= used;
	return true;
}

static void linkSendData(uint8_t type) {
	uint32_t const size = linkDataSize() - 1;
	m2.link.frame[0] = type;
	for (uint32_t i = 0; i < size; i++) {
		m2.link.frame[1 + i] = m2.comm[(LINK_FRAME_START + i) & 0x3fff];
	}
	linkSendFrame();
}

static bool linkMaster(void) {
	return m2.commFg == 1 || m2.comm[1] == 1;
}

static bool linkSlave(void) {
	return m2.commFg == 0 && m2.comm[1] == 2;
}

static bool linkRelay(void) {
	return m2.commFg == 0 && m2.comm[1] == 0;
}

// The frames read in once the link is up (m2comm's loop, for comm_tick and read_fg).
static void linkReadAlive(void) {
	uint32_t const size = linkDataSize() - 1;
	uint32_t const offset = LINK_FRAME_START | (uint32_t) m2.comm[0x15] << 8 | m2.comm[0x14];
	do {
		while (linkReadFrame()) {
			uint8_t const idx = m2.link.frame[0];
			if (idx <= m2.link.count) {
				for (uint32_t j = 0; j < size; j++) {
					m2.comm[(offset + j) & 0x3fff] = m2.link.frame[1 + j];
				}
				m2.commZfg ^= 1;
				if (linkSlave()) {
					linkSendData(m2.link.id);
				} else if (linkRelay()) {
					linkSendFrame();
				}
			} else if (idx == 0xfc) {
				m2.link.timer = 0;
				if (!linkMaster()) {
					linkSendFrame();
				}
			}
		}
	} while (m2.link.timer == 1 && m2.link.ringCount);
}

static void linkTick(void) {
	if (!m2.link.enable) {
		return;
	}
	if (m2.link.alive == 2) {
		m2.comm[0] = 0xff;
		return;
	}
	if (m2.link.alive == 0) {
		m2.comm[0] = 0x00;
		m2.comm[2] = m2.comm[3] = 0xff;
		m2.commZfg ^= 1;
		while (linkReadFrame()) {
			uint8_t const idx = m2.link.frame[0];
			if (idx == 0xff) {
				if (linkMaster()) {
					m2.link.id = 1;
					m2.link.count = m2.link.frame[1];
					m2.link.timer = 0;
				} else {
					if (linkSlave()) {
						m2.link.frame[1]++;
					}
					linkSendFrame();
				}
			} else if (idx == 0xfe) {
				if (linkSlave()) {
					m2.link.id = m2.link.frame[1];
					m2.link.count = m2.link.frame[2];
					m2.link.frame[1]--;
					linkSendFrame();
				} else if (linkRelay()) {
					m2.link.id = 0;
					m2.link.count = m2.link.frame[2];
					linkSendFrame();
				}
				m2.link.alive = 1;
				m2.comm[0] = 1;
				m2.comm[2] = m2.link.id;
				m2.comm[3] = m2.link.count;
			}
			if (m2.link.alive != 0) {
				break;
			}
		}
		if (linkMaster() && m2.link.alive == 0) {
			if (m2.link.timer == 1) {
				m2.link.frame[0] = 0xff;
				m2.link.frame[1] = 0x01;
				m2.link.frame[2] = 0x00;
				linkSendFrame();
			} else if (m2.link.timer == 0) {
				m2.link.frame[0] = 0xfe;
				m2.link.frame[1] = m2.link.count;
				m2.link.frame[2] = m2.link.count;
				linkSendFrame();
				m2.link.alive = 1;
				m2.comm[0] = 1;
				m2.comm[2] = m2.link.id;
				m2.comm[3] = m2.link.count;
			} else {
				m2.link.timer--;
			}
		}
	}
	if (m2.link.alive == 1) {
		linkReadAlive();
		m2.link.timer = 0;  // MAME's framesync option, off
		if (linkMaster()) {
			linkSendData(m2.link.id);
			m2.link.frame[0] = 0xfc;
			m2.link.frame[1] = 0x01;
			linkSendFrame();
		}
		m2.link.zfgDelay = 2;
	}
}

static void linkReadFg(void) {
	if (m2.link.zfgDelay) {
		m2.link.zfgDelay--;
		return;
	}
	if (m2.link.alive == 1) {
		linkReadAlive();
	}
}

static void linkCn(uint8_t data) {
	m2.commCn = data;
	if (!data) {
		m2.link.enable = 0;
		m2.commZfg = m2.commCn = m2.commFg = 0;
		return;
	}
	m2.link.enable = 1;
	m2.link.id = m2.link.alive = m2.link.count = 0;
	m2.link.timer = 0xe8;  // 58 frames a second for 4 s, as MAME has it
	m2.link.ringHead = m2.link.ringCount = 0;
	memset(m2.comm, 0, sizeof(m2.comm));
	m2.comm[0x01] = 0x02;
	m2.comm[0x12] = 0x00;  // the frame's size, 0xe00
	m2.comm[0x13] = 0x0e;
	m2.comm[0x14] = 0xc0;  // its offset, 0x1c0
	m2.comm[0x15] = 0x01;
	linkTick();
}


// A modified set's program ROMs come with a PIC, which answers at the start of their second half: a
// 16-bit read of the high half there gives a value by how many there have been (MAME's maxx_r, a
// simulation; the PIC's program isn't dumped). The rest is the ROM.
static uint32_t bootPicRead(uint32_t a, uint32_t mask) {
	if ((a & 0xffff) < 0x20 && mask == 0xffff0000) {
		m2.bootPicReads = (m2.bootPicReads + 1) & 0x0f;
		return !m2.bootPicReads ? 0x00070000 : m2.bootPicReads & 2 ? 0 : 0x00040000;
	}
	return le32(mainRom + 0x40000 + (a & 0xfffc));
}

// Another modified set's board lays banks of its own over a megabyte of the data ROMs, and reading some
// addresses picks the bank (MAME's gtx_r). Its last bank is all ones.
static uint32_t overlayRead(uint32_t a, uint32_t mask) {
	uint32_t r = 0;
	for (uint32_t i = 0; i < 4; i++) {
		if (!(mask >> (8 * i) & 0xff)) {
			continue;
		}
		uint32_t const o = (a & 0xffffc) + i;
		switch (o) {
		case 0xffffc:
			m2.overlayBank = 2;
			break;
		case 0xff00c:
		case 0xf0003:
			m2.overlayBank = 0;
			break;
		case 0xff000:
			m2.overlayBank = 1;
			break;
		}
		r |= (uint32_t) overlay[m2.overlayBank * 0x100000u + o] << (8 * i);
	}
	return r;
}

static uint32_t regRead(uint32_t a, uint32_t mask) {
	if (overlay && a >> 20 == OVERLAY_AT >> 20) {
		return overlayRead(a, mask);
	}
	switch (a >> PAGE_SHIFT) {
	case 0x24:
		if (bootPic) {
			return bootPicRead(a, mask);
		}
		break;
	case 0x80:
		if (a < 0x804000) {
			if ((a & 0x3fff) == 0x2008) {
				return m2.geoWriteStart;
			}
			if ((a & 0x3fff) == 0x3008) {
				return m2.geoReadStart;
			}
			return 0;
		}
		if (a < 0x808000) {
			return 0xffffffff;
		}
		break;
	case 0x88:
		if (a >= 0x884000 && a < 0x888000) {
			return fifoPop(&m2.fifoOut, true, fifoTgpHalt());
		}
		break;
	case 0x98:
		switch (a & 0xffff) {
		case 0x0:
			return m2.coproCtl;
		case 0x4:
			return m2.fifoOut.count ? 0 : 1;
		case 0x14:
			if (newMap) {
				return m2.coproCnt ? 0 : 0xffffffff;  // MAME's copro_status_r
			}
			break;
		case 0x20:
			if (sharcBoard) {
				return 0;  // the bank of the SHARC's upload (MAME's noprw)
			}
			break;
		case 0xc: {
			uint32_t const f = m2.renderMode ? (uint32_t) (m2.frameNum & 1) << 2 : (uint32_t) (m2.frameNum & 2) << 1;
			return f | (m2.videoControl & 3);
		}
		case 0x30:
		case 0x34:
		case 0x38:
		case 0x3c: {
			static const uint8_t id[16] = {0, 'T', 'A', 'H', 0, 'A', 'K', 'O', 0, 'Z', 'A', 'K', 0, 'M', 'T', 'K'};
			uint32_t const o = a & 0xc;
			return id[o] | (uint32_t) id[o + 1] << 8 | (uint32_t) id[o + 2] << 16 | (uint32_t) id[o + 3] << 24;
		}
		}
		break;
	case 0xe0:
		if ((a & 0xffff) < 0x38) {
			return m2.cpuCtl[(a & 0xffff) >> 2];
		}
		break;
	case 0xe8:
		if ((a & 0xffff) == 0) {
			edgesToNow();
			return m2.intReq;
		}
		if ((a & 0xffff) == 4) {
			return m2.intEna;
		}
		break;
	case 0xf0:
		if ((a & 0xffff) < 0x10) {
			return timerRead((a >> 2) & 3);
		}
		break;
	case 0x1a0:
	case 0x1a1:
		if ((a & 0xffff) == 0x4000) {
			// cn at byte 0, fg at byte 2: m_fg | (~m_zfg << 7) | 0x7e (a read of fg can take in the link's
			// frames first)
			if (mask & 0xff0000) {
				linkReadFg();
			}
			return (uint32_t) (m2.commCn | 0xfe) | (uint32_t) (m2.commFg | (m2.commZfg ? 0 : 0x80) | 0x7e) << 16;
		}
		if ((a & 0xffff) < 0x4000) {
			return le32(m2.comm + (a & 0x3ffc));
		}
		break;
	case 0x1c0:
		if (crx) {
			if ((a & 0xffff) < 0x20) {
				int const o = (int) ((a & 0x1f) >> 1) & ~1;
				uint32_t r = 0;
				if (mask & 0xff) {
					r |= ioRead(o);
				}
				if (mask & 0xff0000) {
					r |= (uint32_t) ioRead(o | 1) << 16;
				}
				return r;
			}
			break;
		}
		if ((a & 0xffff) < 0x1000) {
			uint32_t const o = (a & 0xfff) >> 1;
			return m2.dpram[o & 0x7fe] | (uint32_t) m2.dpram[(o & 0x7fe) | 1] << 16;
		}
		break;
	case 0x9c:
		if (sharcBoard && (a & 0xffff) < 8) {
			// 2B-CRX's link to the sound board: the 8251's two registers a word apart, in the low byte
			edgesToNow();
			return (mask & 0xff) ? i8251Read(&m2.uart, (int) (a >> 2) & 1) : 0;
		}
		break;
	case 0x1c8:
		if ((a & 0xffff) == 0 && !sharcBoard) {
			uint32_t r = 0;
			edgesToNow();
			if (mask & 0xff) {
				r |= i8251Read(&m2.uart, 0);
			}
			if (mask & 0xff0000) {
				r |= (uint32_t) i8251Read(&m2.uart, 1) << 16;
			}
			return r;
		}
		break;
	case 0x1d8:
		if (comp5838 && (a & 0xffff) < 0x8000) {
			uint32_t const o = a & 0x7ffc;
			if (o == 0x7ff8) {
				// What it gives, two bytes to each half the program reads (MAME's read of the chip for these sets)
				uint32_t r = 0;
				if (mask & 0xffff0000) {
					r |= (uint32_t) compWord() << 16;
				}
				if (mask & 0xffff) {
					r |= compWord();
				}
				return r;
			}
			if (o == 0x400c) {
				m2.compStatus = !m2.compStatus;  // MAME's status read for these sets: a busy flag, it guesses
				return m2.compStatus ? 0xffff : 0xfff0;
			}
			return le32(m2.protRam + o);
		}
		break;
	case 0x1d9:
		if (cryptKey && (a & 0xffff) < 0x10) {
			// 16-bit registers, two to a word (MAME's iomap_le)
			uint32_t r = 0;
			if (mask & 0xffff) {
				r |= crypt5881Read(&m2.crypt, (int) (a & 0xc), cryptKey, cryptRead);
			}
			if (mask & 0xffff0000) {
				r |= (uint32_t) crypt5881Read(&m2.crypt, (int) (a & 0xc) | 2, cryptKey, cryptRead) << 16;
			}
			return r;
		}
		break;
	case 0x1080:
		if (a < 0x10800004 && !newMap) {
			return 0;  // the polygon count's other address (MAME's nopr)
		}
		break;
	case 0x1140:
		if (newMap) {
			// 2B- and 2C-CRX's luma RAM: a byte in the low half of each 16 bits
			uint32_t const o = (a & 0xfffc) >> 1;
			return m2.luma[o] | (uint32_t) m2.luma[o | 1] << 16;
		}
		break;
	case 0x1280:
	case 0x1281:
		if (!newMap) {
			return m2.luma[(a >> 2) & 0x7fff];
		}
		break;
	}
	if (a >= 0x10000000 && a < 0x10200000) {
		return (uint32_t) m2.renderUnk << 14 | (uint32_t) m2.renderMode << 2 | m2.renderTest;
	}
	if (a >= 0x10400000 && a < 0x10600000) {
		return model2VideoPolygonCount();
	}
	return unmappedRead(a);
}

static void regWrite(uint32_t a, uint32_t data, uint32_t mask) {
	switch (a >> PAGE_SHIFT) {
	case 0x00:
	case 0x01:
	case 0x02:
	case 0x03:
	case 0x04:
	case 0x05:
	case 0x06:
	case 0x07:
	case 0x08:
	case 0x09:
	case 0x0a:
	case 0x0b:
	case 0x0c:
	case 0x0d:
	case 0x0e:
	case 0x0f:
	case 0x10:
	case 0x11:
	case 0x12:
	case 0x13:
	case 0x14:
	case 0x15:
	case 0x16:
	case 0x17:
	case 0x18:
	case 0x19:
	case 0x1a:
	case 0x1b:
	case 0x1c:
	case 0x1d:
	case 0x1e:
	case 0x1f:
	case 0x22:
	case 0x23:
		return;  // the ROM
	case 0x80:
		if (a < 0x804000) {
			geoWrite(a & 0x3ffc, data);
		} else if (a < 0x808000) {
			if (m2.geoCtl & 0x80000000) {
				m2.geoCnt++;
			} else {
				pushGeo(data);
			}
		}
		return;
	case 0x8c:
		if (sharcBoard && (a & 0xffff) < 0x1000) {
			sharcExternalIopWrite((a & 0xfff) >> 2, data);  // the SHARC's I/O processor's registers
			return;
		}
		break;
	case 0x88:
		if (a < 0x884000) {
			uint32_t const d = (data & 0x800fffff) | ((a >> 4) & 0xff) << 23;
			fifoPush(&m2.fifoIn, d, true, fifoTgpHalt());
		} else if (a < 0x888000) {
			coproFifoWrite(data);
		}
		return;
	case 0x98:
		switch (a & 0xffff) {
		case 0x0:
			coproCtlWrite(data, mask);
			return;
		case 0x8:
			if ((data ^ m2.geoCtl) == 0x80000000 && (data & 0x80000000)) {
				m2.geoCnt = 0;
			}
			m2.geoCtl = data;
			return;
		case 0xc:
			m2.videoControl = (m2.videoControl & ~mask) | (data & mask);
			return;
		case 0x20:
			if (sharcBoard) {
				return;  // the bank of the SHARC's upload, which the sets leave at 0
			}
			break;
		}
		break;
	case 0xe0:
		if ((a & 0xffff) < 0x38) {
			uint32_t* r = &m2.cpuCtl[(a & 0xffff) >> 2];
			*r = (*r & ~mask) | (data & mask);
			return;
		}
		break;
	case 0xe8:
		if ((a & 0xffff) == 0) {
			edgesToNow();
			m2.intReq &= data;
			irqUpdate();
			return;
		}
		if ((a & 0xffff) == 4) {
			edgesToNow();
			m2.intEnaNext = (m2.intEna & ~mask) | (data & mask);
			m2.intEnaAt = nowAt() + 80 * (M2_UNIT_HZ / 1000000000);
			rareChanged();
			return;
		}
		break;
	case 0xf0:
		if ((a & 0xffff) < 0x10) {
			timerWrite((a >> 2) & 3, data, mask);
			return;
		}
		break;
	case 0x102:
	case 0x112:
		if ((a & 0xffff) < 4) {
			return;  // ABSEL
		}
		break;
	case 0x104:
	case 0x114:
		if ((a & 0xffff) < 2) {
			m2.xhout = (uint16_t) ((m2.xhout & ~mask) | (data & mask));
			model2VideoHsync(m2.xhout);
			return;
		}
		break;
	case 0x106:
	case 0x116:
		if ((a & 0xffff) < 2) {
			m2.xvout = (uint16_t) ((m2.xvout & ~mask) | (data & mask));
			model2VideoVsync(m2.xvout);
			return;
		}
		break;
	case 0x107:
	case 0x117:
		if ((a & 0xffff) < 4) {
			return;
		}
		break;
	case 0x180:
		if ((a & 0xffff) < 0x4000) {
			uint32_t v = le32(m2.palette + (a & 0x3ffc));
			v = (v & ~mask) | (data & mask);
			memcpy(m2.palette + (a & 0x3ffc), &v, 4);
			// each word written sets its pen (MAME's palette_w), with the color table as it is now
			if (mask & 0xffff) {
				model2VideoPaletteWrite(&videoRam, (a & 0x3ffc) >> 1);
			}
			if (mask & 0xffff0000) {
				model2VideoPaletteWrite(&videoRam, ((a & 0x3ffc) >> 1) + 1);
			}
			return;
		}
		break;
	case 0x181:
		if ((a & 0xffff) < 0xc000) {
			uint32_t v = le32(m2.colorXlat + (a & 0xfffc));
			v = (v & ~mask) | (data & mask);
			memcpy(m2.colorXlat + (a & 0xfffc), &v, 4);
			if (mask & 0xffff) {
				model2VideoColorXlatWrite((a & 0xfffc) >> 1);
			}
			if (mask & 0xffff0000) {
				model2VideoColorXlatWrite(((a & 0xfffc) >> 1) + 1);
			}
			return;
		}
		if ((a & 0xffff) == 0xc000) {
			m2.zclip = data;
			model2VideoZclip(data);
			return;
		}
		break;
	case 0x1a0:
	case 0x1a1:
		if ((a & 0xffff) < 0x4000) {
			for (int b = 0; b < 4; b++) {
				if (mask >> (8 * b) & 0xff) {
					m2.comm[(a & 0x3ffc) + (uint32_t) b] = (uint8_t) (data >> (8 * b));
				}
			}
			return;
		}
		if ((a & 0xffff) == 0x4000) {
			if (mask & 0xff) {
				linkCn(data & 1);
			}
			if (mask & 0xff0000) {
				m2.commFg = (data >> 16) & 1;
			}
			return;
		}
		break;
	case 0x1c0:
		if (crx) {
			if ((a & 0xffff) < 0x20) {
				int const o = (int) ((a & 0x1f) >> 1) & ~1;
				if (mask & 0xff) {
					ioWrite(o, (uint8_t) data);
				}
				if (mask & 0xff0000) {
					ioWrite(o | 1, (uint8_t) (data >> 16));
				}
				return;
			}
			if ((a & 0xffff) == 0x40) {
				return;  // MAME's nopw
			}
			break;
		}
		if ((a & 0xffff) < 0x1000) {
			uint32_t const o = ((a & 0xfff) >> 1) & 0x7fe;
			if (mask & 0xff) {
				m2.dpram[o] = (uint8_t) data;
			}
			if (mask & 0xff0000) {
				m2.dpram[o | 1] = (uint8_t) (data >> 16);
			}
			return;
		}
		break;
	case 0x9c:
		if (sharcBoard && (a & 0xffff) < 8) {
			edgesToNow();
			if (mask & 0xff) {
				int const r = (int) (a >> 2) & 1;
				model2Counts.soundBytes += r == 0;
				i8251Write(&m2.uart, r, (uint8_t) data);
			}
			return;
		}
		break;
	case 0x1c8:
		if ((a & 0xffff) == 0 && !sharcBoard) {
			edgesToNow();
			if (mask & 0xff) {
				model2Counts.soundBytes++;
				i8251Write(&m2.uart, 0, (uint8_t) data);
			}
			if (mask & 0xff0000) {
				i8251Write(&m2.uart, 1, (uint8_t) (data >> 16));
			}
			return;
		}
		break;
	case 0x1d8:
		if (comp5838 && (a & 0xffff) < 0x8000) {
			uint32_t const o = a & 0x7ffc;
			if (o == 0x7ff0) {
				m2.compSource = ((m2.compSource & ~mask) | (data & mask)) & 0x7fffff;  // MAME's srcaddr_w
				return;
			}
			if (o == 0x7ff4) {
				return;  // its tables (MAME's write to the chip for these sets), which MAME's stand-in doesn't use
			}
			uint32_t v = le32(m2.protRam + o);
			v = (v & ~mask) | (data & mask);
			memcpy(m2.protRam + o, &v, 4);
			return;
		}
		break;
	case 0x1d9:
		if (cryptKey && (a & 0xffff) < 0x10) {
			if (mask & 0xffff) {
				crypt5881Write(&m2.crypt, (int) (a & 0xc), (uint16_t) data);
			}
			if (mask & 0xffff0000) {
				crypt5881Write(&m2.crypt, (int) (a & 0xc) | 2, (uint16_t) (data >> 16));
			}
			return;
		}
		break;
	case 0x1d0:
		if ((a & 0xffff) < 0x4000) {
			uint32_t v = le32(m2.backup + (a & 0x3ffc));
			v = (v & ~mask) | (data & mask);
			memcpy(m2.backup + (a & 0x3ffc), &v, 4);
			return;
		}
		break;
	case 0x1140:
		if (newMap) {
			uint32_t const o = (a & 0xfffc) >> 1;
			if (mask & 0xff) {
				m2.luma[o] = (uint8_t) data;
			}
			if (mask & 0xff0000) {
				m2.luma[o | 1] = (uint8_t) (data >> 16);
			}
			return;
		}
		break;
	case 0x1280:
	case 0x1281:
		if (newMap) {
			break;
		}
		if (mask & 0xff) {
			m2.luma[(a >> 2) & 0x7fff] = (uint8_t) data;
		}
		return;
	}
	if (a >= 0x10000000 && a < 0x10200000) {
		m2.renderTest = data & 1;
		m2.renderMode = (data >> 2) & 1;
		m2.renderUnk = (data >> 14) & 1;
		return;
	}
	if (newMap && a >= 0x11000000 && a < 0x11400000) {
		// 2B- and 2C-CRX's texture RAM, written as words: each sheet's megabyte twice.
		int const t = (a >> 21) & 1;
		uint32_t const byte = a & 0xffffc;
		uint32_t v = le32(m2.texture[t] + byte);
		v = (v & ~mask) | (data & mask);
		memcpy(m2.texture[t] + byte, &v, 4);
		texDirty |= 1ull << (t * 32 + (byte >> 16));
		return;
	}
	if (!newMap && a >= 0x12000000 && a < 0x12800000) {
		// Texture RAM: a word's low half goes to half of the word at half the offset.
		int const t = (a >> 22) & 1;
		uint32_t const offset = (a & 0x1fffff) >> 2;
		uint32_t const byte = 4 * (offset >> 1) + 2 * (offset & 1);
		uint8_t* w = m2.texture[t] + byte;
		w[0] = (uint8_t) data;
		w[1] = (uint8_t) (data >> 8);
		texDirty |= 1ull << (t * 32 + (byte >> 16));
		return;
	}
	model2Counts.unmapped++;
	model2Counts.unmappedAt = a;
}

// ---- The i960's bus

// ---- The i960's recompiler (cpu/i960/jit.h), when built with it: the bus tells it of stores to the RAM
// it compiled code from, and of the exact CPU's accesses while it probes a waiting loop.

// Balanced and Fast (model2SetBatched): the recompiler runs the i960, and the clock edges of the serial
// link to the sound board run in a batch at each slice's end (runEvents) rather than each ending a slice
// of its own.
static bool batched;

#ifdef ARQMDL_JIT
#include "cpu/i960/jit.h"

static struct Jit* m2Jit;
static const uint8_t* jitPages;  // jitCodePages(m2Jit), while the recompiler runs the i960 (jitOn)
static bool jitProbe;            // jitIdleProbing(m2Jit), while the exact CPU steps for the recompiler
static FILE* runLog;             // ARQMDL_RUNLOG (logRun)
static uint64_t runCount;

#define JIT_READ(a, size, v) \
	do { \
		if (jitProbe) \
			jitIdleRead(m2Jit, (a), (size), (v)); \
	} while (0)
#define JIT_WRITE(a, v, size) \
	do { \
		if (jitProbe) \
			jitIdleWrite(m2Jit, (a), (v), (size)); \
	} while (0)
#define JIT_STORED(a, size) \
	do { \
		if (jitPages && jitPages[(a) >> PAGE_SHIFT]) \
			jitCodeWritten(m2Jit, (a), (size)); \
	} while (0)
#else
#define JIT_READ(a, size, v) ((void) 0)
#define JIT_WRITE(a, v, size) ((void) 0)
#define JIT_STORED(a, size) ((void) 0)
#endif

static inline uint8_t rd8(uint32_t a) {
	const uint8_t* p = readPage[a >> PAGE_SHIFT];
	uint8_t v;
	if (p) {
		v = p[a & 0xffff];
	} else {
		v = (uint8_t) (regRead(a & ~3u, 0xffu << (8 * (a & 3))) >> (8 * (a & 3)));
	}
	JIT_READ(a, 1, v);
	return v;
}

static inline uint16_t rd16(uint32_t a) {
	const uint8_t* p = readPage[a >> PAGE_SHIFT];
	uint16_t v;
	if (p) {
		memcpy(&v, p + (a & 0xffff), 2);
	} else {
		v = (uint16_t) (regRead(a & ~3u, 0xffffu << (8 * (a & 2))) >> (8 * (a & 2)));
	}
	JIT_READ(a, 2, v);
	return v;
}

static inline uint32_t rd32(uint32_t a) {
	const uint8_t* p = readPage[a >> PAGE_SHIFT];
	uint32_t v;
	if (p) {
		v = le32(p + (a & 0xffff));
	} else {
		v = regRead(a, 0xffffffff);
	}
	JIT_READ(a, 4, v);
	return v;
}

static inline void wr8(uint32_t a, uint8_t v) {
	JIT_WRITE(a, v, 1);
	uint8_t* p = writePage[a >> PAGE_SHIFT];
	if (p) {
		p[a & 0xffff] = v;
		JIT_STORED(a, 1);
		return;
	}
	regWrite(a & ~3u, (uint32_t) v << (8 * (a & 3)), 0xffu << (8 * (a & 3)));
}

static inline void wr16(uint32_t a, uint16_t v) {
	JIT_WRITE(a, v, 2);
	uint8_t* p = writePage[a >> PAGE_SHIFT];
	if (p) {
		memcpy(p + (a & 0xffff), &v, 2);
		JIT_STORED(a, 2);
		return;
	}
	regWrite(a & ~3u, (uint32_t) v << (8 * (a & 2)), 0xffffu << (8 * (a & 2)));
}

static inline void wr32(uint32_t a, uint32_t v) {
	JIT_WRITE(a, v, 4);
	uint8_t* p = writePage[a >> PAGE_SHIFT];
	if (p) {
		memcpy(p + (a & 0xffff), &v, 4);
		JIT_STORED(a, 4);
		return;
	}
	regWrite(a, v, 0xffffffff);
}

// An instruction MAME's i960 doesn't have stops the board for good, as in model1.c.
#if defined(__GNUC__) && !defined(__clang__)
static void* fatalJump[5];
#define FATAL_SET() __builtin_setjmp(fatalJump)
#define FATAL_JUMP() __builtin_longjmp(fatalJump, 1)
#else
static jmp_buf fatalJump;
#define FATAL_SET() setjmp(fatalJump)
#define FATAL_JUMP() longjmp(fatalJump, 1)
#endif

#if defined(__GNUC__)
__attribute__((noinline, cold, noreturn))
#endif
static void fatalStop(void) {
	FATAL_JUMP();
}

static FILE* traceFile;
static void traceLine(void);

#define I960_FETCH(a) rd32(a)
#define I960_READ8(a) rd8(a)
#define I960_READ16(a) rd16(a)
#define I960_READ32(a) rd32(a)
#define I960_WRITE8(a, v) wr8((a), (uint8_t) (v))
#define I960_WRITE16(a, v) wr16((a), (uint16_t) (v))
#define I960_WRITE32(a, v) wr32((a), (uint32_t) (v))
#define I960_BURST(a) burstAt(a)
#define I960_FATAL(...) \
	(snprintf(model2Counts.fatalText, sizeof(model2Counts.fatalText), __VA_ARGS__), fatalStop())
#define I960_HOOK() \
	do { \
		if (traceFile) \
			traceLine(); \
	} while (0)

#include "cpu/i960/i960.inc"

// A read of the TGP's empty output FIFO: the i960's instruction is run again once it has something.
static void i960StallNow(void) {
	i960Stall();
}

// One line per instruction: "I", IP, AC, PC, r0 to r15 and g0 to g15, and the i960's cycles so far, as
// tools/mametrace.lua has MAME write them.
static void traceLine(void) {
	fprintf(traceFile, "I %08X %08X %08X", i960.IP, i960.AC, i960.PC);
	for (int r = 0; r < 32; r++) {
		fprintf(traceFile, " %08X", i960.r[r]);
	}
	fprintf(traceFile, " %llu\n", (unsigned long long) (m2.i960Total + (uint64_t) (int64_t) (runCycles - i960.icount)));
}

void model2Trace(FILE* file) {
	traceFile = file;
}

#ifdef ARQMDL_JIT
// What the recompiler asks of the board (struct I960Board).

static void jitStep(void) {
	jitProbe = jitIdleProbing(m2Jit);
	i960Step();
	jitProbe = false;
}

static void jitExecute(uint32_t opcode) {
	i960_execute_op(opcode);
}

static uint32_t jitRead(uint32_t a, int size) {
	switch (size) {
	case 4:
		return i960_read_dword_unaligned(a);
	case 2:
		return i960_read_word_unaligned(a);
	case -2:
		return (uint32_t) (int32_t) (int16_t) i960_read_word_unaligned(a);
	case -1:
		return (uint32_t) (int32_t) (int8_t) I960_READ8(a);
	default:
		return I960_READ8(a);
	}
}

static void jitWrite(uint32_t a, uint32_t v, int size) {
	switch (size) {
	case 4:
		i960_write_dword_unaligned(a, v);
		break;
	case 2:
		i960_write_word_unaligned(a, (uint16_t) v);
		break;
	default:
		I960_WRITE8(a, (uint8_t) v);
		break;
	}
}

// The pages where every load or store of several words goes from word to word (burstAt).
static uint8_t jitBurst[PAGES];

// ARQMDL_JIT in the environment: 0 for no recompiler, 1 for it in every mode (Exact too, where it does
// just what the exact CPU does: for checking it against that), else -1: in Balanced and Fast.
static int jitWanted = -1;

static bool jitOn(void) {
	return jitWanted < 0 ? batched : jitWanted > 0;
}

// A recompiler for the i960 from power-on, unless ARQMDL_JIT is 0 in the environment. Code runs from the
// program ROM, its mirror beside the low RAM, and the two RAMs.
static void jitStart(void) {
	if (m2Jit) {
		jitDeinit(m2Jit);
		m2Jit = NULL;
		jitPages = NULL;
	}
	if (!runLog && getenv("ARQMDL_RUNLOG")) {
		runLog = fopen(getenv("ARQMDL_RUNLOG"), "w");
	}
	runCount = 0;
	const char* env = getenv("ARQMDL_JIT");
	jitWanted = !env ? -1 : !strcmp(env, "0") ? 0 : !strcmp(env, "1") ? 1 : -1;
	if (!jitWanted) {
		return;
	}
	for (uint32_t p = 0; p < PAGES; p++) {
		uint32_t const a = p << PAGE_SHIFT;
		// (Where burstAt changes within a page, it does so once.)
		jitBurst[p] = burstPage[p] && burstAt(a) && burstAt(a + 0xfffc);
	}
	struct I960Board board = {
		.cpu = &i960,
		.readPage = readPage,
		.writePage = writePage,
		.burstPage = jitBurst,
		.step = jitStep,
		.execute = jitExecute,
		.read = jitRead,
		.write = jitWrite,
		.frame = &m2.frame,
	};
	board.code[board.codeCount++] = (struct JitCodeMemory) {0x000000, 0x200000, mainRom, false};
	board.code[board.codeCount++] = (struct JitCodeMemory) {0x200000, crx ? 0x40000 : 0x20000, m2.lowRam, true};
	if (!crx) {
		board.code[board.codeCount++] = (struct JitCodeMemory) {0x220000, 0x20000, mainRom + 0x20000, false};
	}
	board.code[board.codeCount++] = (struct JitCodeMemory) {0x500000, 0x100000, m2.workRam, true};
	m2Jit = jitInit(&board);
	jitPages = m2Jit && jitOn() ? jitCodePages(m2Jit) : NULL;
}

// Turns the recompiler on or off for the mode. While it is off the bus doesn't tell it of stores, so
// what it compiled from the RAMs may be stale when it comes back on: it starts again, as after a state
// load.
static void jitMode(void) {
	if (m2Jit && jitOn() != (jitPages != NULL)) {
		if (jitOn()) {
			jitStateLoaded(m2Jit, true);
		}
		jitPages = jitOn() ? jitCodePages(m2Jit) : NULL;
	}
}

void model2Unload(void) {
	if (m2Jit) {
		jitDeinit(m2Jit);
		m2Jit = NULL;
		jitPages = NULL;
	}
}
#else
void model2Unload(void) {
}
#endif

// ---- Power-on (MAME's device and machine resets, in its order)

// The original board's I/O board writes port E: the drive board's command, at the I/O board's time.
static void ioDriveWrite(uint8_t data, uint64_t at) {
	driveCommand(data, at * M2_SUB_UNITS);
}

// ---- The drawing, here or on a thread of its own

// On its thread the drawing works from a copy of the memory it reads, made as the field is drawn, while
// the board runs on: the texture sheets' pages written since the last copy, the rest whole (under 0.7
// MB), and the frame buffer it shows when the render mode's test bit is set.
static struct {
	uint8_t tile[sizeof(m2.tile)];
	uint8_t chars[sizeof(m2.chars)];
	uint8_t palette[sizeof(m2.palette)];
	uint8_t colorXlat[sizeof(m2.colorXlat)];
	uint8_t luma[sizeof(m2.luma)];
	uint8_t texture[2][sizeof(m2.texture[0])];
	uint8_t frameBuffer[sizeof(m2.frameBuffer[0])];
} drawCopy;
static struct Model2VideoRam drawRam;
static bool drawTest;
static uint64_t drawFrame;

static void drawJob(void) {
	model2VideoDraw(&drawRam, drawTest, drawFrame, mdlVideo);
}

// The drawing done, wherever it was.
static void drawWait(void) {
	if (drawThreaded) {
		mdlThreadWait(MDL_THREAD_DRAW);
	}
}

// Where fields go for a GPU renderer (model2SetScene), or NULL.
static struct Model2Scene* scene;

static void drawField(void) {
	model2VideoDrawBegin(&videoRam);
	if (scene) {
		scene->textureDirty |= texDirty;  // (the pages the copy below takes, or the RAM itself)
	}
	if (!drawThreaded) {
		if (scene) {
			texDirty = 0;
		}
		model2VideoDraw(&videoRam, m2.renderTest, m2.frame, mdlVideo);
		return;
	}
	_Static_assert(sizeof(m2.texture[0]) == 32 << 16, "texDirty: 32 pages a sheet");
	memcpy(drawCopy.tile, m2.tile, sizeof(m2.tile));
	memcpy(drawCopy.chars, m2.chars, sizeof(m2.chars));
	memcpy(drawCopy.palette, m2.palette, sizeof(m2.palette));
	memcpy(drawCopy.colorXlat, m2.colorXlat, sizeof(m2.colorXlat));
	memcpy(drawCopy.luma, m2.luma, sizeof(m2.luma));
	for (uint64_t dirty = texDirty; dirty; dirty &= dirty - 1) {
		int const i = __builtin_ctzll(dirty), t = i >> 5;
		size_t const at = (size_t) (i & 31) << 16;
		memcpy(drawCopy.texture[t] + at, m2.texture[t] + at, (size_t) 1 << 16);
	}
	texDirty = 0;
	drawRam = videoRam;
	drawRam.tile = drawCopy.tile;
	drawRam.chars = drawCopy.chars;
	drawRam.palette = drawCopy.palette;
	drawRam.colorXlat = drawCopy.colorXlat;
	drawRam.luma = drawCopy.luma;
	drawRam.texture[0] = drawCopy.texture[0];
	drawRam.texture[1] = drawCopy.texture[1];
	drawTest = m2.renderTest;
	drawFrame = m2.frame;
	if (drawTest) {
		memcpy(drawCopy.frameBuffer, m2.frameBuffer[drawFrame & 1], sizeof(drawCopy.frameBuffer));
	}
	drawRam.frameBuffer[0] = drawRam.frameBuffer[1] = drawCopy.frameBuffer;
	mdlThreadRun(MDL_THREAD_DRAW, drawJob);
}

void model2SetDrawing(int lines, bool thread) {
	drawWait();
	texDirty = ~0ull;
	frameLines = lines > 0 && lines < M2_LINES ? lines : 0;
	if (thread) {
		drawThreaded = mdlThreadStart(MDL_THREAD_DRAW);
	} else {
		mdlThreadStop(MDL_THREAD_DRAW);
		drawThreaded = false;
	}
	// With four cores or more, one more for the polygons' even rows.
	model2VideoBands(drawThreaded && sysconf(_SC_NPROCESSORS_ONLN) >= 4);
}

void model2SetScene(struct Model2Scene* s) {
	drawWait();
	scene = s;
	model2VideoScene(s);
	texDirty = ~0ull;
	if (s) {
		s->textureDirty = ~0ull;
	}
}

void model2SetBatched(bool on) {
	batched = on;
#ifdef ARQMDL_JIT
	jitMode();
#endif
}

void model2Power(void) {
	drawWait();
	fieldDrawn = false;
	texDirty = ~0ull;
	model2Active = true;
	crx = mdlGame.set->board == MDL_MODEL2A || mdlGame.set->board == MDL_MODEL2B || mdlGame.set->board == MDL_MODEL2C;
	sharcBoard = mdlGame.set->board == MDL_MODEL2B;
	tgpx4Board = mdlGame.set->board == MDL_MODEL2C;
	newMap = sharcBoard || tgpx4Board;
	coproFine = sharcBoard ? M2_SHARC_FINE : tgpx4Board ? M2_TGPX4_FINE : M2_TGP_FINE;
	cryptKey = mdlGame.key5881;
	comp5838 = (mdlGame.set->features & MDL_COMP5838) && !cryptKey;
	bootPic = (mdlGame.set->features & MDL_BOOT_PIC) != 0;
	const struct MdlRegionData* const prot = &mdlGame.region[MDL_REGION_PROT_DATA];
	overlay = prot->data && prot->size >= 0x300000 ? prot->data : NULL;
	fourPlayers = mdlGame.set->features & MDL_FOUR_PLAYERS;
	serialGuns = mdlGame.set->features & MDL_SERIAL_GUNS;
	driveEcho = mdlGame.set->features & MDL_DRIVE_ECHO;
	skiBoard = skiSet(mdlGame.set->name);
	seatBoard = seatSet(mdlGame.set->name);
	if (comp5838) {
		compFind();
	}
	memset(&m2, 0, sizeof(m2));
	memset(&model2Counts, 0, sizeof(model2Counts));
	tgpPassTo = 0;
	model2VideoPower();
	memset(&model2VideoCounts, 0, sizeof(model2VideoCounts));
	const struct MdlRegionData* polyRom = &mdlGame.region[MDL_REGION_POLYGONS];
	const struct MdlRegionData* texRom = &mdlGame.region[MDL_REGION_TEXTURES];
	videoRam = (struct Model2VideoRam) {
		.bufferRam = m2.bufferRam,
		.tile = m2.tile,
		.chars = m2.chars,
		.palette = m2.palette,
		.colorXlat = m2.colorXlat,
		.luma = m2.luma,
		.texture = {m2.texture[0], m2.texture[1]},
		.frameBuffer = {m2.frameBuffer[0], m2.frameBuffer[1]},
		.polyRom = polyRom->data,
		.polyRomSize = polyRom->data ? (uint32_t) polyRom->size : 0,
		.texRom = texRom->data,
		.texRomSize = texRom->data ? (uint32_t) texRom->size : 0,
	};
	const struct MdlRegionData* rom = &mdlGame.region[MDL_REGION_MAINCPU];
	const struct MdlRegionData* data = &mdlGame.region[MDL_REGION_MAIN_DATA];
	const struct MdlRegionData* cdata = &mdlGame.region[MDL_REGION_COPRO_DATA];
	const struct MdlRegionData* tables = &mdlGame.region[MDL_REGION_COPRO_TGP_TABLES];
	static uint8_t emptyRom[0x200000];
	static uint8_t emptyData[0x2000000];
	mainRom = rom->data && rom->size >= 0x200000 ? rom->data : emptyRom;
	mainData = data->data && data->size >= 0x2000000 ? data->data : emptyData;
	mainDataSize = 0x2000000;
	coproData = NULL;
	coproDataWords = 0;
	if (cdata->data && cdata->size >= 4 && !(cdata->size & (cdata->size - 1))) {
		coproData = cdata->data;
		coproDataWords = cdata->size / 4;
	}
	memset(tgpTables, 0, sizeof(tgpTables));
	for (uint32_t i = 0; tables->data && i < 0x10000 && i * 4 + 4 <= tables->size; i++) {
		tgpTables[i] = le32(tables->data + i * 4);
	}
	// The battery-backed RAM starts all ones (MAME's NVRAM_DEFAULT_ALL_1), or as the set's "backup1"
	// region has it, where it has one (MAME's nvram device takes its default from its region).
	memset(m2.backup, 0xff, 0x4000);
	const struct MdlRegionData* backup = &mdlGame.region[MDL_REGION_BACKUP1];
	if (backup->data) {
		memcpy(m2.backup, backup->data, backup->size < 0x4000 ? backup->size : 0x4000);
	}
	mapMemory();
	// The i960 reads its start from the ROM.
	running = RUN_NONE;
	runCycles = 0;
	i960Reset();
#ifdef ARQMDL_JIT
	jitStart();
#endif
	mb86233Power();
	m2.i960Halt.at = m2.tgpHalt.at = m2.irqSyncAt = NEVER_AT;
	m2.intEnaAt = NEVER_AT;
	for (int i = 0; i < 4; i++) {
		m2.timerVal[i] = 0xfffff;
		m2.timerAt[i] = NEVER_AT;
	}
	// The screen, as Model 1's (the same raw timing in MAME).
	m2.line = M2_VBLANK_LINE;
	m2.lineAt = M2_LINE_UNITS;
	m2.edgeAt = M2_EDGE_UNITS;
	rareChanged();
	// The I/O board, of either kind, with the cabinet's controls at rest.
	struct Model1IoInputs* in = &model1ioInputs;
	memcpy(in->digital, mdlGame.set->digital, sizeof(in->digital));
	memcpy(in->analog, mdlGame.set->analog, sizeof(in->analog));
	in->buttons = 0x0f;
	memset(in->dsw, 0xff, sizeof(in->dsw));
	const struct MdlRegionData* bios = &mdlGame.region[MDL_REGION_IOBOARD_IOCPU];
	const struct MdlRegionData* eeprom = &mdlGame.region[MDL_REGION_IOBOARD_EEPROM];
	model1ioInstructions = 0;
	if (crx) {
		model1ioPower(false, false, NULL, 0, NULL, 0, m2.dpram);  // none: the 315-5649 is on the board
		const struct MdlRegionData* ee = &mdlGame.region[MDL_REGION_EEPROM];
		ee93c46Power(&m2.eeprom, ee->data, ee->data ? ee->size : 0);
		m2.ioPortConfig = 0xff;  // the 315-5649's ports all inputs (its reset)
	} else {
		model1ioPower(mdlGame.set->features & MDL_IO2, false, bios->data, bios->size, eeprom->data, eeprom->size, m2.dpram);
		model1ioDriveWrite = ioDriveWrite;  // its port E: the drive board's command
	}
	// The link: the sound board (made first), then the main board's end of it.
	i8251Lines[0] = (struct I8251Lines) {uartTxd, uartReadyLine, uartReadyLine};
	i8251Power(&m2.uart, 0);
	sndBoth = false;
	model1sndPower();
	model2sndPower();
	sndBoth = crx && model1sndRunning();
	extraSnd = dsbPower() | dsb2Power();
	i8251Reset(&m2.uart);
	// The board's own reset: the link's CTS low, the buffer RAM filled, the FIFOs emptied, the lines set,
	// and the TGP halted until it has a program.
	i8251WriteCts(&m2.uart, 0);
	for (uint32_t i = 0; i < sizeof(m2.bufferRam); i += 4) {
		uint32_t const v = 0x07800f0f;
		memcpy(m2.bufferRam + i, &v, 4);
	}
	fifoReset(&m2.fifoIn, sharcBoard ? 16 : 8);
	fifoReset(&m2.fifoOut, sharcBoard ? 16 : 8);
	irqUpdate();
	m2.tgpHalted = true;
	m2.flagSyncAt = NEVER_AT;
	if (sharcBoard) {
		// The SHARC waits for its program from the i960 (MAME's host boot), told its input FIFO is
		// empty and its output FIFO not full.
		sharcLogLeft = getenv("ARQMDL_SHARCLOG") ? 200 : 0;
		sharcPower();
		sharcReset(SHARC_BOOT_HOST);
		sharcSetFlagInput(0, 1);
		sharcSetFlagInput(1, 0);
	}
	if (tgpx4Board) {
		// Halted until the i960 boots it (MAME's machine_reset), from address 0.
		mb86235Power();
		mb86235Reset();
	}
}

// ---- Running

#ifdef ARQMDL_JIT
// ARQMDL_RUNLOG=file: for comparing the recompiler with the exact CPU, a line per run of the i960 with its
// state (not PIP and stalled, which compiled code doesn't keep between instructions), its cycles and a
// hash of the RAMs code runs from.
static uint32_t ramHash(const uint8_t* p, size_t n) {
	uint32_t h = 2166136261u;
	for (size_t i = 0; i < n; i += 4) {
		h = (h ^ le32(p + i)) * 16777619u;
	}
	return h;
}

static void logRun(int32_t cycles) {
	fprintf(runLog, "%llu %d %d %08X %08X %08X", (unsigned long long) runCount++, cycles, runCycles - i960.icount, i960.IP, i960.AC, i960.PC);
	for (int r = 0; r < 32; r++) {
		fprintf(runLog, " %08X", i960.r[r]);
	}
	// (The RAMs every 64 runs: hashing them is slow.)
	if (!(runCount & 63)) {
		fprintf(runLog, " %08X %08X", ramHash(m2.workRam, sizeof(m2.workRam)), ramHash(m2.lowRam, sizeof(m2.lowRam)));
	}
	fputc('\n', runLog);
}
#endif

static OUT_OF_LINE int32_t i960RunCycles(int32_t cycles) {
	running = RUN_I960;
	runCycles = cycles;
	i960.icount = 0;
#ifdef ARQMDL_JIT
	// (A trace is the exact CPU's, instruction by instruction.)
	if (jitPages && !traceFile) {
		i960RunStart(cycles);
		jitRunLoop(m2Jit);
	} else {
		i960Run(cycles);
	}
	running = RUN_NONE;
	if (runLog) {
		logRun(cycles);
	}
	return runCycles - i960.icount;
#endif
	i960Run(cycles);
	running = RUN_NONE;
	return runCycles - i960.icount;
}

static uint64_t runI960(uint64_t target) {
	uint64_t const local = m2.i960Total * M2_I960_UNITS;
	if (target < local + M2_I960_UNITS) {
		return target;
	}
	int32_t const cycles = (int32_t) ((target - local) / M2_I960_UNITS);
	int32_t ran = cycles;
	if (!m2.i960Halted && !m2.stopped) {
		ran = i960RunCycles(cycles);
	} else if (m2.i960Halted) {
		model2Counts.i960Halted += (uint64_t) ran;
	}
	m2.i960Total += (uint64_t) ran;
	uint64_t const now = m2.i960Total * M2_I960_UNITS;
	if (now < target) {
		return now > m2.time ? now : m2.time;
	}
	return target;
}

static OUT_OF_LINE int32_t tgpRunCycles(int32_t cycles) {
	running = RUN_TGP;
	runCycles = cycles;
	if (sharcBoard) {
		sharc.icount = 0;
		sharcRun(cycles);
		running = RUN_NONE;
		return runCycles - sharc.icount;
	}
	if (tgpx4Board) {
		mb86235.icount = 0;
		mb86235Run(cycles);
		running = RUN_NONE;
		return runCycles - mb86235.icount;
	}
	tgp.icount = cycles;
	mb86233Run();
	running = RUN_NONE;
	return runCycles - tgp.icount;
}

static void tgpPass(uint64_t target) {
	int64_t const left = tgpFineTo(target, m2.tgpTotal);
	if (left >= coproFine) {
		uint64_t const n = (uint64_t) left / coproFine;
		model2Counts.tgpHalted += n;
		m2.tgpTotal += n;
		if (sharcBoard) {
			sharcAdvanceHalted((int) n);
		}
	}
}

static inline void tgpCatchUp(void) {
	if (tgpPassTo) {
		tgpPass(tgpPassTo);
		tgpPassTo = 0;
	}
}

static uint64_t runTgp(uint64_t target) {
	tgpCatchUp();
	int64_t const left = tgpFineTo(target, m2.tgpTotal);
	if (left < coproFine) {
		return target;
	}
	int32_t const cycles = (int32_t) ((uint64_t) left / coproFine);
	int32_t ran = cycles;
	if (!m2.tgpHalted) {
		ran = tgpRunCycles(cycles);
		model2Counts.tgpCycles += (uint64_t) ran;
	} else {
		model2Counts.tgpHalted += (uint64_t) ran;
		if (sharcBoard) {
			sharcAdvanceHalted(ran);
		}
	}
	m2.tgpTotal += (uint64_t) ran;
	if (left - (int64_t) ran * coproFine > 0) {
		uint64_t const now = tgpUnits(m2.tgpTotal);
		return now > m2.time ? now : m2.time;
	}
	return target;
}

static bool frameDone;

static inline uint64_t earliest(uint64_t a, uint64_t b) {
	return a < b ? a : b;
}

static uint64_t rareEventAt(void) {
	if (rareStale) {
		uint64_t at = NEVER_AT;
		for (int i = 0; i < 4; i++) {
			if (m2.timerRun[i]) {
				at = earliest(at, m2.timerAt[i]);
			}
		}
		at = earliest(at, m2.intEnaAt);
		at = earliest(at, m2.fifoIn.syncEmptyAt);
		at = earliest(at, m2.fifoIn.syncFullAt);
		at = earliest(at, m2.fifoOut.syncEmptyAt);
		at = earliest(at, m2.fifoOut.syncFullAt);
		at = earliest(at, m2.i960Halt.at);
		at = earliest(at, m2.tgpHalt.at);
		at = earliest(at, m2.flagSyncAt);
		at = earliest(at, m2.irqSyncAt);
		rareAt = at;
		rareStale = false;
	}
	return rareAt;
}

static uint64_t nextEventAt(void) {
	return earliest(batched ? m2.lineAt : earliest(m2.edgeAt, m2.lineAt), rareEventAt());
}

static void runTimers(uint64_t now) {
	for (int i = 0; i < 4; i++) {
		if (m2.timerRun[i] && m2.timerAt[i] <= now) {
			m2.timerRun[i] = false;
			m2.timerAt[i] = NEVER_AT;
			m2.timerVal[i] = 0xfffff;
			rareChanged();
			irqRequest(1u << (i + 2));
		}
	}
	if (m2.intEnaAt <= now) {
		m2.intEnaAt = NEVER_AT;
		rareChanged();
		m2.intEna = m2.intEnaNext;
		soundReady();
	}
}

// A line's end: the vertical blank begins at M2_VBLANK_LINE with its interrupt, and its end is where
// the field would be drawn.
static void runLine(void) {
	m2.lineAt += M2_LINE_UNITS;
	if (++m2.line == M2_LINES) {
		m2.line = 0;
	}
	if (m2.line == 0 && m2.blankEnds) {
		m2.blankEnds = false;
		// The field is drawn as the blank ends (MAME's screen_update, before its frame number moves on).
		drawField();
		m2.frame++;
		model2Counts.pc = i960.IP;
		fieldDrawn = true;
	}
	if (fieldDrawn && m2.line == frameLines) {
		fieldDrawn = false;
		driveRunTo(nowAt());
		frameDone = true;
	}
	if (m2.line == M2_VBLANK_LINE) {
		m2.blankEnds = true;
		m2.frameNum = m2.frame;
		// The geometrizer takes the next list (every other field at 30 frames a second).
		if ((m2.videoControl & 1) == 0 || (m2.frameNum & 1) == 0) {
			drawWait();  // (the drawing reads the last list's polygons)
			model2VideoGeoParse(&videoRam, m2.geoReadStart);
		}
		irqRequest(1);
		driveVblank(nowAt());  // the drive board's Z80 too (MAME's irq0_line_hold on the screen's vblank)
		// The link board's frame (MAME's m2comm check_vint_irq).
		linkTick();
	}
}

static void runSyncs(uint64_t now) {
	for (bool again = true; again;) {
		again = false;
		if (m2.fifoIn.syncEmptyAt <= now) {
			fifoSyncEmpty(&m2.fifoIn, fifoTgpHalt());
			again = true;
		}
		if (m2.fifoIn.syncFullAt <= now) {
			fifoSyncFull(&m2.fifoIn, &m2.i960Halt);
			again = true;
		}
		if (m2.fifoOut.syncEmptyAt <= now) {
			fifoSyncEmpty(&m2.fifoOut, &m2.i960Halt);
			again = true;
		}
		if (m2.fifoOut.syncFullAt <= now) {
			fifoSyncFull(&m2.fifoOut, fifoTgpHalt());
			again = true;
		}
		if (m2.i960Halt.at <= now) {
			m2.i960Halted = m2.i960Halt.state;
			m2.i960Halt.at = NEVER_AT;
			rareChanged();
			again = true;
		}
		if (m2.tgpHalt.at <= now) {
			m2.tgpHalted = m2.tgpHalt.state;
			m2.tgpHalt.at = NEVER_AT;
			rareChanged();
			if (m2.tgpResetDue) {
				// MAME's pulse of the reset line, made with the halt's release.
				m2.tgpResetDue = false;
				tgpCatchUp();
				m2.tgpResetAt = m2.tgpTotal;
				mb86233Power();
			}
			again = true;
		}
		if (m2.flagSyncAt <= now) {
			// The SHARC's flags (MAME's sharc_update_inputs)
			m2.flagSyncAt = NEVER_AT;
			rareChanged();
			for (int n = 0; n < 4; n++) {
				if (m2.flagPending >> n & 1) {
					sharcSetFlagInput(n, m2.flagPendingVal >> n & 1);
				}
			}
			m2.flagPending = 0;
			again = true;
		}
		if (m2.irqSyncAt <= now) {
			m2.irqSyncAt = NEVER_AT;
			rareChanged();
			for (int i = 0; i < m2.irqQueued; i++) {
				i960SetInput(m2.irqQueue[i] >> 1, m2.irqQueue[i] & 1);
			}
			m2.irqQueued = 0;
		}
	}
}

// The serial link's clock edges due by now: one at a time in Exact, every one batched.
static void runEdges(uint64_t now) {
	do {
		int const level = (int) ((m2.edgeAt / M2_EDGE_UNITS) & 1);
		if (extraSnd) {
			// A digital sound board (last in MAME's order, as on Model 1) runs its part first, and takes the
			// edge after the rest.
			dsbRunTo(m2.edgeAt / M2_SUB_UNITS);  // (in the sound boards' units)
			dsb2RunTo(m2.edgeAt / M2_SUB_UNITS);
		}
		m2.edgeAt += M2_EDGE_UNITS;
		if (crx) {
			model2sndEdge(level);
		}
		if (!crx || sndBoth) {
			model1sndEdge(level);
		}
		i8251Txc(&m2.uart, level);
		i8251Rxc(&m2.uart, level);
		if (extraSnd) {
			dsbEdge(level);
			dsb2Edge(level);
		}
	} while (batched && m2.edgeAt <= now);
}

// Batched, the link's edges are brought up to the CPU's time before it reads or writes the link's chip,
// or the interrupts its ready lines ask for, so it sees them as they would be. An edge left until after
// the CPU acknowledged its interrupt asked for it again: one game's handler reads the request back and
// waited for ever, and another release of it took the interrupt where it doesn't expect one and stopped.
static void edgesToNow(void) {
	uint64_t const now = nowAt();
	if (batched && m2.edgeAt <= now) {
		runEdges(now);
	}
}

static OUT_OF_LINE void runEvents(void) {
	uint64_t const now = m2.time;
	if (batched && m2.edgeAt < now) {
		runEdges(now - 1);  // before what is due now: an interrupt enable turned off now was on for them
	}
	if (rareEventAt() <= now) {
		runTimers(now);
	}
	if (m2.edgeAt <= now) {
		runEdges(now);
	}
	if (m2.lineAt <= now) {
		runLine();
	}
	if (rareEventAt() <= now) {
		runSyncs(now);
	}
}

static void runSliceCpus(void) {
	uint64_t const end = nextEventAt();
	headAt = end;
	uint64_t target;
	if (m2.i960Halted && !m2.tgpHalted) {
		target = runI960(runTgp(end));
	} else {
		target = runI960(end);
		if (target == end && headAt == end && m2.tgpHalted && nextEventAt() == end) {
			tgpPassTo = end;
			m2.cpuAt = end;
			m2.eventsWaiting = true;
			return;
		}
		target = runTgp(target);
	}
	if (target < end && headAt == end && nextEventAt() == end && m2.i960Total * M2_I960_UNITS + M2_I960_UNITS > end &&
		tgpFineTo(end, m2.tgpTotal) < coproFine) {
		target = end;
	}
	m2.cpuAt = target;
	m2.eventsWaiting = true;
}

static void runSliceEvents(void) {
	m2.time = m2.cpuAt;
	m2.eventsWaiting = false;
	runEvents();
}

void model2SyncTo(uint64_t time) {
	time *= M2_SUB_UNITS;
	while (m2.cpuAt <= time) {
		if (!m2.eventsWaiting) {
			runSliceCpus();
		} else if (sndRunning() && sndTime() * M2_SUB_UNITS < m2.cpuAt) {
			sndStep();
		} else {
			runSliceEvents();
		}
	}
}

void model2SyncEvents(uint64_t time) {
	time *= M2_SUB_UNITS;
	for (;;) {
		if (m2.eventsWaiting) {
			if (m2.cpuAt > time) {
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

static OUT_OF_LINE void runFrame(void) {
	while (!frameDone) {
		bool const io = model1ioRunning(), snd = sndRunning();
		if (io && (!snd || model1ioTime() <= sndTime())) {
			model2SyncTo(model1ioTime());
			if (!frameDone) {
				model1ioStep();
			}
		} else if (snd) {
			sndStep();
		} else if (m2.eventsWaiting) {
			runSliceEvents();
		} else {
			runSliceCpus();
		}
	}
}

void model2RunFrame(void) {
	if (m2.stopped) {
		return;
	}
	frameDone = false;
	if (FATAL_SET()) {
		m2.stopped = true;
		model2Counts.fatal++;
		running = RUN_NONE;
		tgpCatchUp();
		drawWait();
		return;
	}
	runFrame();
	drawWait();
	tgpCatchUp();
}

bool model2Stopped(void) {
	return m2.stopped;
}

// ---- What is kept with the power off: the backup RAM, then the I/O board's EEPROM.

void model2NvramSave(uint8_t* data) {
	memcpy(data, m2.backup, 0x4000);
	if (crx) {
		ee93c46Save(&m2.eeprom, data + 0x4000);
	} else {
		model1ioEepromSave(data + 0x4000);
	}
}

void model2NvramLoad(const uint8_t* data) {
	memcpy(m2.backup, data, 0x4000);
	if (crx) {
		ee93c46Load(&m2.eeprom, data + 0x4000);
	} else {
		model1ioEepromLoad(data + 0x4000);
	}
}

// ---- Save states: the board, then Model 1's I/O and sound boards, the picture, 2A-CRX's sound board and
// the drive board, each part's size first

// (and, for a set with a digital sound board, the two kinds of it: two more parts, so that the other sets'
// states stay as they were)
enum { STATE_PARTS = 8 };

static unsigned stateParts(void) {
	return extraSnd ? 8 : 6;
}

static void stateSizes(uint32_t sizes[STATE_PARTS]) {
	sizes[0] = (uint32_t) sizeof(m2);
	sizes[1] = (uint32_t) model1ioStateSize();
	sizes[2] = (uint32_t) model1sndStateSize();
	sizes[3] = (uint32_t) model2VideoStateSize();
	sizes[4] = crx ? (uint32_t) model2sndStateSize() : 0;
	sizes[5] = (uint32_t) driveStateSize();
	sizes[6] = dsbPresent() ? (uint32_t) dsbStateSize() : 0;
	sizes[7] = dsb2Present() ? (uint32_t) dsb2StateSize() : 0;
}

size_t model2StateSize(void) {
	uint32_t sizes[STATE_PARTS];
	stateSizes(sizes);
	size_t total = stateParts() * sizeof(uint32_t);
	for (unsigned i = 0; i < stateParts(); i++) {
		total += sizes[i];
	}
	return total;
}

void model2StateSave(void* data) {
	drawWait();
	uint32_t sizes[STATE_PARTS];
	stateSizes(sizes);
	uint8_t* p = data;
	memcpy(p, sizes, stateParts() * sizeof(uint32_t));
	p += stateParts() * sizeof(uint32_t);
	// Each instruction sets the one before's address as it starts, and compiled code only where it's asked
	// for: what is left in it here depends on how the machine got here, and netplay compares states.
	m2.cpu.PIP = m2.cpu.IP;
	memcpy(p, &m2, sizeof(m2));
	p += sizes[0];
	model1ioStateSave(p);
	p += sizes[1];
	model1sndStateSave(p);
	p += sizes[2];
	model2VideoStateSave(p);
	p += sizes[3];
	if (crx) {
		model2sndStateSave(p);
	}
	p += sizes[4];
	driveStateSave(p);
	p += sizes[5];
	if (extraSnd) {
		if (dsbPresent()) {
			dsbStateSave(p);
		}
		p += sizes[6];
		if (dsb2Present()) {
			dsb2StateSave(p);
		}
	}
}

bool model2StateLoad(const void* data, size_t size) {
	drawWait();
	uint32_t sizes[STATE_PARTS], saved[STATE_PARTS];
	stateSizes(sizes);
	if (size < model2StateSize()) {
		return false;
	}
	const uint8_t* p = data;
	memcpy(saved, p, stateParts() * sizeof(uint32_t));
	if (memcmp(saved, sizes, stateParts() * sizeof(uint32_t))) {
		return false;
	}
	p += stateParts() * sizeof(uint32_t);
	memcpy(&m2, p, sizeof(m2));
	if (sharcBoard) {
		sharcStateLoaded();
	}
#ifdef ARQMDL_JIT
	// The RAMs code runs from came back with the rest.
	jitStateLoaded(m2Jit, true);
#endif
	texDirty = ~0ull;
	fieldDrawn = false;
	p += sizes[0];
	model1ioStateLoad(p);
	p += sizes[1];
	model1sndStateLoad(p);
	p += sizes[2];
	model2VideoStateLoad(p);
	p += sizes[3];
	if (crx) {
		model2sndStateLoad(p);
	}
	p += sizes[4];
	driveStateLoad(p);
	p += sizes[5];
	if (extraSnd) {
		if (dsbPresent()) {
			dsbStateLoad(p);
		}
		p += sizes[6];
		if (dsb2Present()) {
			dsb2StateLoad(p);
		}
	}
	// What isn't state: a slice's bookkeeping (none runs between frames).
	running = RUN_NONE;
	runCycles = 0;
	headAt = NEVER_AT;
	tgpPassTo = 0;
	rareChanged();
	return true;
}
