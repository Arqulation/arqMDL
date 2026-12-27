/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Follows MAME 0.289's model3.cpp, model3_m.cpp, model3_v.cpp, m3comm.cpp and 315_5649.cpp
 * (BSD-3-Clause; copyright R. Belmont, Ville Linde, MetalliC, Ariane Fugmann and others); see
 * LICENSES/BSD-3-Clause-MAME.txt. */

#include "model3.h"
#include "mdl.h"
#include "model1io.h"
#include "model3video.h"
#include "model3real3d.h"
#include "m3comm.h"
#include "m3drive.h"
#include "skiboard.h"
#include "model2snd.h"
#include "dsb.h"
#include "dsb2.h"
#include "cpu/ppc/ppc.h"
#include "crypt5881.h"
#include "eeprom93c46.h"
#include "i8251.h"
#include "lsi53c810.h"
#include "rtc72421.h"
#include "inline.h"
#include "mdlthread.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static void soundSync(void);
static void soundCatchUp(void);
static bool linkExact;  // the status read whole (model3SetLinkExact)

bool model3Active;
struct Model3Counts model3Counts;

// The mechanism board of one family's deluxe cabinets (see "The mechanism board" below): its program's
// state, as far as the main board sees it.
struct M3Mech {
	uint64_t tickAt;      // the PowerPC's cycle its next timer tick comes at
	uint8_t sample[4];    // the command lines at its last four ticks
	uint8_t sampled;      // ticks since power-on, modulo 4: where the next sample goes
	uint8_t command;      // the last command it took
	uint8_t status;       // bit 7 flips at each command taken, bit 4 ready, bits 5 and 6 faults
	uint8_t mode;         // which commands it takes (enum MechMode)
	uint8_t report;       // what it reports (enum MechReport)
	uint8_t value[2];     // the reported bytes, ports C and D
	uint8_t test;         // the link test's answer
	uint16_t initTicks;   // ticks left of the mechanism's initialisation, 0 when there's none
	uint8_t lines[3];     // what it drives: port B's high half, ports C and D
};

// The board's memory and chips: no pointers, so that a save state is a copy of it.
static struct M3 {
	struct PPC cpu;
	uint8_t ram[0x800000];      // big-endian, as the PowerPC sees it
	uint8_t backup[0x20000];    // the battery-backed RAM
	uint8_t protRam[0x20000];   // the 315-5881's RAM, on the sets with one
	struct M3Tilegen tilegen;
	struct M3Real3D real3d;

	// Time: the PowerPC's cycles. The field's line, and the cycle its line started at.
	uint32_t line;
	uint64_t lineStart;
	uint64_t edges;  // the serial link's clock edges (1 MHz: its 500 kHz cycles' halves) since power-on
	bool firstLine;  // MAME's scan timer starts at the line after the power-on's

	// The interrupt controller (MAME's m_irq_state, m_irq_enable) and the 53C810's or the DMA's line.
	uint8_t irqState, irqEnable;
	bool scsiIrq;

	// The bridge (an MPC105 or MPC106): its address register, its own registers and the PCI device and
	// register the address picks.
	uint32_t bridgeAddr;
	uint32_t bridgeRegs[0x40];
	uint8_t pciBus, pciDevice, pciFunction, pciReg;

	// The CROM bank at 0xff000000 (and, on the sets with one, the second at 0xc3000000): offsets into
	// the program ROMs, and the bank register as written.
	uint32_t cromBank, cromBank2;
	uint8_t cromBankReg;

	// The Real3D's JTAG port: its state machine, the devices on its chain (tapChain) and the bit it
	// presents on TDO, and TCK as last written.
	int32_t tapState;
	struct TapDevice {
		uint64_t shift;     // the register between TDI and TDO, its first bit out in bit 0
		uint32_t modeword;  // an ASIC's, as last updated
		uint8_t size;       // its length in bits
		uint8_t ir;         // the instruction
	} tap[17];
	uint8_t tdo, tck;
	// The Real3D's configuration registers (0x9c000000: its buffers' sizes in words, as Supermodel
	// reads them), the first three of which Mercury's instruction 9 reads and writes.
	uint32_t real3dConfig[4];

	// The 315-5649 (its ports A to G, their directions, its mode and next analog input) and the
	// controls bank its port A picks for port B (MAME's m_controls_bank).
	uint8_t ioPortValue[7], ioPortConfig, ioMode, ioAnalog, controlsBank;
	struct M3Mech mech;
	uint8_t wheelReport;  // the wheel board's report once its link test has started, 0 before
	struct SkiBoard ski;
	struct Eeprom93c46 eeprom;
	struct Rtc72421 rtc;

	// The serial link to the sound board, and when its interrupt next comes (while the control register's
	// bit 5 is set).
	struct I8251 uart;
	bool soundIrqEnable;
	uint64_t soundAt;

	// Step 2's Real3D DMA (MAME's real3d_dma_r and _w).
	uint32_t dmaSource, dmaDest, dmaData, dmaBusy;
	uint8_t dmaIrq, dmaEndian;
	uint64_t dmaBusyUntil;

	struct Lsi53c810 scsi;
	struct Crypt5881 crypt;

	// The Real3D's ping_pong bit (its status register's 0x02000000), which flips once a frame at the
	// line the tile generator's register 0x08 gives (Supermodel's behaviour).
	uint32_t flipLine;
	bool pingPong;
} m3;

// What doesn't change while a set runs: from the set, at power-on.
static const uint8_t* rom;  // the program ROMs (user1), big-endian
static uint32_t romSize;
static int step;            // 0x10, 0x15, 0x20 or 0x21
static uint32_t features;
static uint32_t cpuHz, lineCycles;
static uint32_t real3dId;
static bool mpc106, commBoard, has5881, hasMech, hasWheel, hasSki;
static uint32_t scsiBase;   // 0 for none
static FILE* traceFile;

// ---- The bus

static inline uint32_t be32(const uint8_t* p) {
	uint32_t v;
	memcpy(&v, p, 4);
	return __builtin_bswap32(v);
}

static inline void putBe32(uint8_t* p, uint32_t v) {
	v = __builtin_bswap32(v);
	memcpy(p, &v, 4);
}

static uint64_t ioRead64(uint32_t a, uint64_t mask);
static void ioWrite64(uint32_t a, uint64_t data, uint64_t mask);

// ---- The PowerPC's recompiler (cpu/ppc/jit.h), when built with it: the bus tells it of stores to the
// RAM where it has compiled code.
#ifdef ARQMDL_PPC_JIT
#include "cpu/ppc/jit.h"
static struct Jit* m3Jit;
static const uint8_t* jitPages;  // jitCodePages(m3Jit), while the recompiler runs the PowerPC
#define JIT_STORED(a, size) \
	do { \
		if (jitPages && jitPages[(a) >> 16]) \
			jitCodeWritten(m3Jit, (a), (size)); \
	} while (0)
#else
#define JIT_STORED(a, size) ((void) 0)
#endif

// A read of size bytes at a (aligned to it) through the 64-bit bus: the lanes it takes of the doubleword.
static OUT_OF_LINE uint32_t slowRead(uint32_t a, unsigned size) {
	unsigned const shift = (8 - (a & 7) - size) * 8;
	uint64_t const lanes = ((size == 4 ? 0xffffffffull : size == 2 ? 0xffffull : 0xffull)) << shift;
	return (uint32_t) ((ioRead64(a & ~7u, lanes) & lanes) >> shift);
}

static OUT_OF_LINE void slowWrite(uint32_t a, unsigned size, uint32_t v) {
	unsigned const shift = (8 - (a & 7) - size) * 8;
	uint64_t const lanes = ((size == 4 ? 0xffffffffull : size == 2 ? 0xffffull : 0xffull)) << shift;
	ioWrite64(a & ~7u, ((uint64_t) v << shift) & lanes, lanes);
}

static ALWAYS_INLINE uint32_t rd32(uint32_t a) {
	if (a < sizeof(m3.ram)) {
		return be32(m3.ram + a);
	}
	if (a >= 0xff800000) {
		return be32(rom + (a - 0xff800000));
	}
	return slowRead(a, 4);
}

static ALWAYS_INLINE uint32_t rd16(uint32_t a) {
	if (a < sizeof(m3.ram)) {
		return (uint32_t) (m3.ram[a] << 8 | m3.ram[a + 1]);
	}
	if (a >= 0xff800000) {
		return (uint32_t) (rom[a - 0xff800000] << 8 | rom[a - 0xff800000 + 1]);
	}
	return slowRead(a, 2);
}

static ALWAYS_INLINE uint32_t rd8(uint32_t a) {
	if (a < sizeof(m3.ram)) {
		return m3.ram[a];
	}
	if (a >= 0xff800000) {
		return rom[a - 0xff800000];
	}
	return slowRead(a, 1);
}

static ALWAYS_INLINE uint64_t rd64(uint32_t a) {
	if (a < sizeof(m3.ram)) {
		return (uint64_t) be32(m3.ram + a) << 32 | be32(m3.ram + a + 4);
	}
	return ioRead64(a, ~0ull);
}

static ALWAYS_INLINE void wr32(uint32_t a, uint32_t v) {
	if (a < sizeof(m3.ram)) {
		putBe32(m3.ram + a, v);
		JIT_STORED(a, 4);
		return;
	}
	slowWrite(a, 4, v);
}

static ALWAYS_INLINE void wr16(uint32_t a, uint32_t v) {
	if (a < sizeof(m3.ram)) {
		m3.ram[a] = (uint8_t) (v >> 8);
		m3.ram[a + 1] = (uint8_t) v;
		JIT_STORED(a, 2);
		return;
	}
	slowWrite(a, 2, v);
}

static ALWAYS_INLINE void wr8(uint32_t a, uint32_t v) {
	if (a < sizeof(m3.ram)) {
		m3.ram[a] = (uint8_t) v;
		JIT_STORED(a, 1);
		return;
	}
	slowWrite(a, 1, v);
}

static ALWAYS_INLINE void wr64(uint32_t a, uint64_t v) {
	if (a < sizeof(m3.ram)) {
		putBe32(m3.ram + a, (uint32_t) (v >> 32));
		putBe32(m3.ram + a + 4, (uint32_t) v);
		JIT_STORED(a, 8);
		return;
	}
	ioWrite64(a, v, ~0ull);
}

static void traceStep(void);

#define ppc m3.cpu
#define PPC_FETCH(a) rd32(a)
#ifdef ARQMDL_PPC_JIT
// While the recompiler probes an idle loop (cpu/ppc/jit.c), it sees the CPU's loads and stores.
static bool idleProbing;
static OUT_OF_LINE void probed(uint32_t a, int size, uint64_t v, bool store) {
	jitIdleAccess(m3Jit, a, size, v, store);
}
#define PROBED_READ(name, type, size) \
	static ALWAYS_INLINE type probed##name(uint32_t a) { \
		type const v = name(a); \
		if (__builtin_expect(idleProbing, 0)) probed(a, size, v, false); \
		return v; \
	}
#define PROBED_WRITE(name, type, size) \
	static ALWAYS_INLINE void probed##name(uint32_t a, type v) { \
		if (__builtin_expect(idleProbing, 0)) probed(a, size, v, true); \
		name(a, v); \
	}
PROBED_READ(rd8, uint32_t, 1)
PROBED_READ(rd16, uint32_t, 2)
PROBED_READ(rd32, uint32_t, 4)
PROBED_READ(rd64, uint64_t, 8)
PROBED_WRITE(wr8, uint32_t, 1)
PROBED_WRITE(wr16, uint32_t, 2)
PROBED_WRITE(wr32, uint32_t, 4)
PROBED_WRITE(wr64, uint64_t, 8)
#define PPC_READ8(a) probedrd8(a)
#define PPC_READ16(a) probedrd16(a)
#define PPC_READ32(a) probedrd32(a)
#define PPC_READ64(a) probedrd64(a)
#define PPC_WRITE8(a, v) probedwr8(a, v)
#define PPC_WRITE16(a, v) probedwr16(a, v)
#define PPC_WRITE32(a, v) probedwr32(a, v)
#define PPC_WRITE64(a, v) probedwr64(a, v)
#else
#define PPC_READ8(a) rd8(a)
#define PPC_READ16(a) rd16(a)
#define PPC_READ32(a) rd32(a)
#define PPC_READ64(a) rd64(a)
#define PPC_WRITE8(a, v) wr8(a, v)
#define PPC_WRITE16(a, v) wr16(a, v)
#define PPC_WRITE32(a, v) wr32(a, v)
#define PPC_WRITE64(a, v) wr64(a, v)
#endif
static FILE* stateLog;
static void stateLogOpen(void);
static void stateLogLine(uint32_t pc);
static bool pcProfiling;
static void pcProfileStep(void);
#define PPC_HOOK() do { \
	if (PPC_UNLIKELY(traceFile != NULL)) traceStep(); \
	if (PPC_UNLIKELY(stateLog != NULL)) stateLogLine(ppc.pc); \
	if (PPC_UNLIKELY(pcProfiling)) pcProfileStep(); \
} while (0)
#include "cpu/ppc/ppc.inc"

#ifdef ARQMDL_PPC_JIT
// The exact CPU for the recompiler: an instruction as ppcRun's loop runs it, and the instructions'
// loads and stores, an exception taken in either counted as ppcRun counts one.
static bool jitStep(void) {
	if (setjmp(ppc_jmp)) {
		ppc.insn++;
		ppc.cycles++;
		ppc.icount--;
		return true;
	}
	ppcStep();
	return false;
}

static void jitFpExecute(uint32_t op) {
	ppc.op = op;
	if (op >> 26 == 59) {
		ppc_fpOp59();
	} else {
		ppc_fpOp63();
	}
}

static bool jitAccess(int kind, uint32_t ea, uint64_t* value) {
	if (setjmp(ppc_jmp)) {
		ppc.insn++;
		ppc.cycles++;
		ppc.icount--;
		return true;
	}
	switch (kind) {
	case MEM_LOAD32: *value = ppc_read32(ea); break;
	case MEM_LOAD16: *value = ppc_read16(ea); break;
	case MEM_LOADS16: *value = (uint32_t) (int32_t) (int16_t) ppc_read16(ea); break;
	case MEM_LOAD8: *value = ppc_read8(ea); break;
	case MEM_LOAD64: *value = ppc_read64(ea); break;
	case MEM_STORE32: ppc_write32(ea, (uint32_t) *value); break;
	case MEM_STORE16: ppc_write16(ea, (uint32_t) *value); break;
	case MEM_STORE64: ppc_write64(ea, *value); break;
	default: ppc_write8(ea, (uint32_t) *value); break;
	}
	return false;
}

static void jitPhysAccess(int kind, uint32_t pa, uint64_t* value) {
	switch (kind) {
	case MEM_LOAD32: *value = PPC_READ32(pa); break;
	case MEM_LOAD16: *value = PPC_READ16(pa); break;
	case MEM_LOADS16: *value = (uint32_t) (int32_t) (int16_t) PPC_READ16(pa); break;
	case MEM_LOAD8: *value = PPC_READ8(pa); break;
	case MEM_LOAD64: *value = PPC_READ64(pa); break;
	case MEM_STORE32: PPC_WRITE32(pa, (uint32_t) *value); break;
	case MEM_STORE16: PPC_WRITE16(pa, (uint16_t) *value); break;
	case MEM_STORE64: PPC_WRITE64(pa, *value); break;
	default: PPC_WRITE8(pa, (uint8_t) *value); break;
	}
}

// The recompiler does just what the exact CPU does (its runs, pictures, sound and end states are the
// interpreter's on every set), so it runs in every mode; ARQMDL_PPC_JIT=0 in the environment turns it
// off.
static uint64_t jitFrames;

static bool idlePeek(uint32_t pa, int size, uint64_t* value);
static void idleRepeat(uint32_t pa, int size, bool store, uint64_t value, uint64_t times);

static void jitStop(void) {
	if (m3Jit) {
		jitDeinit(m3Jit);
		m3Jit = NULL;
		jitPages = NULL;
	}
}

static void jitStart(void) {
	jitStop();
	const char* env = getenv("ARQMDL_PPC_JIT");
	if (env && !strcmp(env, "0")) {
		return;
	}
	m3Jit = jitInit(&(struct PpcBoard) {
		.cpu = &ppc,
		.ram = m3.ram,
		.ramSize = sizeof(m3.ram),
		.rom = rom,
		.romBase = 0xff800000,
		.step = jitStep,
		.fpExecute = jitFpExecute,
		.fpFast = &ppc_fpFast,
		.access = jitAccess,
		.physAccess = jitPhysAccess,
		.frame = &jitFrames,
		.trace = stateLog ? stateLogLine : NULL,
		.idleProbing = &idleProbing,
		.idlePeek = idlePeek,
		.idleRepeat = idleRepeat,
	});
	jitPages = m3Jit ? jitCodePages(m3Jit) : NULL;
}
#endif

static void pcProfileWrite(void);

void model3Unload(void) {
	soundSync();
	model3Real3dWait();
	pcProfileWrite();
#ifdef ARQMDL_PPC_JIT
	jitStop();
#endif
}

// ARQMDL_PPC_RUNLOG=<file>: the PowerPC's state at the end of every run of it, and the RAM's hash at
// every frame's end, to compare the recompiler's runs with the exact CPU's.
static FILE* runLog;
static bool runLogRead;

static uint32_t fnv(const void* data, size_t size, uint32_t h) {
	const uint8_t* p = data;
	for (size_t i = 0; i < size; i++) {
		h = (h ^ p[i]) * 16777619u;
	}
	return h;
}

static void runLogSlice(void) {
	if (!runLogRead) {
		runLogRead = true;
		const char* path = getenv("ARQMDL_PPC_RUNLOG");
		runLog = path ? fopen(path, "w") : NULL;
	}
	if (runLog) {
		fprintf(runLog, "%llu %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X %d %08X %llu %08X\n",
			(unsigned long long) ppc.cycles, ppc.pc, ppc.msr, ppc.cr, ppc.xer, ppc.lr, ppc.ctr, ppc.insn, ppc.crInsn,
			ppc.op, ppc.srr0, ppc.srr1, ppc.fetchPageEa, ppc.fetchValid, ppc.fetchPagePa,
			(unsigned long long) ppc.decZero, fnv(ppc.gpr, sizeof(ppc.gpr), 2166136261u));
	}
}

// ARQMDL_PPC_STATELOG=<file>: the PowerPC's registers before every instruction the exact CPU runs and
// at every block the recompiler enters, keyed by the instruction count, to find where the two part.
static uint32_t stateLogStart, stateLogEnd, stateLogLines;

// ARQMDL_PPC_PCPROF=<file>: how many times the exact CPU ran each instruction and the cycles it
// took, written at unload, most cycles first, to see where the time goes.
enum { PCPROF_SIZE = 1 << 16 };
static struct PcProfile {
	uint32_t pc;
	uint32_t op;
	uint64_t count;
	uint64_t cycles;
} *pcProfile;
static uint32_t pcProfilePrev;
static uint64_t pcProfileCycles;
static uint64_t pcProfileLost;

static void pcProfileStep(void) {
	uint32_t pc = pcProfilePrev;
	uint64_t spent = ppc.cycles - pcProfileCycles;
	pcProfilePrev = ppc.pc;
	pcProfileCycles = ppc.cycles;
	if (pc == 0xFFFFFFFFu) {
		return;
	}
	uint32_t h = (pc * 2654435761u) >> 16;
	for (int probe = 0; probe < 64; probe++, h = (h + 1) & (PCPROF_SIZE - 1)) {
		struct PcProfile* e = &pcProfile[h];
		if (e->count == 0 || (e->pc == pc && e->op == ppc.op)) {
			e->pc = pc;
			e->op = ppc.op;
			e->count++;
			e->cycles += spent;
			return;
		}
	}
	pcProfileLost++;
}

static int pcProfileOrder(const void* a, const void* b) {
	const struct PcProfile* x = a;
	const struct PcProfile* y = b;
	return x->cycles < y->cycles ? 1 : x->cycles > y->cycles ? -1 : 0;
}

static void pcProfileWrite(void) {
	const char* path = getenv("ARQMDL_PPC_PCPROF");
	FILE* f = pcProfile && path ? fopen(path, "w") : NULL;
	if (f) {
		uint64_t total = 0, count = 0;
		for (int i = 0; i < PCPROF_SIZE; i++) {
			total += pcProfile[i].cycles;
			count += pcProfile[i].count;
		}
		qsort(pcProfile, PCPROF_SIZE, sizeof(*pcProfile), pcProfileOrder);
		fprintf(f, "cycles %llu insns %llu lost %llu\n", (unsigned long long) total, (unsigned long long) count,
			(unsigned long long) pcProfileLost);
		for (int i = 0; i < 400 && pcProfile[i].count; i++) {
			fprintf(f, "%08X %08X %llu %llu\n", pcProfile[i].pc, pcProfile[i].op,
				(unsigned long long) pcProfile[i].count, (unsigned long long) pcProfile[i].cycles);
		}
		fclose(f);
	}
	free(pcProfile);
	pcProfile = NULL;
	pcProfiling = false;
}

static void stateLogOpen(void) {
	if (getenv("ARQMDL_PPC_PCPROF") && !pcProfile) {
		pcProfile = calloc(PCPROF_SIZE, sizeof(*pcProfile));
		pcProfilePrev = 0xFFFFFFFFu;
		pcProfileCycles = ppc.cycles;
		pcProfiling = pcProfile != NULL;
	}
	const char* path = getenv("ARQMDL_PPC_STATELOG");
	if (path && !stateLog) {
		stateLog = fopen(path, "w");
		const char* n = getenv("ARQMDL_PPC_STATELOG_INSNS");
		stateLogEnd = n ? (uint32_t) strtoul(n, NULL, 0) : 2000000;
		const char* from = getenv("ARQMDL_PPC_STATELOG_FROM");
		stateLogStart = from ? (uint32_t) strtoul(from, NULL, 0) : 0;
	}
}

static void stateLogLine(uint32_t pc) {
	if (!stateLog) {
		return;
	}
	if (ppc.insn < stateLogStart) {
		return;
	}
	if (ppc.insn >= stateLogEnd || ++stateLogLines > 4000000) {
		fclose(stateLog);
		stateLog = NULL;
		return;
	}
	fprintf(stateLog, "%u %08X %08X %08X %08X %08X %08X %u %08X %08X %08X %llu %08X %08X\n", ppc.insn, pc, ppc.msr,
		ppc.cr, ppc.xer, ppc.lr, ppc.ctr, ppc.crInsn, fnv(ppc.gpr, sizeof(ppc.gpr), 2166136261u),
		fnv(ppc.fpr, sizeof(ppc.fpr), 2166136261u), ppc.fpscr, (unsigned long long) ppc.cycles, ppc.gpr[3],
		ppc.gpr[4]);
}

static void traceStep(void) {
	fprintf(traceFile, "P %08X %08X %08X %08X %08X %08X", ppc.pc, ppc.msr, ppc.cr, ppc.lr, ppc.ctr, ppc.xer);
	for (int r = 0; r < 32; r++) {
		fprintf(traceFile, " %08X", ppc.gpr[r]);
	}
	fprintf(traceFile, " %llu\n", (unsigned long long) ppc.cycles);
}

void model3Trace(FILE* file) {
	traceFile = file;
}

static void unmapped(uint32_t a) {
	model3Counts.unmapped++;
	model3Counts.unmappedAt = a;
}

// ---- Interrupts (MAME's update_irq_state and set_irq_line). The 53C810's or the DMA's line, once it has
// asserted the PowerPC's, is forgotten: the PowerPC's stays asserted until the next look at them.

static void updateIrq(void) {
	if ((m3.irqEnable & m3.irqState) || m3.scsiIrq) {
		ppcSetInput(PPC_INT, true);
		m3.scsiIrq = false;
	} else {
		ppcSetInput(PPC_INT, false);
	}
}

static void setIrq(uint8_t bits, bool on) {
	m3.irqState = on ? (uint8_t) (m3.irqState | bits) : (uint8_t) (m3.irqState & ~bits);
	updateIrq();
}

static void scsiIrqLine(int state) {
	m3.scsiIrq = state != 0;
	updateIrq();
}

// The PowerPC's cycles at the instruction running (its count before it).
static inline uint64_t now(void) {
	return ppc.cycles;
}

// Whether an access takes any of a doubleword's lanes (MAME's ACCESSING_BITS_x_y).
static inline bool lanes(uint64_t mask, int high, int low) {
	return (mask >> low) & ((2ull << (high - low)) - 1);
}

// A doubleword's lanes the mask has, written into big-endian memory.
static void putMasked(uint8_t* p, uint64_t data, uint64_t mask) {
	for (int i = 0; i < 8; i++) {
		if ((mask >> (56 - 8 * i)) & 0xff) {
			p[i] = (uint8_t) (data >> (56 - 8 * i));
		}
	}
}

static uint64_t getBe64(const uint8_t* p) {
	return (uint64_t) be32(p) << 32 | be32(p + 4);
}

// ---- The Real3D's JTAG port
//
// IEEE 1149.1, as Supermodel models the board (its reading of the hardware): the video board's ASICs
// and 3D-RAMs in one chain, TDI into the first, TDO from the last. An ASIC has a 5-bit instruction
// register (Capture-IR loads 00001) and answers instruction 3 with its ID code, 8 with its mode word
// (32 bits, kept as written) and, on Mercury, 9 with the Real3D's three memory-size registers (19 bits
// each, 57 in all, read and written); any other instruction is BYPASS (one bit, 0). A 3D-RAM has a
// 4-bit instruction register (Capture-IR loads 1001) and is always BYPASS. Test-Logic-Reset puts the
// ASICs on IDCODE and the 3D-RAMs on BYPASS. Step 1.x boards have the chain's first ten devices; Step
// 2.x boards all seventeen. A rising edge of TCK acts in the state it leaves (a capture, a shift), a
// falling edge in the state it enters (TDO from the last device, an update).

enum { TAP_JUPITER, TAP_MERCURY, TAP_VENUS, TAP_EARTH, TAP_MARS, TAP_3DRAM };
static const uint8_t tapChain[17] = {
	TAP_JUPITER, TAP_MERCURY, TAP_VENUS, TAP_EARTH, TAP_3DRAM, TAP_MARS, TAP_MARS, TAP_3DRAM, TAP_3DRAM,
	TAP_3DRAM, TAP_EARTH, TAP_3DRAM, TAP_MARS, TAP_MARS, TAP_3DRAM, TAP_3DRAM, TAP_3DRAM,
};

// The TAP's state machine: each state's next with TMS low and with it high.
enum { TAP_RESET, TAP_IDLE, TAP_SELECT_DR, TAP_CAPTURE_DR, TAP_SHIFT_DR, TAP_EXIT1_DR, TAP_PAUSE_DR,
	TAP_EXIT2_DR, TAP_UPDATE_DR, TAP_SELECT_IR, TAP_CAPTURE_IR, TAP_SHIFT_IR, TAP_EXIT1_IR, TAP_PAUSE_IR,
	TAP_EXIT2_IR, TAP_UPDATE_IR };
static const int8_t tapNext[16][2] = {
	{1, 0}, {1, 2}, {3, 9}, {4, 5}, {4, 5}, {6, 8}, {6, 7}, {4, 8},
	{1, 2}, {10, 0}, {11, 12}, {11, 12}, {13, 15}, {13, 14}, {11, 15}, {1, 2},
};

static int tapDevices(void) {
	return step >= 0x20 ? 17 : 10;
}

// Each Step's revisions of the ASICs' ID codes (Jupiter, Mercury, Venus, Earth, Mars).
static uint32_t tapIdCode(int kind) {
	static const uint32_t ids[4][5] = {
		{0x116c7057, 0x216c3057, 0x116c4057, 0x216c5057, 0x116c6057},
		{0x316c7057, 0x316c3057, 0x216c4057, 0x316c5057, 0x216c6057},
		{0x416c7057, 0x416c3057, 0x316c4057, 0x416c5057, 0x316c6057},
		{0x516c7057, 0x416c3057, 0x316c4057, 0x516c5057, 0x316c6057},
	};
	return ids[step == 0x10 ? 0 : step == 0x15 ? 1 : step == 0x20 ? 2 : 3][kind];
}

static void tapDeviceReset(int i) {
	struct TapDevice* const d = &m3.tap[i];
	if (tapChain[i] == TAP_3DRAM) {
		d->ir = 15;
		d->size = 1;
		d->shift = 0;
	} else {
		d->ir = 3;
		d->size = 32;
		d->shift = tapIdCode(tapChain[i]);
	}
}

static void tapReset(void) {
	m3.tapState = TAP_RESET;
	m3.tdo = 0;
	m3.tck = 0;
	for (int i = 0; i < 17; i++) {
		m3.tap[i].modeword = 0;
		tapDeviceReset(i);
	}
}

static void tapCaptureDr(int i) {
	struct TapDevice* const d = &m3.tap[i];
	int const kind = tapChain[i];
	d->size = 1;
	d->shift = 0;
	if (kind == TAP_3DRAM) {
		return;
	}
	if (d->ir == 3) {
		d->size = 32;
		d->shift = tapIdCode(kind);
	} else if (d->ir == 8) {
		d->size = 32;
		d->shift = d->modeword;
	} else if (d->ir == 9 && kind == TAP_MERCURY) {
		d->size = 57;
		d->shift = (uint64_t) (m3.real3dConfig[0] & 0x7ffff) << 38 | (uint64_t) (m3.real3dConfig[1] & 0x7ffff) << 19 |
			(m3.real3dConfig[2] & 0x7ffff);
	}
}

static void tapUpdateDr(int i) {
	struct TapDevice* const d = &m3.tap[i];
	if (tapChain[i] == TAP_3DRAM) {
		return;
	}
	if (d->ir == 8) {
		d->modeword = (uint32_t) d->shift;
	} else if (d->ir == 9 && tapChain[i] == TAP_MERCURY) {
		m3.real3dConfig[0] = (uint32_t) (d->shift >> 38) & 0x7ffff;
		m3.real3dConfig[1] = (uint32_t) (d->shift >> 19) & 0x7ffff;
		m3.real3dConfig[2] = (uint32_t) d->shift & 0x7ffff;
	}
}

// A bit through a device's register: in at its top, out of its bottom.
static int tapShift(struct TapDevice* d, int tdi) {
	int const out = (int) (d->shift & 1);
	d->shift >>= 1;
	if (tdi) {
		d->shift |= 1ull << (d->size - 1);
	}
	return out;
}

static void tapRising(int tms, int tdi) {
	int const n = tapDevices();
	switch (m3.tapState) {
	case TAP_RESET:
		for (int i = 0; i < n; i++) {
			tapDeviceReset(i);
		}
		break;
	case TAP_CAPTURE_DR:
		for (int i = 0; i < n; i++) {
			tapCaptureDr(i);
		}
		break;
	case TAP_CAPTURE_IR:
		for (int i = 0; i < n; i++) {
			bool const ram = tapChain[i] == TAP_3DRAM;
			m3.tap[i].size = ram ? 4 : 5;
			m3.tap[i].shift = ram ? 9 : 1;
		}
		break;
	case TAP_SHIFT_DR:
	case TAP_SHIFT_IR:
		for (int i = 0; i < n; i++) {
			tdi = tapShift(&m3.tap[i], tdi);
		}
		break;
	}
	m3.tapState = tapNext[m3.tapState][tms];
}

static void tapFalling(void) {
	int const n = tapDevices();
	switch (m3.tapState) {
	case TAP_SHIFT_DR:
	case TAP_SHIFT_IR:
		m3.tdo = (uint8_t) (m3.tap[n - 1].shift & 1);
		break;
	case TAP_UPDATE_DR:
		for (int i = 0; i < n; i++) {
			tapUpdateDr(i);
		}
		break;
	case TAP_UPDATE_IR:
		for (int i = 0; i < n; i++) {
			m3.tap[i].ir = (uint8_t) m3.tap[i].shift;
		}
		break;
	}
}

// TRST low holds the devices in their reset; otherwise an edge of TCK clocks the chain.
static void tapWrite(int tck, int tms, int tdi, int trst) {
	if (!trst) {
		for (int i = 0; i < tapDevices(); i++) {
			tapDeviceReset(i);
		}
		return;
	}
	if (tck == m3.tck) {
		return;
	}
	m3.tck = (uint8_t) tck;
	if (tck) {
		tapRising(tms, tdi);
	} else {
		tapFalling();
	}
}

// The first Mars's mode word, bit 18: the sun's light on a side facing away from it goes below 0, darker
// than the ambient light alone (Supermodel's reading)
static bool sunBelow(void) {
	return (m3.tap[5].modeword & 0x40000) != 0;
}

// ---- The bridge (MAME's mpc105_* and mpc106_*) and the PCI devices behind it

static void bridgeInit(void) {
	memset(m3.bridgeRegs, 0, sizeof(m3.bridgeRegs));
	uint32_t* r = m3.bridgeRegs;
	r[0x00 / 4] = mpc106 ? 0x00021057 : 0x00011057;  // vendor and device IDs
	r[0x04 / 4] = 0x00800006;  // PCI command and status
	r[0x08 / 4] = 0x00060000;  // class code
	r[0xa8 / 4] = 0x0010ff00;  // processor interface configuration 1
	r[0xac / 4] = 0x060c000c;  // and 2
	r[0xb8 / 4] = 0x04000000;
	r[0xf0 / 4] = 0x0000ff02;  // memory control configuration 1
	r[0xf4 / 4] = 0x00030000;  // and 2
	r[0xfc / 4] = 0x00000010;  // and 4
	if (mpc106) {
		r[0x0c / 4] = 0x00000800;  // cache line size
		r[0x70 / 4] = 0x00cd0000;  // output driver control
		r[0xc0 / 4] = 0x00000100;  // error enabling 1
		r[0xe0 / 4] = 0x00420fff;  // emulation support configuration 1
		r[0xe8 / 4] = 0x00200000;  // and 2
	}
}

static void pciDecode(uint32_t d) {
	m3.pciBus = (uint8_t) (d >> 16);
	m3.pciDevice = (d >> 11) & 0x1f;
	m3.pciFunction = (d >> 8) & 0x7;
	m3.pciReg = (d >> 2) & 0x3f;
}

// A PCI device's register (MAME's pci_device_get_reg; writes to them change nothing).
static uint32_t pciRead(void) {
	switch (m3.pciDevice) {
	case 11:
		// (on to the Real3D's, as MAME has it)
		if (m3.pciReg == 0x14) {
			return 0;
		}
		// fall through
	case 13:
		return m3.pciReg == 0 ? real3dId : 0;  // the Real3D's controller
	case 14:
		return m3.pciReg == 0 ? 0x00011000 : 0;  // the 53C810 (LSI Logic)
	case 16:
		return m3.pciReg == 0 ? 0x182711db : 0;
	}
	return 0;
}

static uint64_t bridgeAddrRead(uint64_t mask) {
	return lanes(mask, 63, 32) ? (uint64_t) m3.bridgeAddr << 32 : 0;
}

static void bridgeAddrWrite(uint64_t data, uint64_t mask) {
	if (!lanes(mask, 63, 32)) {
		return;
	}
	uint32_t const d = __builtin_bswap32((uint32_t) (data >> 32));
	if (mpc106 && ((d >> 8) & 0xffffff) == 0x800000) {
		m3.bridgeAddr = d & 0xff;
		return;
	}
	m3.bridgeAddr = (uint32_t) (data >> 32);
	pciDecode(d);
}

static uint64_t bridgeDataRead(uint64_t mask) {
	if (m3.pciDevice == 0) {
		unsigned const i = m3.pciReg / 2u;
		return (uint64_t) __builtin_bswap32(m3.bridgeRegs[i + 1]) << 32 | __builtin_bswap32(m3.bridgeRegs[i]);
	}
	uint64_t const v = __builtin_bswap32(pciRead());
	return mpc106 && lanes(mask, 63, 32) ? v << 32 : v;
}

static void bridgeDataWrite(uint64_t data, uint64_t mask) {
	(void) mask;
	if (m3.pciDevice == 0) {
		unsigned const i = m3.pciReg / 2u;
		m3.bridgeRegs[i + 1] = __builtin_bswap32((uint32_t) (data >> 32));
		m3.bridgeRegs[i] = __builtin_bswap32((uint32_t) data);
	}
}

// ---- The Real3D: its memory, its DMA, and the display list's end (which will draw)

static void composeNow(void);

static void displayListEnd(void) {
	composeNow();   // (the last field's 3D, before this list draws over it)
	// the textures in the FIFO are uploaded, then the display list drawn
	uint32_t i = 0;
	while (i < m3.real3d.textureFifoPos) {
		model3Counts.textureUploads++;
		i += m3.real3d.textureFifo[i] / 2 + 2;
	}
	model3Real3dRender(&m3.real3d, sunBelow());
	m3.real3d.frames++;
	model3Counts.displayLists++;
}

// MAME's real3d_dma_callback: length bytes from src to the Real3D, by where dst is.
static void real3dDma(uint32_t src, uint32_t dst, int length, int byteswap) {
	uint32_t* to = NULL;
	uint32_t size = 0;
	switch (dst >> 24) {
	case 0x88:
		displayListEnd();
		return;
	case 0x8c:
		to = m3.real3d.culling;
		size = sizeof(m3.real3d.culling) / 4;
		break;
	case 0x8e:
		to = m3.real3d.displayList;
		size = sizeof(m3.real3d.displayList) / 4;
		break;
	case 0x90:
		// textures from the video ROMs, by a list of their addresses and headers (MAME's
		// real3d_vrom_texture_dma)
		if ((dst & 0xff) == 0) {
			for (int i = 0; i < length; i += 12) {
				uint32_t address = rd32(src + (uint32_t) i), header = rd32(src + (uint32_t) i + 4);
				if (byteswap) {
					address = __builtin_bswap32(address);
					header = __builtin_bswap32(header);
				}
				model3Real3dVromTexture(&m3.real3d, address, header);
				model3Counts.textureUploads++;
			}
		}
		return;
	case 0x94:
		for (int i = 0; i < length; i += 4, src += 4) {
			uint32_t const w = rd32(src);
			if (m3.real3d.textureFifoPos < sizeof(m3.real3d.textureFifo) / 4) {
				m3.real3d.textureFifo[m3.real3d.textureFifoPos++] = byteswap ? __builtin_bswap32(w) : w;
			}
		}
		model3Counts.dmaWords += (uint64_t) length / 4;
		return;
	case 0x98:
		to = m3.real3d.polygon;
		size = sizeof(m3.real3d.polygon) / 4;
		break;
	default:
		return;
	}
	uint32_t d = (dst & 0xffffff) / 4;
	int const ram = to == m3.real3d.displayList ? 0 : to == m3.real3d.culling ? 1 : 2;
	for (int i = 0; i < length; i += 4, src += 4, d++) {
		uint32_t const w = rd32(src);
		if (d < size) {
			to[d] = byteswap ? __builtin_bswap32(w) : w;
			model3Real3dWritten(ram, d);
		}
	}
	model3Counts.dmaWords += (uint64_t) length / 4;
}

static uint32_t scsiFetch(uint32_t address) {
	return __builtin_bswap32(rd32(address));
}

static const struct Lsi53c810Bus scsiBus = {scsiIrqLine, real3dDma, scsiFetch};

static uint64_t scsiRead(uint32_t offset, uint64_t mask) {
	uint64_t r = 0;
	for (int i = 0; i < 8; i++) {
		if ((mask >> (56 - 8 * i)) & 0xff) {
			r |= (uint64_t) lsi53c810Read(&m3.scsi, &scsiBus, (int) offset + i) << (56 - 8 * i);
		}
	}
	return r;
}

static void scsiWrite(uint32_t offset, uint64_t data, uint64_t mask) {
	for (int i = 0; i < 8; i++) {
		if ((mask >> (56 - 8 * i)) & 0xff) {
			lsi53c810Write(&m3.scsi, &scsiBus, (int) offset + i, (uint8_t) (data >> (56 - 8 * i)));
		}
	}
}

// Step 2's DMA to the Real3D (MAME's real3d_dma_r and _w), whose words are little-endian.
static uint64_t dmaRead(unsigned offset, uint64_t mask) {
	switch (offset) {
	case 1:
		return (uint64_t) m3.dmaIrq << 24 | (uint64_t) m3.dmaEndian << 8 | m3.dmaBusy;
	case 2:
		return lanes(mask, 31, 0) ? m3.dmaData : 0;
	}
	return 0;
}

static void dmaWrite(unsigned offset, uint64_t data, uint64_t mask) {
	switch (offset) {
	case 0:
		if (lanes(mask, 63, 32)) {
			m3.dmaSource = __builtin_bswap32((uint32_t) (data >> 32));
		} else if (lanes(mask, 31, 0)) {
			m3.dmaDest = __builtin_bswap32((uint32_t) data);
		}
		break;
	case 1:
		if (lanes(mask, 63, 32)) {
			int const length = (int) (__builtin_bswap32((uint32_t) (data >> 32)) * 4);
			real3dDma(m3.dmaSource, m3.dmaDest, length, (m3.dmaEndian & 0x80) ? 0 : 1);
			// Its interrupt, if the configuration's low bit has it on (as Supermodel has it; MAME raises it
			// always). The games' library writes 0x80 there and waits on the busy bit: raised all the same,
			// with nothing to acknowledge it, it was taken over and over until the line's end, thousands of
			// times a field.
			if (m3.dmaEndian & 0x01) {
				m3.dmaIrq |= 0x01;
				scsiIrqLine(1);
			}
		} else if (lanes(mask, 23, 16)) {
			if (data & 0x10000) {
				m3.dmaIrq &= (uint8_t) ~0x01;
				scsiIrqLine(0);
			}
		} else if (lanes(mask, 15, 8)) {
			m3.dmaEndian = (uint8_t) (data >> 8);
		}
		break;
	case 2:
		if (lanes(mask, 63, 32)) {
			uint32_t const cmd = __builtin_bswap32((uint32_t) (data >> 32));
			if (cmd & 0x20000000) {
				m3.dmaData = __builtin_bswap32(real3dId);  // the PCI IDs
			} else if (cmd & 0x80000000) {
				// A Real3D register: the status (its ping_pong bit), the rest all ones, as Supermodel
				// has them. (MAME's value, all its bits flipped at each read, flips the ping_pong bit
				// at every read too. A set that times its frames by that bit then measures a frame's
				// flip right after the vertical blank and leaves too little time for its own vertical
				// blank's handler: the decrementer runs out in it, and the game, which waits for the
				// handler to reload the decrementer, stops.)
				uint32_t const r = (cmd & 0x3f) == 0 ? 0xfdffffff | (m3.pingPong ? 0x02000000u : 0) : 0xffffffff;
				m3.dmaData = __builtin_bswap32(r);
			}
			m3.dmaBusy = 0x80000000;
			m3.dmaBusyUntil = now() + cpuHz / 20000;  // 50 us
		} else if (lanes(mask, 31, 0)) {
			m3.dmaData = 0xffffffff;
		}
		break;
	}
}

// ---- The 315-5649 (MAME's sega_315_5649_device, with model3's port callbacks)

static int eeDataOut(void) {
	return ee93c46DataOut(&m3.eeprom, now());
}

static void mechCatchUp(void);
static uint8_t wheelRead(void);
static void wheelCommand(uint8_t data);

static uint8_t ioPortRead(int offset) {
	if (hasMech && offset >= 1 && offset <= 3) {
		mechCatchUp();
	}
	switch (offset) {
	case 1:
		// IN0, or IN1 (the EEPROM's DO in bit 5, the second test and service buttons at rest) with the
		// controls bank 1 (MAME's input_r); the mechanism board drives IN0's high half
		if (m3.controlsBank) {
			return (uint8_t) (0xdf | eeDataOut() << 5);
		}
		return hasMech ? (uint8_t) ((model1ioInputs.digital[0] & 0x0f) | m3.mech.lines[0]) :
			model1ioInputs.digital[0];
	case 2:
		return hasMech ? m3.mech.lines[1] : model1ioInputs.digital[1];  // IN2
	case 3:
		if (m3drivePresent()) {
			return m3driveAnswer(now());  // the drive board's answer
		}
		if (hasWheel) {
			return wheelRead();
		}
		if (hasSki) {
			return skiAnswer(&m3.ski, now(), cpuHz, model1ioInputs.digital[2]);
		}
		return hasMech ? m3.mech.lines[2] : model1ioInputs.digital[2];  // IN3
	case 6:
		return 0xff;  // DSW: all off
	}
	return 0xff;  // A, E and F: nothing to read
}

static uint8_t ioRead(int offset) {
	switch (offset) {
	case 0x06:
		if (m3.ioMode & 0x80) {
			// port G's counters: none wired (MAME's 0)
			m3.ioPortValue[6] = (uint8_t) ((m3.ioPortValue[6] & 0xf8) | ((m3.ioPortValue[6] + 1) & 7));
			return 0;
		}
		// fall through
	case 0x00: case 0x01: case 0x02: case 0x03: case 0x04: case 0x05:
		return (m3.ioPortConfig >> offset & 1) ? ioPortRead(offset) : m3.ioPortValue[offset];
	case 0x0b: case 0x0c:
		return 0;  // the RS-422 channels: nothing behind them
	case 0x0d:
		return 0x0c;  // their status: MAME's
	case 0x0f: {
		uint8_t const v = model1ioInputs.analog[m3.ioAnalog];
		m3.ioAnalog = (m3.ioAnalog + 1) & 7;
		return v;
	}
	}
	return 0xff;
}

static void ioWrite(int offset, uint8_t data) {
	switch (offset) {
	case 0x00: case 0x01: case 0x02: case 0x03: case 0x04: case 0x05: case 0x06:
		if (hasMech && offset == 4) {
			mechCatchUp();  // (E drives the mechanism board's command lines)
		}
		if (hasWheel && offset == 4 && data != m3.ioPortValue[4]) {
			wheelCommand(data);
		}
		if (offset == 4) {
			m3driveCommand(data, now());  // (and a drive board's command)
			if (hasSki) {
				skiCommand(&m3.ski, data, now(), cpuHz);
			}
		}
		m3.ioPortValue[offset] = data;
		if (offset == 0) {
			// MAME's eeprom_w
			m3.controlsBank = data & 1;
			ee93c46Lines(&m3.eeprom, now(), cpuHz, data >> 7 & 1, data >> 5 & 1, data >> 6 & 1);
		}
		break;  // (E drives the billboard)
	case 0x08:
		m3.ioPortConfig = data;
		break;
	case 0x0e:
		m3.ioMode = data;
		break;
	case 0x0f:
		m3.ioAnalog = data & 7;
		break;
	}
}

// ---- The wheel board
// One family's game won't start without its cabinet's wheel board answering on port D, and that
// board's program isn't in the set (MAME and Supermodel take the game's check out of its code). So
// here the board answers at rest as the game's program expects it to: from power-on, while it centres
// the wheel, 0xcf, 0xce and 0xcd for half a second each, then 0xcc (ready); then in the link test
// each of the commands 0xf0 to 0xff, echoed whole, until the next. A command is a change on port E's
// lines, which the game writes every frame; others leave the report as it is. The game reads bit 2
// low as an overheated motor and 0xe0 to 0xe9 as the board's faults, so the ready report and the
// echoes after it show neither.

static uint64_t wheelStartCycles(void) {
	return (uint64_t) cpuHz / 2 * 3;
}

static uint8_t wheelRead(void) {
	if (m3.wheelReport) {
		return m3.wheelReport;
	}
	uint64_t const half = now() / (cpuHz / 2);
	return half < 1 ? 0xcf : half < 2 ? 0xce : half < 3 ? 0xcd : 0xcc;
}

static void wheelCommand(uint8_t data) {
	if ((data & 0xf0) == 0xf0 && now() >= wheelStartCycles()) {
		m3.wheelReport = data;
	}
}

// ---- The mechanism board
// One family's deluxe cabinets move the rod with motors, run by a board of their own (a KL5C80A16 with
// a 315-5296 and a 315-5649) that the main board talks to over the 315-5649's ports: it drives port E
// as a command, and the board answers on ports C and D and on port B's high half, its lines inverted.
// MAME runs that board's CPU on one set but connects it to nothing, so those sets stop on an I/O
// board error; here the board's side is followed from its program (the one set's ROM), with the
// mechanism at rest and never at fault. The board takes a command once its timer interrupt, every
// 4.002 ms (16 MHz / 2, divided by 16 and by 2001), has seen the same lines four times running, and
// flips status bit 7 to say so; it reports at the end of each interrupt.
//
// Its commands: 0x to Bx, Ex and Fx run the motors, brake and vibrator, which only the mechanism sees;
// C0 initialises the mechanism and takes nothing but Cx until that's done; C1 to C3 return to normal;
// C4 starts a link test, answering each Fx and xF from two tables and anything else with itself;
// D0 to D6 pick what it reports. All its reports share two bytes, so after C1 to C3 it goes on giving
// the last report until it's told what to report, and the game may read its status then. The
// initialisation is the one its program runs when a DIP switch says there's no mechanism to move: five
// steps of a second (10 ticks of its 25-tick counter), each reporting C0 to C4, and then ready.

enum MechMode { MECH_NORMAL, MECH_STANDBY, MECH_LINK_TEST };
enum MechReport { MECH_VALUES, MECH_LINK, MECH_REPORT_D0 };  // D0 to D6 follow
enum { MECH_INIT_STEP_TICKS = 250, MECH_STATUS_OK = 0xef };

static const uint8_t mechLinkHigh[16] = {  // its answers to F0 to FF
	0xfe, 0xfd, 0xfb, 0xf7, 0xef, 0xdf, 0xbf, 0x7f, 0xbf, 0xdf, 0xef, 0xf7, 0xfb, 0xfd, 0xfe, 0xff,
};
static const uint8_t mechLinkLow[16] = {  // and to 0F to EF
	0x7f, 0xbf, 0xdf, 0xef, 0xf7, 0xfb, 0xfd, 0xfe, 0xfd, 0xfb, 0xf7, 0xef, 0xdf, 0xbf, 0x7f, 0xff,
};

static uint64_t mechTickCycles(void) {
	return (uint64_t) cpuHz * 4002 / 1000000;
}

static void mechPower(void) {
	struct M3Mech* const m = &m3.mech;
	// After its start-up: ready, reporting two bytes of ones (until told what to report)
	m->tickAt = mechTickCycles();
	m->status = 0x10;
	m->mode = MECH_NORMAL;
	m->report = MECH_VALUES;
	m->value[0] = m->value[1] = 0xff;
	m->command = m3.ioPortValue[4];
	memset(m->sample, m->command, sizeof(m->sample));
	m->lines[0] = 0xf0;
	m->lines[1] = m->lines[2] = 0xff;
}

// Its switches as the board reads them (set when on): the first port's bits 0 to 3 the swing and pull
// mechanisms' limits, 4 to 7 the line's sensors (up and down, left and right, in pairs); the second's
// bit 0 the vibrator's sensor, 2 and 3 the rod's two buttons.
static void mechSwitches(uint8_t sw[2]) {
	uint8_t const in2 = model1ioInputs.digital[1];  // the rod's buttons, where MAME puts them
	sw[0] = 0;
	sw[1] = (uint8_t) ((in2 & 1 ? 0 : 0x04) | (in2 & 2 ? 0 : 0x08));
}

static void mechCommand(uint8_t c) {
	struct M3Mech* const m = &m3.mech;
	m->status ^= 0x80;
	if (m->mode == MECH_LINK_TEST) {
		m->test = (c & 0xf0) == 0xf0 ? mechLinkHigh[c & 15] : (c & 0x0f) == 0x0f ? mechLinkLow[c >> 4] : c;
	} else if (m->mode == MECH_STANDBY && (c & 0xf0) != 0xc0) {
		return;
	}
	if ((c & 0xf0) == 0xc0) {
		switch (c & 15) {
		case 0:
			m->mode = MECH_STANDBY;
			m->status &= 0xcf;
			m->report = MECH_VALUES;
			m->initTicks = 5 * MECH_INIT_STEP_TICKS;
			m->value[0] = 0xc0;
			break;
		case 1: case 2: case 3:
			m->mode = MECH_NORMAL;
			m->status = (uint8_t) ((m->status & 0xcf) | 0x10);
			m->report = MECH_VALUES;
			m->initTicks = 0;
			break;
		case 4:
			m->mode = MECH_LINK_TEST;
			m->test = 0;
			m->report = MECH_LINK;
			break;
		}
	} else if ((c & 0xf0) == 0xd0 && m->mode == MECH_NORMAL && (c & 15) <= 6) {
		m->report = (uint8_t) (MECH_REPORT_D0 + (c & 15));
	}
}

static void mechTick(void) {
	struct M3Mech* const m = &m3.mech;
	m->sample[m->sampled] = m3.ioPortValue[4];
	m->sampled = (m->sampled + 1) & 3;
	uint8_t const c = m->sample[0];
	if (m->sample[1] == c && m->sample[2] == c && m->sample[3] == c && c != m->command) {
		m->command = c;
		mechCommand(c);
	}
	if (m->initTicks) {
		m->initTicks--;
		m->value[0] = (uint8_t) (0xc4 - m->initTicks / MECH_INIT_STEP_TICKS);
		if (m->initTicks == 0) {
			m->status |= 0x10;
			m->mode = MECH_NORMAL;
		}
	}

	uint8_t sw[2];
	mechSwitches(sw);
	uint8_t const first = (uint8_t) ((sw[1] & 0x3c) << 2 | sw[0] >> 4);   // D0's
	uint8_t const second = (uint8_t) ((sw[1] & 0x03) << 4 | (sw[0] & 15));  // D1's
	uint8_t* const v = m->value;
	switch (m->report) {
	case MECH_LINK:
		m->lines[0] = (uint8_t) (~m->test & 0xf0);
		m->lines[1] = m->lines[2] = (uint8_t) ~m->test;
		return;
	case MECH_REPORT_D0 + 0: v[0] = first;          v[1] = MECH_STATUS_OK; break;
	case MECH_REPORT_D0 + 1: v[0] = second;         v[1] = 0;              break;  // (a register reading 0)
	case MECH_REPORT_D0 + 2: v[0] = 0;              v[1] = 0;              break;  // (the same; the reel's count)
	case MECH_REPORT_D0 + 3: v[0] = 0x80;           v[1] = 0xff;           break;  // the rod's pull, at rest
	case MECH_REPORT_D0 + 4: v[0] = MECH_STATUS_OK; v[1] = 0xff;           break;
	case MECH_REPORT_D0 + 5: v[0] = 0;              v[1] = 0;              break;  // its DIP switches, all off
	case MECH_REPORT_D0 + 6: v[0] = first;          v[1] = second;         break;
	default: break;  // (MECH_VALUES: the last report's bytes again, or the initialisation's step)
	}
	m->lines[0] = (uint8_t) (~m->status & 0xf0);
	m->lines[1] = (uint8_t) ~v[0];
	m->lines[2] = (uint8_t) ~v[1];
}

static void mechCatchUp(void) {
	uint64_t const t = now(), step = mechTickCycles();
	while (m3.mech.tickAt <= t) {
		mechTick();
		m3.mech.tickAt += step;
	}
}

// ---- The system registers (MAME's model3_sys_r and _w)

static void cromBankWrite(uint8_t reg, bool second) {
	uint32_t const bank = 0x800000 + ((~reg) & 0xfu) * 0x800000;
	uint32_t const at = bank + 0x800000 <= romSize ? bank : 0x800000;
	m3.cromBank = at;
	if (second) {
		m3.cromBank2 = at;
	}
}

static uint64_t sysRead(unsigned offset, uint64_t mask) {
	switch (offset) {
	case 1:
		return lanes(mask, 63, 56) ? (uint64_t) m3.cromBankReg << 56 : 0;
	case 2:
		if (lanes(mask, 63, 56)) {
			return (uint64_t) m3.tdo << 61;
		}
		return lanes(mask, 31, 24) ? (uint64_t) m3.irqEnable << 24 : 0;
	case 3:
		return (uint64_t) m3.irqState << 56 | 0xff000000;
	}
	return 0;
}

static void sysWrite(unsigned offset, uint64_t data, uint64_t mask) {
	switch (offset) {
	case 1:
		if (lanes(mask, 63, 56)) {
			m3.cromBankReg = (uint8_t) (data >> 56);
			cromBankWrite(m3.cromBankReg, false);
		}
		if (lanes(mask, 31, 24)) {
			uint32_t const d = (uint32_t) (data >> 24);
			tapWrite(d >> 6 & 1, d >> 2 & 1, d >> 5 & 1, d >> 7 & 1);  // TCK, TMS, TDI, TRST
		}
		break;
	case 2:
		if (lanes(mask, 31, 24)) {
			m3.irqEnable = (uint8_t) (data >> 24);  // (not looked at until the next change)
		}
		break;
	case 3:
		if ((mask & 0xff000000) == 0xff000000) {
			updateIrq();  // a strobe: the interrupts looked at again
		}
		break;
	}
}

// ---- The sound board's serial link (its 8251) and its interrupt
//
// The interrupt asks for the next byte: the games keep a queue of commands and send a byte at each. It
// comes a byte's time after the last one was written (ten bits at 31,250 baud, 320 us), or a bit's time
// after it's switched on with the link idle; a game's handler waits for it to clear after writing, so it
// can't come back at once. MAME has a 1 ms tick in its place, a third of the link's rate: a set that
// sends more than that at the start of a run fills its queue and waits for room with its interrupts off.
static uint64_t soundByteCycles(void) {
	return (uint64_t) cpuHz * 320 / 1000000;
}

static void boardsRxd(int state) {
	model2sndRxd(state);
	dsbRxd(state);
	dsb2Rxd(state);
}

// The link's two ways, run apart (soundLine): the PowerPC's thread clocks the 8251's transmitter, and what it
// sends the boards goes by sent, each change of the line with its edge; the boards' thread clocks the
// receiver, in receiver, a copy of the 8251. Together again after soundSync.
enum { SENT = 1 << 12 };
static struct {
	uint64_t at;    // twice the edge, plus 1 for a change its transmitter clock made, or 0 for one before it
	uint8_t level;
} sent[SENT];
static atomic_uint sentIn, sentOut;
static bool apart;
static struct I8251 receiver;
static uint64_t sendAt;   // where the transmitter is, as sent's at
static int sentLevel;     // the last in sent (-1: none since the two were together)

static void uartTxd(int state) {
	if (!apart) {
		boardsRxd(state);
		return;
	}
	if (state == sentLevel) {
		return;
	}
	unsigned const in = atomic_load_explicit(&sentIn, memory_order_relaxed);
	sent[in % SENT].at = sendAt;
	sent[in % SENT].level = (uint8_t) state;
	sentLevel = state;
	atomic_store_explicit(&sentIn, in + 1, memory_order_release);
}

void model3Rxd(int state) {
	i8251WriteRxd(apart ? &receiver : &m3.uart, state);
}

static void uartReady(int state) {
	(void) state;
}

// Whether a write to the 8251 leaves its receiver alone: its data, or a command that neither switches the
// receiver nor resets anything.
static bool sendsOnly(unsigned offset, uint8_t data) {
	return !m3.uart.syncByteCount && (offset == 0 ||
		(i8251TakesCommand(&m3.uart) && !(data & 0x50) && !((data ^ m3.uart.command) & 4)));
}

static void soundWrite(unsigned offset, uint8_t data) {
	if (!sendsOnly(offset, data)) {
		soundSync();
	}
	switch (offset) {
	case 0:
		setIrq(0x40, false);
		i8251Write(&m3.uart, 0, data);
		m3.soundAt = now() + soundByteCycles();
		model3Counts.uartBytes++;
		break;
	case 4:
		i8251Write(&m3.uart, 1, data);
		if (data & 0x20) {
			m3.soundIrqEnable = true;
			if (m3.soundAt <= now()) {
				m3.soundAt = now() + soundByteCycles() / 10;
			}
		} else {
			m3.soundIrqEnable = false;
			setIrq(0x40, false);
		}
		break;
	}
}


// ---- The comm board with nothing linked (MAME's m3comm m3_map; the board, its 68000 running, in m3comm.c)

static uint64_t commRead(uint32_t offset, uint64_t mask) {
	model3Counts.commAccesses++;
	uint64_t r = 0;
	if (offset < 0x10000) {
		for (int i = 0; i < 8; i++) {
			if ((mask >> (56 - 8 * i)) & 0xff) {
				r |= (uint64_t) m3commRamRead(offset + (uint32_t) i, now()) << (56 - 8 * i);
			}
		}
		return r;
	}
	// 16-bit registers in each word's high half, little-endian
	for (int half = 0; half < 2; half++) {
		int const s = half ? 16 : 48;
		if (!((mask >> s) & 0xffff)) {
			continue;
		}
		uint32_t const word = (offset + 4 * (uint32_t) half) / 4;
		uint16_t v = 0;
		if (offset >= 0x10000 && offset < 0x10200) {
			v = __builtin_bswap16(m3commIoRead((word - 0x10000 / 4) * 2, now()));
		} else if (offset >= 0x20000 && offset < 0x40000) {
			v = m3comm68kRead(word - 0x20000 / 4, now());
		}
		r |= (uint64_t) v << s;
	}
	return r;
}

static void commWrite(uint32_t offset, uint64_t data, uint64_t mask) {
	model3Counts.commAccesses++;
	if (offset < 0x10000) {
		for (int i = 0; i < 8; i++) {
			if ((mask >> (56 - 8 * i)) & 0xff) {
				m3commRamWrite(offset + (uint32_t) i, (uint8_t) (data >> (56 - 8 * i)), now());
			}
		}
		return;
	}
	for (int half = 0; half < 2; half++) {
		int const s = half ? 16 : 48;
		uint16_t const m = (uint16_t) (mask >> s);
		if (!m) {
			continue;
		}
		uint32_t const word = (offset + 4 * (uint32_t) half) / 4;
		uint16_t const d = (uint16_t) (data >> s);
		if (offset >= 0x10000 && offset < 0x10200) {
			m3commIoWrite((word - 0x10000 / 4) * 2, __builtin_bswap16(d), __builtin_bswap16(m), now());
		} else if (offset >= 0x20000 && offset < 0x40000) {
			m3comm68kWrite(word - 0x20000 / 4, d, now());
		}
	}
}

// ---- The 315-5881 (MAME's iomap_64be and crypt_read_callback)

static uint16_t cryptRead(uint32_t address) {
	if (address < 0x8000) {
		uint32_t const o = 4 * address;  // every other word of its RAM
		return (uint16_t) (m3.protRam[o] << 8 | m3.protRam[o + 1]);
	}
	return 0;
}

static uint64_t cryptRegRead(uint32_t offset, uint64_t mask) {
	if (offset == 0x18 && lanes(mask, 31, 16)) {
		// the next word, as the chip gives it (crypt5881Read swaps it for a little-endian processor)
		uint16_t const v = crypt5881Read(&m3.crypt, 0xe, mdlGame.key5881, cryptRead);
		return (uint64_t) __builtin_bswap16(v) << 16;
	}
	return 0;  // its status (at 0): never busy
}

static void cryptRegWrite(uint32_t offset, uint64_t data, uint64_t mask) {
	if (offset == 0x10) {
		if (lanes(mask, 63, 48)) {
			crypt5881Write(&m3.crypt, 0x8, (uint16_t) (data >> 48));
		}
		if (lanes(mask, 47, 32)) {
			crypt5881Write(&m3.crypt, 0xa, (uint16_t) (data >> 32));
		}
	} else if (offset == 0x18 && lanes(mask, 63, 48)) {
		crypt5881Write(&m3.crypt, 0xc, __builtin_bswap16((uint16_t) (data >> 48)));
	}
}

// ---- The memory map

static uint64_t ioRead64(uint32_t a, uint64_t mask) {
	if (a < sizeof(m3.ram)) {
		return getBe64(m3.ram + a);
	}
	if (a >= 0xff800000) {
		return getBe64(rom + (a - 0xff800000));
	}
	if (a >= 0xff000000) {
		return getBe64(rom + m3.cromBank + (a - 0xff000000));
	}
	// The bridge's registers, before the I/O mirrored over 0xf0000000 to 0xfeffffff.
	if (a >= 0xf8fff000 && a < 0xf8fff100) {
		unsigned const o = (a - 0xf8fff000) / 8;
		return (uint64_t) m3.bridgeRegs[o * 2] << 32 | m3.bridgeRegs[o * 2 + 1];
	}
	if ((a == 0xf0800cf8 && step < 0x20) || (a >= 0xfec00000 && a < 0xfee00000 && mpc106)) {
		return bridgeAddrRead(mask);
	}
	if ((a == 0xf0c00cf8 && step < 0x20) || (a >= 0xfee00000 && a < 0xff000000 && mpc106)) {
		return bridgeDataRead(mask);
	}
	if (scsiBase && a >= scsiBase && a < scsiBase + 0x100) {
		return scsiRead(a - scsiBase, mask);
	}
	if (a >= 0xf1000000 && a < 0xf1200000) {
		struct M3Tilegen* t = &m3.tilegen;
		if (a < 0xf10f8000) {
			return getBe64(t->charRam + (a - 0xf1000000));
		}
		if (a < 0xf1100000) {
			return getBe64(t->tileRam + (a - 0xf10f8000));
		}
		if (a < 0xf1120000) {
			return getBe64(t->palette + (a - 0xf1100000));
		}
		if (a >= 0xf1180000 && a < 0xf1180100) {
			switch ((a - 0xf1180000) / 8) {
			case 0x00 / 8: return t->reg0;
			case 0x08 / 8: return ~0ull;
			case 0x20 / 8: return (uint64_t) t->layerPriority << 48;
			case 0x40 / 8: return (uint64_t) t->modulate1 << 32 | t->modulate2;
			}
			return 0;
		}
	}
	if ((a & 0xf1000000) == 0xf0000000) {
		uint32_t const s = a & 0xf0ffffff;  // mirrored over 0x0e000000
		if (s >= 0xf0040000 && s < 0xf0040040) {
			uint32_t const reg = (s - 0xf0040000) / 8 * 2;
			uint64_t r = 0;
			if (lanes(mask, 63, 56)) {
				r |= (uint64_t) ioRead((int) reg) << 56;
			}
			if (lanes(mask, 31, 24)) {
				r |= (uint64_t) ioRead((int) reg + 1) << 24;
			}
			return r;
		}
		if (s >= 0xf0080000 && s < 0xf0090000) {
			// The 8251: its data at the first byte, its status at the rest. In Balanced and Fast the first
			// look for room to send has the receiver's part of the status as of the last soundSync, a
			// frame ago at most, as to have it up to date the sound boards must be waited for. A game that
			// looks again once it has seen room is waiting for what they send back (one does as it
			// starts, and gives up on the board without it), and has it whole.
			if (((mask >> 56) & 0xff) || m3.uart.syncByteCount || m3.uart.seenReady || linkExact) {
				soundSync();
			}
			uint64_t r = 0;
			for (int i = 0; i < 8; i++) {
				if ((mask >> (56 - 8 * i)) & 0xff) {
					r |= (uint64_t) i8251Read(&m3.uart, ((s - 0xf0080000) + (uint32_t) i) ? 1 : 0) << (56 - 8 * i);
				}
			}
			return r;
		}
		if (s >= 0xf00c0000 && s < 0xf00e0000) {
			return getBe64(m3.backup + (s - 0xf00c0000));
		}
		if (s >= 0xf0100000 && s < 0xf0100040) {
			return sysRead((s - 0xf0100000) / 8, mask);
		}
		if (s >= 0xf0140000 && s < 0xf0140040) {
			// the RTC: its registers' four bits at the top of each word, with the battery's good
			unsigned const reg = (s - 0xf0140000) / 8 * 2;
			uint64_t const ticks = now() * RTC72421_HZ / cpuHz;
			uint64_t r = 0;
			if (lanes(mask, 63, 56)) {
				r |= (uint64_t) ((uint32_t) rtc72421Read(&m3.rtc, (int) reg, ticks) << 24 | 0x30000) << 32;
			}
			if (lanes(mask, 31, 24)) {
				r |= (uint32_t) rtc72421Read(&m3.rtc, (int) reg + 1, ticks) << 24 | 0x30000;
			}
			return r;
		}
		if (has5881 && s >= 0xf0180000 && s < 0xf01a0000) {
			return getBe64(m3.protRam + (s - 0xf0180000));
		}
		if (has5881 && s >= 0xf01a0000 && s < 0xf01a0040) {
			return cryptRegRead(s - 0xf01a0000, mask);
		}
	}
	if (a >= 0x84000000 && a < 0x84000040) {
		// the Real3D's status, every bit changing at each read; one (in the first word) the vertical
		// blank's
		m3.real3d.status ^= ~0ull;
		if (a == 0x84000000) {
			m3.real3d.status &= ~0x0000000200000000ull;
			if (m3.line >= M3_VBLANK_LINE) {
				m3.real3d.status |= 0x0000000200000000ull;
			}
		}
		return m3.real3d.status;
	}
	if (a >= 0xc0000000 && a < 0xc0040000 && commBoard) {
		return commRead(a - 0xc0000000, mask);
	}
	if (a >= 0xc2000000 && a < 0xc2000100 && step >= 0x20) {
		return dmaRead((a - 0xc2000000) / 8, mask);
	}
	if (a >= 0xc3000000 && a < 0xc3800000 && (features & MDL_M3_ROM_BANK2)) {
		return getBe64(rom + m3.cromBank2 + (a - 0xc3000000));
	}
	unmapped(a);
	return 0;
}

#ifdef ARQMDL_PPC_JIT
// What an idle loop may wait on (cpu/ppc/jit.h's idlePeek): the RAM, the ROM, the comm board while its
// 68000 is in reset, the system registers (the interrupts' state and enables) and the DMA's registers, which only the CPU
// changes while it runs (the rest between runs) and which a read leaves as they were (but for the
// count of the comm board's accesses, which idleRepeat keeps).
static bool idleStable(uint32_t pa) {
	uint32_t const s = pa & 0xf0ffffff;
	return pa >= 0xff000000 || (commBoard && !m3commRunning() && pa >= 0xc0000000 && pa < 0xc0040000) ||
		(pa >= 0xc2000000 && pa < 0xc2000100 && step >= 0x20) ||
		((pa & 0xf1000000) == 0xf0000000 && s >= 0xf0100000 && s < 0xf0100040);
}

static bool idlePeek(uint32_t pa, int size, uint64_t* value) {
	if ((uint64_t) pa + (uint64_t) size <= sizeof(m3.ram)) {
		uint64_t v = 0;
		for (int i = 0; i < size; i++) {
			v = v << 8 | m3.ram[pa + (uint32_t) i];
		}
		*value = v;
		return true;
	}
	if ((pa & 7) + (unsigned) size > 8 || !idleStable(pa)) {
		return false;
	}
	unsigned const shift = (8 - (pa & 7) - (unsigned) size) * 8;
	uint64_t const lanes = (size == 8 ? ~0ull : ((1ull << (size * 8)) - 1)) << shift;
	uint64_t const counted = model3Counts.commAccesses;
	*value = (ioRead64(pa & ~7u, lanes) & lanes) >> shift;
	model3Counts.commAccesses = counted;
	return true;
}

static void idleRepeat(uint32_t pa, int size, bool store, uint64_t value, uint64_t times) {
	if (commBoard && pa >= 0xc0000000 && pa < 0xc0040000) {
		model3Counts.commAccesses += times;
	}
	if (store) {
		switch (size) {
		case 8: wr64(pa, value); break;
		case 4: wr32(pa, (uint32_t) value); break;
		case 2: wr16(pa, (uint32_t) value); break;
		default: wr8(pa, (uint32_t) value); break;
		}
	}
}
#endif

static void ioWrite64(uint32_t a, uint64_t data, uint64_t mask) {
	if (a < sizeof(m3.ram)) {
		putMasked(m3.ram + a, data, mask);
		JIT_STORED(a, 8);
		return;
	}
	if (a >= 0xf8fff000 && a < 0xf8fff100) {
		unsigned const o = (a - 0xf8fff000) / 8;
		m3.bridgeRegs[o * 2] = (uint32_t) (data >> 32);
		m3.bridgeRegs[o * 2 + 1] = (uint32_t) data;
		return;
	}
	if ((a == 0xf0800cf8 && step < 0x20) || (a >= 0xfec00000 && a < 0xfee00000 && mpc106)) {
		bridgeAddrWrite(data, mask);
		return;
	}
	if ((a == 0xf0c00cf8 && step < 0x20) || (a >= 0xfee00000 && a < 0xff000000 && mpc106)) {
		bridgeDataWrite(data, mask);
		return;
	}
	if (scsiBase && a >= scsiBase && a < scsiBase + 0x100) {
		scsiWrite(a - scsiBase, data, mask);
		return;
	}
	if (a >= 0xf1000000 && a < 0xf1200000) {
		struct M3Tilegen* t = &m3.tilegen;
		if (a < 0xf10f8000) {
			putMasked(t->charRam + (a - 0xf1000000), data, mask);
			return;
		}
		if (a < 0xf1100000) {
			putMasked(t->tileRam + (a - 0xf10f8000), data, mask);
			return;
		}
		if (a < 0xf1120000) {
			putMasked(t->palette + (a - 0xf1100000), data, mask);
			model3VideoPaletteWritten(t, a - 0xf1100000);
			return;
		}
		if (a >= 0xf1180000 && a < 0xf1180100) {
			switch ((a - 0xf1180000) / 8) {
			case 0x00 / 8:
				t->reg0 = data;
				break;
			case 0x08 / 8:
				if (lanes(mask, 63, 32)) {
					m3.flipLine = __builtin_bswap32((uint32_t) (data >> 32));  // the ping_pong bit's line
				}
				break;
			case 0x10 / 8:
				setIrq((uint8_t) (data >> 56), false);  // the vertical blank's interrupt acknowledged
				break;
			case 0x20 / 8:
				t->layerPriority = (uint32_t) (data >> 48);
				break;
			case 0x40 / 8:
				t->modulate1 = (uint32_t) (data >> 32);
				t->modulate2 = (uint32_t) data;
				break;
			case 0x60 / 8:
				t->layerScroll[0] = (t->layerScroll[0] & ~mask) | (data & mask);
				break;
			case 0x68 / 8:
				t->layerScroll[1] = (t->layerScroll[1] & ~mask) | (data & mask);
				break;
			}
			return;
		}
	}
	if ((a & 0xf1000000) == 0xf0000000) {
		uint32_t const s = a & 0xf0ffffff;
		if (s >= 0xf0040000 && s < 0xf0040040) {
			uint32_t const reg = (s - 0xf0040000) / 8 * 2;
			if (lanes(mask, 63, 56)) {
				ioWrite((int) reg, (uint8_t) (data >> 56));
			}
			if (lanes(mask, 31, 24)) {
				ioWrite((int) reg + 1, (uint8_t) (data >> 24));
			}
			return;
		}
		if (s >= 0xf0080000 && s < 0xf0090000) {
			for (int i = 0; i < 8; i++) {
				if ((mask >> (56 - 8 * i)) & 0xff) {
					soundWrite((s - 0xf0080000) + (unsigned) i, (uint8_t) (data >> (56 - 8 * i)));
				}
			}
			return;
		}
		if (s >= 0xf00c0000 && s < 0xf00e0000) {
			putMasked(m3.backup + (s - 0xf00c0000), data, mask);
			return;
		}
		if (s >= 0xf0100000 && s < 0xf0100040) {
			sysWrite((s - 0xf0100000) / 8, data, mask);
			return;
		}
		if (s >= 0xf0140000 && s < 0xf0140040) {
			unsigned const reg = (s - 0xf0140000) / 8 * 2;
			if (lanes(mask, 63, 56)) {
				rtc72421Write(&m3.rtc, (int) reg, (uint8_t) (data >> 56));
			}
			if (lanes(mask, 31, 24)) {
				rtc72421Write(&m3.rtc, (int) reg + 1, (uint8_t) (data >> 24));
			}
			return;
		}
		if (has5881 && s >= 0xf0180000 && s < 0xf01a0000) {
			putMasked(m3.protRam + (s - 0xf0180000), data, mask);
			return;
		}
		if (has5881 && s >= 0xf01a0000 && s < 0xf01a0040) {
			cryptRegWrite(s - 0xf01a0000, data, mask);
			return;
		}
	}
	if (a >= 0x88000000 && a < 0x88000008) {
		displayListEnd();  // the Real3D's command: the display list's end
		return;
	}
	if (a >= 0x9c000000 && a < 0x9c000010) {
		unsigned const r = (a & 8) / 4;
		if (lanes(mask, 63, 32)) {
			m3.real3dConfig[r] = __builtin_bswap32((uint32_t) (data >> 32));
		}
		if (lanes(mask, 31, 0)) {
			m3.real3dConfig[r + 1] = __builtin_bswap32((uint32_t) data);
		}
		return;
	}
	if ((a >= 0x8e000000 && a < 0x8e100000) || (a >= 0x98000000 && a < 0x98100000)) {
		uint32_t* to = a < 0x98000000 ? m3.real3d.displayList : m3.real3d.polygon;
		uint32_t const o = (a & 0xfffff) / 8 * 2;
		model3Real3dWritten(a < 0x98000000 ? 0 : 2, o);
		if (lanes(mask, 63, 32)) {
			to[o] = __builtin_bswap32((uint32_t) (data >> 32));
		}
		if (lanes(mask, 31, 0)) {
			to[o + 1] = __builtin_bswap32((uint32_t) data);
		}
		return;
	}
	if (a >= 0xc0000000 && a < 0xc0040000 && commBoard) {
		commWrite(a - 0xc0000000, data, mask);
		return;
	}
	if (a >= 0xc2000000 && a < 0xc2000100 && step >= 0x20) {
		dmaWrite((a - 0xc2000000) / 8, data, mask);
		return;
	}
	if (a == 0xc3800000 && (features & MDL_M3_ROM_BANK2)) {
		if (lanes(mask, 63, 56)) {
			cromBankWrite((uint8_t) (data >> 56), true);
		}
		return;
	}
	unmapped(a);
}

// ---- Running

// The PowerPC run up to a cycle, stopping at the board's own events on the way: the sound board's
// interrupt and the end of a Real3D DMA's busy time.
static void runTo(uint64_t target) {
	while (ppc.cycles < target && !ppc.halted) {
		uint64_t stop = target;
		if (m3.soundIrqEnable && m3.soundAt < stop) {
			stop = m3.soundAt;
		}
		if (m3.dmaBusy && m3.dmaBusyUntil < stop) {
			stop = m3.dmaBusyUntil;
		}
		if (ppc.cycles < stop) {
			ppc.icount = 0;
#ifdef ARQMDL_PPC_JIT
			if (m3Jit && !traceFile && !ppc.halted) {
				ppc.icount += (int32_t) (stop - ppc.cycles);
				jitRunLoop(m3Jit);
			} else
#endif
			{
				ppcRun((int32_t) (stop - ppc.cycles));
			}
			runLogSlice();
		}
		if (m3.soundIrqEnable && ppc.cycles >= m3.soundAt) {
			setIrq(0x40, true);
			m3.soundAt += soundByteCycles();
		}
		if (m3.dmaBusy && ppc.cycles >= m3.dmaBusyUntil) {
			m3.dmaBusy = 0;
		}
	}
	if (ppc.halted && ppc.cycles < target) {
		ppc.cycles = target;
	}
}

// The serial link's clock (500 kHz, from the 16 MHz pixel clock): a line's 41 edges, each 1 us, with the
// sound boards run up to it first (in their 80 MHz units). The PowerPC has run the whole line by then: what
// it reads of the link is up to a line late (docs/OPEN-QUESTIONS.md).
enum { EDGE_UNITS = 80, LINE_EDGES = M3_LINE_PIXELS / 16 };

// The boards given what was sent up to a place (sent's at)
static inline void takeSent(uint64_t to) {
	unsigned out = atomic_load_explicit(&sentOut, memory_order_relaxed);
	unsigned const in = atomic_load_explicit(&sentIn, memory_order_acquire);
	if (out == in) {
		return;
	}
	for (; out != in && sent[out % SENT].at <= to; out++) {
		boardsRxd(sent[out % SENT].level);
	}
	atomic_store_explicit(&sentOut, out, memory_order_release);
}

static void runEdges(uint64_t from) {
	for (int i = 0; i < LINE_EDGES; i++) {
		int const level = (int) (from & 1);
		uint64_t const edge = ++from, at = edge * EDGE_UNITS;
		while (model2sndRunning() && model2sndTime() < at) {
			model2sndStep();
		}
		dsbRunTo(at);
		dsb2RunTo(at);
		takeSent(edge * 2);
		model2sndEdge(level);
		takeSent(edge * 2 + 1);
		i8251Rxc(&receiver, level);
		dsbEdge(level);
		dsb2Edge(level);
	}
}

// ---- The sound board on a thread of its own
//
// A line's edges (runEdges) may run on MDL_THREAD_SOUND, behind the PowerPC. They touch nothing the PowerPC
// does but the 8251, whose transmitter the PowerPC's thread clocks itself (sendEdges), at once. So the PowerPC
// waits for them only where it needs the receiver (soundWrite, the status in Exact), as do the frame's end (for
// the sound) and anything that saves, loads or resets the board. The order of everything is then the one the
// board has without the thread.
enum { SOUND_BATCH = 8 };
static bool soundThreaded;
static atomic_uint soundLines, soundDone;  // lines to run since the two were together, and those run
static uint64_t soundFrom;                 // the edges before the first of them
uint64_t model3SoundSyncs;

static void soundJob(void) {
	unsigned done = atomic_load_explicit(&soundDone, memory_order_relaxed);
	while (done != atomic_load_explicit(&soundLines, memory_order_acquire)) {
		runEdges(soundFrom + (uint64_t) done * LINE_EDGES);
		atomic_store_explicit(&soundDone, ++done, memory_order_release);
	}
}

static void sendEdges(void) {
	for (int i = 0; i < LINE_EDGES; i++) {
		int const level = (int) (m3.edges & 1);
		sendAt = ++m3.edges * 2 + 1;
		i8251Txc(&m3.uart, level);
	}
	sendAt = (m3.edges + 1) * 2;
}

static void soundLine(void) {
	if (!apart) {
		receiver = m3.uart;
		atomic_store(&sentIn, 0);
		atomic_store(&sentOut, 0);
		atomic_store(&soundLines, 0);
		atomic_store(&soundDone, 0);
		soundFrom = m3.edges;
		sentLevel = -1;
		apart = true;
	}
	sendEdges();
	unsigned const lines = atomic_load_explicit(&soundLines, memory_order_relaxed) + 1;
	atomic_store_explicit(&soundLines, lines, memory_order_release);
	if (!soundThreaded) {
		soundJob();
	} else if (lines - atomic_load_explicit(&soundDone, memory_order_relaxed) >= SOUND_BATCH && mdlThreadIdle(MDL_THREAD_SOUND)) {
		mdlThreadRun(MDL_THREAD_SOUND, soundJob);
	}
	// (a line sends a few changes at most: room for the next)
	if (atomic_load_explicit(&sentIn, memory_order_relaxed) - atomic_load_explicit(&sentOut, memory_order_relaxed) > SENT / 2) {
		soundCatchUp();
	}
}

// Every line's edges run
static void soundCatchUp(void) {
	mdlThreadWait(MDL_THREAD_SOUND);
	soundJob();
}

// Every line's edges run, and the 8251 whole: it and the sound boards are this thread's again.
static void soundSync(void) {
	if (!apart) {
		return;
	}
	model3SoundSyncs += soundThreaded;
	soundCatchUp();
	takeSent(UINT64_MAX);
	i8251TakeReceiver(&m3.uart, &receiver);
	apart = false;
}

// MAME's scan_timer_tick: at the vertical blank's line its interrupt, at every other line the two the
// games time themselves by.
static void scanTick(uint32_t line) {
	setIrq(line == M3_VBLANK_LINE ? 0x02 : 0x0c, true);
}

// Where fields go for a GPU renderer (model3SetScene), or NULL.
static struct Model3Scene* scene;

void model3SetScene(struct Model3Scene* s) {
	composeNow();
	scene = s;
	model3Real3dScene(s);
}

void model3SetFastFp(bool on) {
#ifdef ARQMDL_PPC_JIT
	// (compiled code works floating point out as the mode has it: compiled afresh for another)
	if (m3Jit && on != ppc_fpFast) {
		ppc_fpFast = on;
		jitFlush(m3Jit);
	}
#endif
	ppc_fpFast = on;
}

// With the drawing thread (model3SetDrawing): frames end at frameEnd, M3_DRAW_LINES after the vertical
// blank, where the field's tile layers were drawn into back and front (composePending) to have the 3D
// laid between them once it is drawn: at the frame's end, or before the next display list draws. For a GPU
// renderer the thread makes the scene's triangles, taken then too. Not state: frames end with it done.
static bool drawThreaded;
static uint32_t frameEnd;
static bool composePending;
static uint32_t composeBack[MDL_VIDEO_WIDTH * MDL_VIDEO_HEIGHT], composeFront[MDL_VIDEO_WIDTH * MDL_VIDEO_HEIGHT];

static void composeNow(void) {
	if (!composePending) {
		return;
	}
	composePending = false;
	model3Real3dWait();
	if (scene) {
		model3Real3dField(scene);
		return;
	}
	model3VideoMix(m3.real3d.fb, composeBack, composeFront, mdlVideo);
}

void model3SetLinkExact(bool on) {
	linkExact = on;
}

void model3SetDrawing(bool thread) {
	composeNow();
	soundSync();
	// The sound board's thread wants a third core (the main one and the drawing thread's).
	if (thread && sysconf(_SC_NPROCESSORS_ONLN) >= 3) {
		soundThreaded = mdlThreadStart(MDL_THREAD_SOUND);
	} else {
		mdlThreadStop(MDL_THREAD_SOUND);
		soundThreaded = false;
	}
	drawThreaded = model3Real3dThread(thread);
	frameEnd = drawThreaded ? (M3_VBLANK_LINE + M3_DRAW_LINES) % M3_LINES : 0;
}

void model3RunFrame(void) {
	do {
		if (m3.line == M3_VBLANK_LINE) {
			if (scene) {
				composeNow();
				model3VideoLayers(&m3.tilegen, scene->back, scene->front);
				composePending = true;
				if (!drawThreaded) {
					composeNow();
				}
			} else if (drawThreaded) {
				composeNow();
				model3VideoLayers(&m3.tilegen, composeBack, composeFront);
				composePending = true;
			} else {
				model3Real3dWait();
				model3VideoDraw(&m3.tilegen, m3.real3d.fb, mdlVideo);
			}
		}
		if (m3.line == m3.flipLine) {
			m3.pingPong = !m3.pingPong;
		}
		if (!m3.firstLine) {
			scanTick(m3.line);
		}
		m3.firstLine = false;
		uint64_t const end = m3.lineStart + lineCycles;
		runTo(end);
		soundLine();
		m3.lineStart = end;
		m3.line = (m3.line + 1) % M3_LINES;
	} while (m3.line != frameEnd);
	soundSync();
	m3driveRunTo(now());
	m3commRunTo(now());
	composeNow();
	model3Counts.instructions = ppc.insn;
	model3Counts.pc = ppc.pc;
	if (runLog) {
		fprintf(runLog, "frame %08X\n", fnv(m3.ram, sizeof(m3.ram), 2166136261u));
		// ARQMDL_PPC_RAMDUMP=<file>: the RAM at the first frame's end.
		static bool dumped;
		const char* dump = getenv("ARQMDL_PPC_RAMDUMP");
		if (dump && !dumped) {
			dumped = true;
			FILE* f = fopen(dump, "wb");
			if (f) {
				fwrite(m3.ram, 1, sizeof(m3.ram), f);
				fclose(f);
			}
		}
	}
#ifdef ARQMDL_PPC_JIT
	jitFrames++;
#endif
	model3Counts.scsiUnknown = m3.scsi.unknown;
	model3Counts.scsiUnknownAt = m3.scsi.unknownAt;
}

bool model3Stopped(void) {
	return ppc.halted;
}

// ---- Default EEPROMs

// The operator settings a set's boards left the factory with, where starting from a blank EEPROM
// sends the game down a path its cabinets didn't take; the 93C46's cells, low byte first. A set
// without one starts blank, as in MAME, and the game writes its own defaults.
//
// The Step 2.0 version of the football game: its defaults set the country (setting 10, the
// block's byte 0x18 and its copy's 0x52) to Japan, whose attract calls the fatal-error routine where
// its text routine belongs, 26 seconds in. This is the game's own defaults with the country set to
// 1, the plain export title (2 is the Australian one), under the game's CRC-16 (polynomial 0x1021).
//
// The racing games built for linked cabinets leave the factory set to link: two families to be the
// master of a linked pair (the block's byte 0x1e, its "link ID": 1 master, 2 slave, 0 single), and
// two others to be a slave (the byte 0x19, "communication mode"), so that a board on its own waits
// forever for the other cabinets, on a "master controller" screen that takes no test button or in a
// network check. The first two's are their own defaults with the link ID set to single and the
// CRC-16 and the block's copy made again; the second two's, whose checksum isn't known, are the
// EEPROMs the games wrote when the test menu set the mode to "no link". The operator can set them
// back in the test menu, and a saved EEPROM replaces them as for any set.
static const struct {
	uint32_t set;  // the CRC-32 of its name, as struct MdlSet has it
	uint8_t cells[128];
} eepromDefaults[] = {
	{0xc853e9da, {
		0x33, 0x4d, 0x45, 0x53, 0x41, 0x47, 0xb3, 0xd0, 0x19, 0xa2, 0x87, 0x01, 0x01, 0x00, 0x01, 0x00,
		0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x01, 0x01,
		0x01, 0x02, 0x00, 0x00, 0x00, 0x00, 0x03, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
		0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x01, 0x01, 0x01, 0x02, 0x00, 0x00, 0x00, 0x00,
		0x03, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	}},
	{0x0ac88de5, {
		0x33, 0x4d, 0x45, 0x53, 0x41, 0x47, 0x4c, 0xf6, 0x18, 0xa2, 0x03, 0x01, 0x01, 0x00, 0x01, 0x00,
		0xff, 0xff, 0x01, 0xff, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x01, 0x01, 0x00, 0x01, 0x80, 0x80, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0xff, 0xff, 0x01, 0xff, 0x01, 0x01,
		0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x01, 0x00, 0x01, 0x80, 0x80,
		0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	}},
	{0xad503f56, {
		0x33, 0x4d, 0x45, 0x53, 0x41, 0x47, 0x9f, 0xb7, 0x18, 0xa2, 0x04, 0x01, 0x01, 0x00, 0x01, 0x00,
		0xff, 0xff, 0x01, 0xff, 0x01, 0x01, 0x01, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x01, 0x01, 0x00, 0x01, 0x80, 0x80, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0xff, 0xff, 0x01, 0xff, 0x01, 0x01,
		0x01, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x01, 0x00, 0x01, 0x80, 0x80,
		0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	}},
	{0x7b486d70, {
		0x33, 0x4d, 0x45, 0x53, 0x41, 0x47, 0xe4, 0xa7, 0x18, 0xa2, 0x05, 0x01, 0x01, 0x00, 0x01, 0x00,
		0xff, 0xff, 0x01, 0xff, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x01, 0x01, 0x00, 0x01, 0x80, 0x80, 0x00, 0x03, 0x03, 0x04, 0x03, 0x04, 0x00, 0x06, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0xff, 0xff, 0x01, 0xff, 0x01, 0x01,
		0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x01, 0x00, 0x01, 0x80, 0x80,
		0x00, 0x03, 0x03, 0x04, 0x03, 0x04, 0x00, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	}},
	{0xb8c98712, {
		0x33, 0x4d, 0x45, 0x53, 0x41, 0x47, 0xe4, 0xa7, 0x18, 0xa2, 0x05, 0x01, 0x01, 0x00, 0x01, 0x00,
		0xff, 0xff, 0x01, 0xff, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x01, 0x01, 0x00, 0x01, 0x80, 0x80, 0x00, 0x03, 0x03, 0x04, 0x03, 0x04, 0x00, 0x06, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0xff, 0xff, 0x01, 0xff, 0x01, 0x01,
		0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x01, 0x00, 0x01, 0x80, 0x80,
		0x00, 0x03, 0x03, 0x04, 0x03, 0x04, 0x00, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	}},
	{0xa9002666, {
		0x33, 0x4d, 0x45, 0x53, 0x41, 0x47, 0xee, 0x6b, 0x10, 0xa2, 0x43, 0x01, 0x01, 0x00, 0x04, 0x00,
		0xff, 0x02, 0x01, 0xff, 0x01, 0x01, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x01, 0x01, 0x00, 0x01, 0x80, 0x80, 0x00, 0x03, 0x00, 0x00, 0x08, 0x08, 0x02, 0x04, 0x08, 0x08,
		0x08, 0x08, 0x02, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x07, 0x07, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04, 0x00, 0xff, 0x02, 0x01, 0xff, 0x01, 0x01,
		0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x01, 0x00, 0x01, 0x80, 0x80,
		0x00, 0x03, 0x00, 0x00, 0x08, 0x08, 0x02, 0x04, 0x08, 0x08, 0x08, 0x08, 0x02, 0x01, 0x01, 0x01,
		0x01, 0x01, 0x01, 0x01, 0x07, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	}},
	{0x6a7016f5, {
		0x33, 0x4d, 0x45, 0x53, 0x41, 0x47, 0x76, 0x02, 0x10, 0xa2, 0x44, 0x01, 0x01, 0x00, 0x04, 0x00,
		0x01, 0x02, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x01, 0x01, 0x00, 0x01, 0x80, 0x80, 0x01, 0x03, 0x00, 0x00, 0x08, 0x01, 0x02, 0x04, 0x01, 0x01,
		0x01, 0x01, 0x02, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x07, 0x07, 0x14, 0x24, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x04, 0x00, 0x01, 0x02, 0x01, 0x01, 0x01, 0x01,
		0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x01, 0x00, 0x01, 0x80, 0x80,
		0x01, 0x03, 0x00, 0x00, 0x08, 0x01, 0x02, 0x04, 0x01, 0x01, 0x01, 0x01, 0x02, 0x01, 0x01, 0x01,
		0x01, 0x01, 0x01, 0x01, 0x07, 0x07, 0x14, 0x24, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	}},
	{0x8169e240, {
		0x33, 0x4d, 0x45, 0x53, 0x41, 0x47, 0xfe, 0x23, 0x19, 0xa3, 0x99, 0x02, 0x02, 0x00, 0x01, 0x07,
		0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x03, 0x02, 0x00, 0x0e, 0x05, 0x03, 0x80, 0x04,
		0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0xd0, 0x30, 0xd0, 0x30, 0xd0, 0x30, 0x03, 0x80, 0x01, 0x00,
		0x02, 0x02, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x7f, 0x00, 0x68, 0xce, 0x27, 0x00, 0x00, 0x00,
		0x27, 0x25, 0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x7f, 0x00, 0x68, 0xce, 0x00, 0x00, 0x09, 0x00,
		0x05, 0x19, 0xa0, 0x34, 0x00, 0x00, 0x0a, 0x00, 0x00, 0x00, 0x0a, 0x00, 0x0c, 0x00, 0x80, 0x5d,
		0x06, 0x00, 0x28, 0x6c, 0x00, 0x00, 0xe0, 0x05, 0x7f, 0x00, 0x88, 0xce, 0x06, 0x00, 0xa0, 0x87,
	}},
	{0xa32d8092, {
		0x33, 0x4d, 0x45, 0x53, 0x41, 0x47, 0x12, 0x64, 0x19, 0xa3, 0x9d, 0x02, 0x02, 0x00, 0x01, 0x07,
		0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x03, 0x03, 0x00, 0x0e, 0x05, 0x03, 0x80, 0x04,
		0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0xd0, 0x30, 0xd0, 0x30, 0xd0, 0x30, 0x03, 0x80, 0x01, 0x00,
		0x02, 0x02, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x7f, 0x00, 0x68, 0xce, 0x27, 0x00, 0x00, 0x00,
		0x27, 0x25, 0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x7f, 0x00, 0x68, 0xce, 0x00, 0x00, 0x09, 0x00,
		0x05, 0x19, 0xa0, 0x34, 0x00, 0x00, 0x0a, 0x00, 0x00, 0x00, 0x0a, 0x00, 0x0c, 0x00, 0x80, 0x5d,
		0x06, 0x00, 0x28, 0x6c, 0x00, 0x00, 0xe0, 0x05, 0x7f, 0x00, 0x88, 0xce, 0x06, 0x00, 0xa0, 0x87,
	}},
	{0x77893304, {
		0x33, 0x4d, 0x45, 0x53, 0x41, 0x47, 0xfe, 0x23, 0x19, 0xa3, 0x99, 0x02, 0x02, 0x00, 0x01, 0x07,
		0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x03, 0x02, 0x00, 0x0e, 0x05, 0x03, 0x80, 0x04,
		0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0xd0, 0x30, 0xd0, 0x30, 0xd0, 0x30, 0x03, 0x80, 0x01, 0x00,
		0x02, 0x02, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x7f, 0x00, 0x68, 0xce, 0x27, 0x00, 0x00, 0x00,
		0x27, 0x25, 0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x7f, 0x00, 0x68, 0xce, 0x00, 0x00, 0x09, 0x00,
		0x05, 0x19, 0xb8, 0x34, 0x00, 0x00, 0x0a, 0x00, 0x00, 0x00, 0x0a, 0x00, 0x0c, 0x00, 0xc8, 0x5d,
		0x06, 0x00, 0x40, 0x6c, 0x00, 0x00, 0xe0, 0x05, 0x7f, 0x00, 0x88, 0xce, 0x06, 0x00, 0xb8, 0x87,
	}},
	{0x09384fb9, {
		0x33, 0x4d, 0x45, 0x53, 0x41, 0x47, 0x26, 0xac, 0x19, 0xa3, 0x91, 0x02, 0x02, 0x00, 0x01, 0x07,
		0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x03, 0x00, 0x00, 0x0e, 0x05, 0x03, 0x80, 0x04,
		0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0xd0, 0x30, 0xd0, 0x30, 0xd0, 0x30, 0x03, 0x80, 0x01, 0x00,
		0x02, 0x02, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x7f, 0x00, 0x68, 0xce, 0x27, 0x00, 0x00, 0x00,
		0x27, 0x25, 0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x7f, 0x00, 0x68, 0xce, 0x00, 0x00, 0x09, 0x00,
		0x05, 0x19, 0xa0, 0x34, 0x00, 0x00, 0x0a, 0x00, 0x00, 0x00, 0x0a, 0x00, 0x0c, 0x00, 0x80, 0x5d,
		0x06, 0x00, 0x28, 0x6c, 0x00, 0x00, 0xe0, 0x05, 0x7f, 0x00, 0x88, 0xce, 0x06, 0x00, 0xa0, 0x87,
	}},
	{0x8430424c, {
		0x33, 0x4d, 0x45, 0x53, 0x41, 0x47, 0x3c, 0x3e, 0x19, 0xa3, 0x95, 0x02, 0x02, 0x00, 0x01, 0x07,
		0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x03, 0x01, 0x00, 0x0e, 0x05, 0x03, 0x80, 0x04,
		0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0xd0, 0x30, 0xd0, 0x30, 0xd0, 0x30, 0x03, 0x80, 0x00, 0x00,
		0x02, 0x02, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x7f, 0x00, 0x68, 0xce, 0x27, 0x00, 0x00, 0x00,
		0x27, 0x25, 0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x7f, 0x00, 0x68, 0xce, 0x00, 0x00, 0x09, 0x00,
		0x05, 0x19, 0xa0, 0x34, 0x00, 0x00, 0x0a, 0x00, 0x00, 0x00, 0x0a, 0x00, 0x0c, 0x00, 0x80, 0x5d,
		0x06, 0x00, 0x28, 0x6c, 0x00, 0x00, 0xe0, 0x05, 0x7f, 0x00, 0x88, 0xce, 0x06, 0x00, 0xa0, 0x87,
	}},
	{0x6a5abd5b, {
		0x33, 0x4d, 0x45, 0x53, 0x41, 0x47, 0x2f, 0x17, 0x19, 0xa3, 0x5f, 0x01, 0x02, 0x00, 0x01, 0x05,
		0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x02, 0x00, 0xc0, 0x0c, 0x05, 0x00, 0x70, 0x00,
		0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x03, 0x04, 0x03, 0x07, 0x00, 0x01, 0x06, 0x01, 0x01, 0x00,
		0x01, 0x04, 0x00, 0x04, 0x01, 0x00, 0x09, 0x0e, 0x02, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x1f, 0x00, 0x98, 0xde, 0x00, 0x00, 0x41, 0x12,
		0x01, 0x25, 0x00, 0x0a, 0x17, 0x00, 0xe4, 0xa0, 0x1f, 0x00, 0x98, 0xde, 0x1a, 0x00, 0xbc, 0xb2,
		0x00, 0x8e, 0xc0, 0x00, 0x00, 0x00, 0x0a, 0x00, 0x00, 0x00, 0x0a, 0x00, 0x10, 0x00, 0xac, 0x88,
		0x0e, 0x00, 0x88, 0xb1, 0x00, 0x00, 0xd8, 0x05, 0x1f, 0x00, 0xb8, 0xde, 0x0e, 0x00, 0x88, 0xcb,
	}},
};

// The sets with the mechanism board: the CRC-32s of their names (the deluxe and standard cabinets'; the
// upright's has none).
static const uint32_t mechSets[] = {0x20dedfd9, 0xcf3bdc5e, 0x9232e1df};

// The sets with the wheel board above: the CRC-32s of their names (the parent and its clones).
static const uint32_t wheelSets[] = {0xc538b973, 0xb6ac7ff4, 0x3ba47201, 0x4bce868e};

void model3Power(void) {
	soundSync();
	model3Real3dWait();
	composePending = false;
	const struct MdlSet* set = mdlGame.set;
	memset(&m3, 0, sizeof(m3));
	memset(&model3Counts, 0, sizeof(model3Counts));
	model3Active = true;
	rom = mdlGame.region[MDL_REGION_USER1].data;
	romSize = mdlGame.region[MDL_REGION_USER1].size;
	features = set->features;
	step = set->board == MDL_MODEL3_10 ? 0x10 : set->board == MDL_MODEL3_15 ? 0x15 :
		set->board == MDL_MODEL3_20 ? 0x20 : 0x21;
	cpuHz = step == 0x10 ? 66000000 : step == 0x15 ? 100000000 : 166000000;
	lineCycles = (uint32_t) ((uint64_t) cpuHz * M3_LINE_PIXELS / 16000000);
	mpc106 = step >= 0x20;
	real3dId = step < 0x20 || (features & MDL_M3_OLD_REAL3D) ? 0x16c311db : 0x178611db;
	commBoard = step != 0x10;
	has5881 = mdlGame.key5881 != 0;
	scsiBase = (features & MDL_M3_SCSI_C0) ? 0xc0000000 : (features & MDL_M3_SCSI_C1) ? 0xc1000000 :
		(features & MDL_M3_SCSI_F9) ? 0xf9000000 : 0;
	// One family's first Step 1.5 release has its 53C810 at 0xc0000000, as Step 1.0's boards do: its
	// program sets up and polls the chip's registers there (DSA, ISTAT, DMODE) and never touches
	// 0xf9000000, where MAME's init for the whole family puts it, so with the comm board answering at
	// 0xc0000000 instead it waits forever and draws nothing (MAME has the set as not working).
	if (set->name == 0x3ecf8b1c) {
		scsiBase = 0xc0000000;
	}
	if (scsiBase == 0xc0000000) {
		commBoard = false;  // (Step 1.0's map has none there)
	}

	// The PowerPC: a 603e, or on Step 2 a 603r; its time base counts once every four bus cycles (66 MHz).
	ppcPower(step >= 0x20 ? PPC_PVR_603R : PPC_PVR_603E, step == 0x10 ? 4 : step == 0x15 ? 6 : 10);

	memset(m3.backup, 0, sizeof(m3.backup));  // cleared (see "Backup RAM" in docs/OPEN-QUESTIONS.md)
	const uint8_t* eeprom = NULL;
	for (size_t i = 0; i < sizeof(eepromDefaults) / sizeof(eepromDefaults[0]); i++) {
		if (eepromDefaults[i].set == set->name) {
			eeprom = eepromDefaults[i].cells;
		}
	}
	ee93c46Power(&m3.eeprom, eeprom, eeprom ? sizeof(eepromDefaults[0].cells) : 0);
	// ARQMDL_TIME=<seconds since 1970>: the clock's time at power-on, for runs that must repeat.
	const char* fixedTime = getenv("ARQMDL_TIME");
	time_t const t = fixedTime ? (time_t) strtoll(fixedTime, NULL, 10) : time(NULL);
	struct tm local;
#if defined(_WIN32)
	localtime_s(&local, &t);
#else
	localtime_r(&t, &local);
#endif
	int64_t const days = (int64_t) (local.tm_year - 70) * 365 + (local.tm_year - 69) / 4 + local.tm_yday;
	rtc72421Power(&m3.rtc, days * 86400 + local.tm_hour * 3600 + local.tm_min * 60 + local.tm_sec);
	m3.ioPortConfig = 0xff;  // all inputs (its reset)
	memset(m3.ioPortValue, 0xff, sizeof(m3.ioPortValue));
	hasMech = false;
	for (size_t i = 0; i < sizeof(mechSets) / sizeof(mechSets[0]); i++) {
		hasMech |= mechSets[i] == set->name;
	}
	if (hasMech) {
		mechPower();
	}
	hasWheel = false;
	for (size_t i = 0; i < sizeof(wheelSets) / sizeof(wheelSets[0]); i++) {
		hasWheel |= wheelSets[i] == set->name;
	}
	m3drivePower(cpuHz);
	m3commPower(cpuHz);
	hasSki = skiSet(set->name);
	skiPower(&m3.ski);
	i8251Lines[0] = (struct I8251Lines) {uartTxd, uartReady, uartReady};
	i8251Power(&m3.uart, 0);
	i8251Reset(&m3.uart);
	i8251WriteCts(&m3.uart, 0);
	lsi53c810Power(&m3.scsi);
	crypt5881Reset(&m3.crypt);
	model3Real3dPower(step);
	model3VideoPaletteAll(&m3.tilegen);
	model2sndPower();  // the 68000 and two SCSPs (Model 2A-CRX's board with a second SCSP)
	dsbPower();
	dsb2Power();

	// MAME's model3_init
	m3.cromBank = 0x800000;
	m3.cromBank2 = 0x800000;
	bridgeInit();
	tapReset();
	m3.line = 0;
	m3.lineStart = 0;
	m3.firstLine = true;
	stateLogOpen();
#ifdef ARQMDL_PPC_JIT
	jitStart();
#endif
}

void model3NvramSave(uint8_t* data) {
	memcpy(data, m3.backup, sizeof(m3.backup));
	ee93c46Save(&m3.eeprom, data + sizeof(m3.backup));
}

void model3NvramLoad(const uint8_t* data) {
	memcpy(m3.backup, data, sizeof(m3.backup));
	ee93c46Load(&m3.eeprom, data + sizeof(m3.backup));
}

// A state: the board, then the sound board's and the digital sound board's (each its size first).
static size_t soundSizes(uint32_t sizes[3]) {
	sizes[0] = model2sndRunning() ? (uint32_t) model2sndStateSize() : 0;
	sizes[1] = dsbPresent() ? (uint32_t) dsbStateSize() : 0;
	sizes[2] = dsb2Present() ? (uint32_t) dsb2StateSize() : 0;
	return 3 * sizeof(uint32_t) + (size_t) sizes[0] + sizes[1] + sizes[2];
}

size_t model3StateSize(void) {
	uint32_t sizes[3];
	return sizeof(m3) + soundSizes(sizes) + m3driveStateSize() + m3commStateSize();
}

void model3StateSave(void* data) {
	soundSync();
	composeNow();
	model3Real3dWait();
	uint8_t* p = data;
	uint32_t sizes[3];
	soundSizes(sizes);
	memcpy(p, &m3, sizeof(m3));
	p += sizeof(m3);
	memcpy(p, sizes, sizeof(sizes));
	p += sizeof(sizes);
	if (sizes[0]) {
		model2sndStateSave(p);
		p += sizes[0];
	}
	if (sizes[1]) {
		dsbStateSave(p);
		p += sizes[1];
	}
	if (sizes[2]) {
		dsb2StateSave(p);
		p += sizes[2];
	}
	m3driveStateSave(p);
	m3commStateSave(p + m3driveStateSize());
}

bool model3StateLoad(const void* data, size_t size) {
	const uint8_t* p = data;
	uint32_t sizes[3], want[3];
	size_t const total = sizeof(m3) + soundSizes(want) + m3driveStateSize() + m3commStateSize();
	if (size < total) {
		return false;
	}
	memcpy(sizes, p + sizeof(m3), sizeof(sizes));
	if (memcmp(sizes, want, sizeof(sizes)) != 0) {
		return false;
	}
	soundSync();
	model3Real3dWait();
	composePending = false;
	memcpy(&m3, p, sizeof(m3));
	model3Real3dLoaded();
	model3Real3dRedraw(&m3.real3d, sunBelow());
	model3VideoPaletteAll(&m3.tilegen);
	p += sizeof(m3) + sizeof(sizes);
	if (sizes[0]) {
		model2sndStateLoad(p);
		p += sizes[0];
	}
	if (sizes[1]) {
		dsbStateLoad(p);
		p += sizes[1];
	}
	if (sizes[2]) {
		dsb2StateLoad(p);
		p += sizes[2];
	}
	m3driveStateLoad(p);
	m3commStateLoad(p + m3driveStateSize());
#ifdef ARQMDL_PPC_JIT
	if (m3Jit) {
		jitStateLoaded(m3Jit);
	}
#endif
	return true;
}
