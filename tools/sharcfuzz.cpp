/* Copyright (c) 2026 Magnominus
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The SHARC (src/cpu/sharc) checked against MAME 0.289's own interpreter, in lockstep, on random code.
// A test program only: nothing here is in the core.
//
//   sharcfuzz [-class name] [-examples n] [-stats] seed count
//   sharcfuzz -replay seed index
//
// MAME's side is MAME's source, compiled here as it is: sharc.h, sharcinternal.ipp, sharcdma.hxx,
// sharcops.hxx (with compute.hxx), sharcops_table.cpp and, from sharc.cpp, the interpreter's functions
// (tools/sharcfuzz/extract.awk copies them out: CHANGE_PC, the IOP and memory handlers, check_interrupts,
// execute_run...), against tools/sharcfuzz/emu.h, a stand-in for the little of MAME's emu.h they use.
// Its buses are pgm_2m and data_2m over plain arrays: the internal RAM, the short-word view (MODE1's SSE
// selects it; it replaces the reads only, writes still go through, as MAME's views copy what is under
// them), the IOP registers, and outside them a data bus that reads a hash of the address and records
// writes, and a program bus that reads 0 (Model 2B maps nothing there). arqMDL's side
// (tools/sharcfuzz-arq.c) is src/cpu/sharc/sharc.inc built as the machine builds it, on the same buses.
//
// Each test (made from seed and its index, so that -replay makes it again):
//   - a random state for MAME's core: registers (integers, floats of every kind, NaNs and infinities),
//     the alternate registers, the DAGs (addresses in the RAM, its mirrors, the short words, the IOP
//     registers and outside; small modifiers; circular buffers now and then), MODE1, MODE2, ASTAT, STKY,
//     the PC, loop and status stacks (loop ends near the code), a pending MODE1 write, a delayed branch
//     in flight, a pending interrupt, idle, a DMA running... MAME's device_post_load then derives what
//     it derives from the stacks (PCSTK, the loop registers, STKY's empty and full bits), and the state
//     is copied to arqMDL's core;
//   - six random instructions at a random address in the program RAM (the RAM around them holds random
//     instructions too), weighted toward the computations, the multifunction moves, the ureg moves, DAG
//     modifies, loops, jumps and calls and conditions, with valid fields (computations, shifts, uregs)
//     most of the time, and a few fully random words;
//   - 1 to 40 cycles run on both, one cycle at a time mostly, sometimes several, now and then after the
//     host has done something (external_iop_write, external_dma_write, an IRQ line), the whole state
//     compared after each step: every register (the alternates too), the DAGs, the stacks, the loop
//     state, the pipeline, the DMA, the latency effect, the RAM words written, the data bus's writes and
//     the FLAG outputs; at the end the whole RAM.
// A test where MAME throws (fatalerror or emu_fatalerror: an unknown register, opcode, stack fault...) or
// arms a timer (a delayed IOP write: the DMA starting) is skipped. A difference is reported under the
// instruction that made it (its class, as MAME's opcode table names them, and the computation, shift or
// ureg it carries); -replay prints that test's state and every step.
//
// -class name gives the test's first instruction that class (a name from the table below), -examples
// how many differences are printed for each kind (2); -stats counts the instructions run (per class, in
// the tests that weren't skipped) and the computations among them.
//
// Built by the CMake target sharcfuzz (cmake -DARQMDL_SHARCFUZZ=<MAME 0.289's src/devices/cpu/sharc>), or
// by hand from the repository's top, with MAME's directory in M:
//
//   awk -v names="$(cat tools/sharcfuzz/functions)" -f tools/sharcfuzz/extract.awk $M/sharc.cpp
//       > sharcfuzz-mame.ipp
//   cc -O3 -std=c11 -ffp-contract=off -Isrc/cpu/sharc -c tools/sharcfuzz-arq.c -o sharcfuzz-arq.o
//   c++ -O3 -std=c++20 -ffp-contract=off -fno-strict-aliasing -Itools/sharcfuzz -I$M -I.
//       tools/sharcfuzz.cpp sharcfuzz-arq.o -o sharcfuzz -lm
//
// (tools/sharcfuzz/functions lists the functions taken from sharc.cpp.)

#include "emu.h"

#define private public
#define protected public
#include "sharc.h"
#undef private
#undef protected
#include "sharcinternal.ipp"

#include <cinttypes>
#include <map>

class adsp21062_device::frontend {};

#include "sharcfuzz-mame.ipp"

#include "sharcdma.hxx"
#include "sharcops.hxx"
#include "sharcops_table.cpp"

namespace arq {
#include "../src/cpu/sharc/sharc.h"
}

extern "C" {
extern arq::SHARC sharcfuzzArq;
void sharcfuzzArqRun(int cycles);
void sharcfuzzArqExternalIopWrite(uint32_t address, uint32_t data);
void sharcfuzzArqExternalDmaWrite(uint32_t address, uint64_t data);
void sharcfuzzArqSetInput(int line, int state);
uint32_t sharcfuzzExtRead(uint32_t address);
void sharcfuzzExtWrite(int side, uint32_t address, uint32_t data);
void sharcfuzzFlagOut(int side, int n, int state);
void sharcfuzzArqHook(uint32_t pc);
void sharcfuzzArqLog(const char* format, ...);
}

/*****************************************************************************/
// MAME's device: what sharc.cpp's constructor and device_start set for the interpreter, the rest stubs.

adsp21062_device::adsp21062_device(const machine_config& mconfig, const char* tag, device_t* owner, uint32_t clock)
		: m_core(nullptr), m_boot_mode(BOOT_MODE_HOST), m_enable_drc(false) {
	(void) mconfig;
	(void) tag;
	(void) owner;
	(void) clock;
}

adsp21062_device::~adsp21062_device() {}

void adsp21062_device::device_start() {}
void adsp21062_device::device_reset() {}
void adsp21062_device::device_pre_save() {}
adsp21062_device::space_config_vector adsp21062_device::memory_space_config() const {
	return {};
}
std::unique_ptr<util::disasm_interface> adsp21062_device::create_disassembler() {
	return nullptr;
}
void adsp21062_device::state_import(const device_state_entry& entry) {
	(void) entry;
}
void adsp21062_device::state_export(const device_state_entry& entry) {
	(void) entry;
}
void adsp21062_device::execute_run_drc() {
	throw sharcfuzz_throw{"recompiler"};
}
std::string adsp21062_device::disassemble_one(uint32_t pc, uint64_t opcode) {
	(void) pc;
	(void) opcode;
	return std::string();
}

static adsp21062_device* mame;
static emu_timer timer;
static uint32_t pristine[2][0x8000];
static uint32_t (*mameBlocks)[0x8000];
static std::vector<uint32_t> dirty;  // block << 15 | word: the RAM words MAME's side wrote in this test
static uint8_t dirtyMark[2][0x8000];

static void markDirty(unsigned n, uint32_t word) {
	if (!dirtyMark[n][word]) {
		dirtyMark[n][word] = 1;
		dirty.push_back(n << 15 | word);
	}
}

// What each side did on the buses, per step: the data bus's writes outside the chip, and the FLAG pins.
struct Side {
	std::vector<std::pair<uint32_t, uint32_t>> extWrites;
	std::vector<std::pair<int, int>> flagOuts;
	std::vector<uint32_t> pcs;
	std::string log;
};
static Side sides[2];  // MAME's, arqMDL's

uint32_t sharcfuzzExtRead(uint32_t address) {
	uint32_t x = address * 0x9e3779b1u;
	x ^= x >> 15;
	x *= 0x85ebca6bu;
	x ^= x >> 13;
	return x;
}

void sharcfuzzExtWrite(int side, uint32_t address, uint32_t data) {
	if (sides[side].extWrites.size() < 64) {
		sides[side].extWrites.emplace_back(address, data);
	}
}

void sharcfuzzFlagOut(int side, int n, int state) {
	if (sides[side].flagOuts.size() < 64) {
		sides[side].flagOuts.emplace_back(n, state);
	}
}

void sharcfuzz_flag_out(int n, int state) {
	sharcfuzzFlagOut(0, n, state);
}

void sharcfuzz_timer_armed() {
	throw sharcfuzz_throw{"timer armed (a delayed IOP write)"};
}

void sharcfuzz_instruction_hook(offs_t pc) {
	if (sides[0].pcs.size() < 64) {
		sides[0].pcs.push_back(pc);
	}
}

void sharcfuzzArqHook(uint32_t pc) {
	if (sides[1].pcs.size() < 64) {
		sides[1].pcs.push_back(pc);
	}
}

void sharcfuzzArqLog(const char* format, ...) {
	char text[256];
	va_list args;
	va_start(args, format);
	vsnprintf(text, sizeof text, format, args);
	va_end(args);
	if (sides[1].log.size() < 1024) {
		sides[1].log += text;
	}
}

// pgm_2m: block 0 at 0x20000-0x24fff, block 1 at its mirrors (0x18000); nothing else.
static uint64_t mameRq(void* ctx, offs_t a) {
	(void) ctx;
	a &= 0xffffff;
	if (a >= 0x20000 && a <= 0x3ffff && (a & 0x7fff) < 0x5000) {
		return (a & 0x18000) ? mame->pm_r<1>(a & 0x7fff) : mame->pm_r<0>(a & 0x7fff);
	}
	return 0;
}

static void mameWq(void* ctx, offs_t a, uint64_t d, uint64_t mask) {
	(void) ctx;
	a &= 0xffffff;
	if (a >= 0x20000 && a <= 0x3ffff && (a & 0x7fff) < 0x5000) {
		uint32_t const offset = a & 0x7fff;
		unsigned const n = (a & 0x18000) != 0;
		if (n) {
			mame->pm_w<1>(offset, d, mask);
		} else {
			mame->pm_w<0>(offset, d, mask);
		}
		// the words pm_w writes
		uint32_t const base = (offset & 0xfff) + (offset >> 13) * (3 << 12);
		uint32_t const first = (offset >> 12) & 1 ? base + 0x1000 : base;
		markDirty(n, first);
		markDirty(n, first + 0x1000);
	}
}

// data_2m: the IOP registers, the RAM (block 1 at the mirrors), the short words (block 1 at 0x30000's
// mirrors; the view sign-extends the reads), and outside them the fuzzer's bus.
static uint32_t mameRd(void* ctx, offs_t a) {
	(void) ctx;
	if (a <= 0xff) {
		return mame->iop_r(a);
	}
	if (a >= 0x20000 && a <= 0x3ffff) {
		return mameBlocks[(a & 0x18000) != 0][a & 0x7fff];
	}
	if (a >= 0x40000 && a <= 0x7ffff) {
		offs_t const offset = a & 0xffff;
		bool const n = (a & 0x30000) != 0;
		if (mame->m_dm_short_view.slot == 0) {
			return n ? mame->dm_short_se_r<1>(offset) : mame->dm_short_se_r<0>(offset);
		}
		return n ? mame->dm_short_r<1>(offset) : mame->dm_short_r<0>(offset);
	}
	return sharcfuzzExtRead(a);
}

static void mameWd(void* ctx, offs_t a, uint32_t d) {
	(void) ctx;
	if (a <= 0xff) {
		mame->iop_w(a, d);
		return;
	}
	if (a >= 0x20000 && a <= 0x3ffff) {
		unsigned const n = (a & 0x18000) != 0;
		mameBlocks[n][a & 0x7fff] = d;
		markDirty(n, a & 0x7fff);
		return;
	}
	if (a >= 0x40000 && a <= 0x7ffff) {
		offs_t const offset = a & 0xffff;
		unsigned const n = (a & 0x30000) != 0;
		if (n) {
			mame->dm_short_w<1>(offset, d);
		} else {
			mame->dm_short_w<0>(offset, d);
		}
		markDirty(n, offset >> 1);
		return;
	}
	sharcfuzzExtWrite(0, a, d);
}

static void mameStart() {
	static machine_config config;
	mame = new adsp21062_device(config, "sharc", nullptr, 0);
	mame->m_heap_core = std::make_unique<adsp21062_device::sharc_internal_state>();
	mame->m_core = mame->m_heap_core.get();
	memset(mame->m_core, 0, sizeof(adsp21062_device::sharc_internal_state));
	mame->build_opcode_table();
	mame->m_core->delayed_iop_timer = &timer;
	for (auto& op : mame->m_core->dma_op) {
		op.timer = &timer;
	}
	mame->set_icountptr(mame->m_core->icount);
	mameBlocks = new uint32_t[2][0x8000]();
	mame->m_blocks[0] = mameBlocks[0];
	mame->m_blocks[1] = mameBlocks[1];
	for (sharcfuzz_bus* bus : {&mame->m_program, &mame->m_data}) {
		bus->rq = mameRq;
		bus->wq = mameWq;
		bus->rd = mameRd;
		bus->wd = mameWd;
	}
}

/*****************************************************************************/
// Random numbers (splitmix64).

struct Rng {
	uint64_t s;
	uint64_t next() {
		uint64_t z = (s += 0x9e3779b97f4a7c15u);
		z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9u;
		z = (z ^ (z >> 27)) * 0x94d049bb133111ebu;
		return z ^ (z >> 31);
	}
	uint32_t u32() { return uint32_t(next()); }
	uint32_t below(uint32_t n) { return uint32_t((next() >> 32) * n >> 32); }
	bool chance(unsigned percent) { return below(100) < percent; }
	int range(int lo, int hi) { return lo + int(below(uint32_t(hi - lo + 1))); }
};

/*****************************************************************************/
// The instructions: MAME's opcode table, weighted, and how each one's fields are made.

enum Field { F_NONE, F_COMPUTE = 1, F_UREG23 = 2, F_UREG2USEG = 4, F_UREG32_GET = 8, F_UREG32_SET = 16,
	F_SHIFT = 32, F_ABS = 64, F_REL24 = 128, F_LOOP = 256, F_DMADDR = 512, F_PMADDR = 1024, F_DMOFF = 2048,
	F_PMOFF = 4096, F_COUNT = 8192, F_MODE1IMM = 16384, F_BITOP = 32768 };

struct OpClass {
	const char* name;
	uint16_t mask, bits;
	unsigned weight;
	unsigned fields;
};

static const OpClass classes[] = {
	{"compute_dreg_dm_dreg_pm", 0xe000, 0x2000, 8, F_COMPUTE},
	{"compute", 0xff00, 0x0100, 14, F_COMPUTE},
	{"compute_ureg_dmpm_premod", 0xf000, 0x4000, 4, F_COMPUTE | F_UREG23},
	{"compute_ureg_dmpm_postmod", 0xf000, 0x5000, 4, F_COMPUTE | F_UREG23},
	{"compute_dm_to_dreg_immmod", 0xf180, 0x6000, 2, F_COMPUTE},
	{"compute_dreg_to_dm_immmod", 0xf180, 0x6080, 2, F_COMPUTE},
	{"compute_pm_to_dreg_immmod", 0xf180, 0x6100, 2, F_COMPUTE},
	{"compute_dreg_to_pm_immmod", 0xf180, 0x6180, 2, F_COMPUTE},
	{"compute_ureg_to_ureg", 0xf000, 0x7000, 6, F_COMPUTE | F_UREG2USEG},
	{"imm_shift_dreg_dmpm", 0xf000, 0x8000, 3, F_SHIFT},
	{"imm_shift", 0xff00, 0x0200, 6, F_SHIFT},
	{"compute_modify", 0xff00, 0x0400, 3, F_COMPUTE},
	{"direct_jump", 0xff80, 0x0600, 2, F_ABS},
	{"direct_call", 0xff80, 0x0680, 2, F_ABS},
	{"relative_jump", 0xff80, 0x0700, 2, F_REL24},
	{"relative_call", 0xff80, 0x0780, 2, F_REL24},
	{"indirect_jump", 0xff80, 0x0800, 2, F_COMPUTE},
	{"indirect_call", 0xff80, 0x0880, 2, F_COMPUTE},
	{"relative_jump_compute", 0xff80, 0x0900, 2, F_COMPUTE},
	{"relative_call_compute", 0xff80, 0x0980, 1, F_COMPUTE},
	{"indirect_jump_compute_dreg_dm", 0xe000, 0xc000, 2, F_COMPUTE},
	{"relative_jump_compute_dreg_dm", 0xe000, 0xe000, 2, F_COMPUTE},
	{"rts", 0xff00, 0x0a00, 2, F_COMPUTE},
	{"rti", 0xff00, 0x0b00, 1, F_COMPUTE},
	{"do_until_counter_imm", 0xff00, 0x0c00, 3, F_LOOP | F_COUNT},
	{"do_until_counter_ureg", 0xff00, 0x0d00, 2, F_LOOP | F_UREG32_GET},
	{"do_until", 0xff00, 0x0e00, 2, F_LOOP},
	{"dm_to_ureg_direct", 0xff00, 0x1000, 2, F_UREG32_SET | F_DMADDR},
	{"ureg_to_dm_direct", 0xff00, 0x1100, 2, F_UREG32_GET | F_DMADDR},
	{"pm_to_ureg_direct", 0xff00, 0x1200, 1, F_UREG32_SET | F_PMADDR},
	{"ureg_to_pm_direct", 0xff00, 0x1300, 1, F_UREG32_GET | F_PMADDR},
	{"dm_to_ureg_indirect", 0xf100, 0xa000, 2, F_UREG32_SET | F_DMOFF},
	{"ureg_to_dm_indirect", 0xf100, 0xa100, 2, F_UREG32_GET | F_DMOFF},
	{"pm_to_ureg_indirect", 0xf100, 0xb000, 1, F_UREG32_SET | F_PMOFF},
	{"ureg_to_pm_indirect", 0xf100, 0xb100, 1, F_UREG32_GET | F_PMOFF},
	{"imm_to_dmpm", 0xf000, 0x9000, 2, F_NONE},
	{"imm_to_ureg", 0xff00, 0x0f00, 5, F_UREG32_SET | F_MODE1IMM},
	{"sysreg_bitop", 0xff00, 0x1400, 3, F_BITOP},
	{"modify", 0xff80, 0x1600, 2, F_NONE},
	{"bit_reverse", 0xff80, 0x1680, 0, F_NONE},
	{"push_pop_stacks", 0xff00, 0x1700, 2, F_NONE},
	{"nop", 0xff80, 0x0000, 1, F_NONE},
	{"idle", 0xff80, 0x0080, 1, F_NONE},
};
enum { CLASSES = sizeof classes / sizeof classes[0] };
static unsigned totalWeight;

// What MAME implements, found by asking it (a field it doesn't know throws): the computations (opcode
// bits 12-22, the rest 0), the immediate shifts, and the uregs it reads and writes.
static std::vector<uint32_t> validCompute;
static std::vector<int> validShift, validGet, validSet, validBoth;

static void mameClear() {
	memset(mame->m_core, 0, offsetof(adsp21062_device::sharc_internal_state, dma_op));
	mame->m_core->stky = 0x05400000;  // PCEM, SSEM, LSEM
	mame->m_core->systemreg_latency_reg = -1;
	mame->m_dm_short_view.slot = -1;
}

static void probe() {
	for (uint32_t v = 0; v < 0x800; v++) {
		mameClear();
		try {
			mame->COMPUTE(v << 12);
			validCompute.push_back(v << 12);
		} catch (sharcfuzz_throw&) {
		} catch (emu_fatalerror&) {
		}
	}
	for (int op = 0; op < 64; op++) {
		mameClear();
		try {
			mame->SHIFT_OPERATION_IMM(op, 0, 0, 0);
			validShift.push_back(op);
		} catch (sharcfuzz_throw&) {
		} catch (emu_fatalerror&) {
		}
	}
	for (int ureg = 0; ureg < 256; ureg++) {
		bool get = false, set = false;
		mameClear();
		try {
			mame->GET_UREG(ureg);
			get = true;
		} catch (sharcfuzz_throw&) {
		} catch (emu_fatalerror&) {
		}
		mameClear();
		try {
			mame->SET_UREG(ureg, 0);
			set = true;
		} catch (sharcfuzz_throw&) {
		} catch (emu_fatalerror&) {
		}
		if (get) {
			validGet.push_back(ureg);
		}
		if (set) {
			validSet.push_back(ureg);
		}
		if (get && set) {
			validBoth.push_back(ureg);
		}
	}
	mameClear();
	sides[0] = Side();
	for (auto& c : classes) {
		totalWeight += c.weight;
	}
}

template <typename T>
static T pick(Rng& r, const std::vector<T>& list) {
	return list[r.below(uint32_t(list.size()))];
}

// The IOP registers MAME's iop_w knows (iop_r knows 0x00 and 0x37).
static const uint8_t iopRegs[] = {0x00, 0x02, 0x04, 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x14, 0x17, 0x1c,
	0x1d, 0x20, 0x37, 0x40, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x4b, 0x4c, 0x4d, 0x4e, 0x4f};

static uint32_t iopAddress(Rng& r) {
	return r.chance(90) ? iopRegs[r.below(sizeof iopRegs)] : r.below(0x100);
}

static uint32_t dmAddress(Rng& r) {
	unsigned const k = r.below(100);
	if (k < 35) {
		return 0x20000 + (r.u32() & 0x7fff);
	}
	if (k < 45) {
		return 0x20000 | ((1 + r.below(3)) << 15) | (r.u32() & 0x7fff);
	}
	if (k < 65) {
		return 0x40000 + (r.u32() & 0x3ffff);
	}
	if (k < 68) {
		return iopAddress(r);
	}
	if (k < 85) {
		return 0x400000 + (r.u32() & 0x1ffffff);
	}
	return r.u32();
}

static uint32_t pmAddress(Rng& r) {
	unsigned const k = r.below(100);
	if (k < 60) {
		return 0x20000 + r.below(0x5000);
	}
	if (k < 75) {
		return 0x20000 | ((1 + r.below(3)) << 15) | r.below(0x5000);
	}
	if (k < 85) {
		return 0x25000 + r.below(0x3000);
	}
	return r.u32() & 0xffffff;
}

static uint32_t smallSigned(Rng& r, int lo, int hi) {
	return uint32_t(r.range(lo, hi));
}

static int classOf(uint64_t opcode) {
	uint16_t const op = uint16_t(((opcode >> 39) & 0x1ff) << 7);
	for (int k = 0; k < CLASSES; k++) {
		if ((op & classes[k].mask) == classes[k].bits) {
			return k;
		}
	}
	return -1;
}

static int classNamed(const char* name) {
	for (int k = 0; k < CLASSES; k++) {
		if (!strcmp(classes[k].name, name)) {
			return k;
		}
	}
	return -1;
}

// An instruction for address at; mode1 is MODE1 when the test starts (a MODE1 write keeps its BR8, BR0
// and SRCU bits, which MAME stops on changing, most of the time).
static uint64_t makeInstruction(Rng& r, uint32_t at, uint32_t mode1, int force) {
	if (force < 0 && r.chance(4)) {
		return r.next() & 0xffffffffffffu;
	}
	int k = force;
	if (k < 0) {
		uint32_t w = r.below(totalWeight);
		for (k = 0; w >= classes[k].weight; k++) {
			w -= classes[k].weight;
		}
	}
	OpClass const& c = classes[k];
	uint64_t const top = (c.bits | (r.u32() & ~c.mask)) & 0xffff;
	uint64_t op = top << 32 | r.u32();
	auto put = [&op](unsigned at, unsigned width, uint64_t value) {
		uint64_t const mask = ((uint64_t(1) << width) - 1) << at;
		op = (op & ~mask) | ((value << at) & mask);
	};
	if (c.fields & F_COMPUTE) {
		unsigned const n = r.below(100);
		if (n < 15) {
			put(0, 23, 0);
		} else if (n < 95) {
			put(0, 23, pick(r, validCompute) | (r.u32() & 0xfff));
		}
	}
	if ((c.fields & F_UREG23) && r.chance(90)) {
		put(23, 8, uint64_t(pick(r, validBoth)));
	}
	if ((c.fields & F_UREG2USEG) && r.chance(90)) {
		put(36, 8, uint64_t(pick(r, validGet)));
		put(23, 8, uint64_t(pick(r, validSet)));
	}
	if ((c.fields & F_UREG32_GET) && r.chance(90)) {
		put(32, 8, uint64_t(pick(r, validGet)));
	}
	if ((c.fields & F_UREG32_SET) && r.chance(90)) {
		put(32, 8, uint64_t(pick(r, validSet)));
	}
	if ((c.fields & F_SHIFT) && r.chance(90)) {
		put(16, 6, uint64_t(pick(r, validShift)));
	}
	if ((c.fields & F_ABS) && r.chance(85)) {
		put(0, 24, r.chance(80) ? at + smallSigned(r, -4, 12) : pmAddress(r));
	}
	if ((c.fields & F_REL24) && r.chance(85)) {
		put(0, 24, smallSigned(r, -4, 12));
	}
	if ((c.fields & F_LOOP) && r.chance(85)) {
		put(0, 24, r.chance(80) ? smallSigned(r, 1, 6) : smallSigned(r, -3, 12));
	}
	if ((c.fields & F_COUNT) && r.chance(85)) {
		put(24, 16, r.chance(90) ? r.range(1, 5) : 0);
	}
	if ((c.fields & F_DMADDR) && r.chance(90)) {
		put(0, 32, dmAddress(r));
	}
	if ((c.fields & F_PMADDR) && r.chance(90)) {
		put(0, 24, pmAddress(r));
	}
	if ((c.fields & F_DMOFF) && r.chance(80)) {
		put(0, 32, smallSigned(r, -4, 4));
	}
	if ((c.fields & F_PMOFF) && r.chance(80)) {
		put(0, 24, smallSigned(r, -4, 4));
	}
	if ((c.fields & F_MODE1IMM) && ((op >> 32) & 0xff) == 0x7b && r.chance(90)) {
		put(0, 3, mode1);
	}
	if ((c.fields & F_BITOP) && r.chance(90)) {
		static const int bops[] = {0, 1, 2, 4, 5};
		static const int sregs[] = {0x0, 0x1, 0x9, 0xa, 0xb, 0xc, 0xd, 0xe};
		put(37, 3, bops[r.below(5)]);
		put(32, 4, sregs[r.below(8)]);
	}
	if ((c.fields & F_BITOP) && ((op >> 32) & 0xf) == 0xb && r.chance(90)) {
		put(0, 3, 0);
	}
	return op & 0xffffffffffffu;
}

// A key for the kind of instruction a difference came from: the class, and the computation, shift or
// ureg it carries.
static std::string describe(uint64_t opcode) {
	int const k = classOf(opcode);
	if (k < 0) {
		return "unimplemented";
	}
	std::string s = classes[k].name;
	char text[64];
	unsigned const f = classes[k].fields;
	if (f & F_COMPUTE) {
		uint32_t const compute = opcode & 0x7fffff;
		if (!compute) {
			s += " (no compute)";
		} else if (compute & 0x400000) {
			snprintf(text, sizeof text, " multi %02x", unsigned(compute >> 16) & 0x3f);
			s += text;
		} else {
			static const char* const unit[] = {"alu", "mul", "shift", "unit3"};
			snprintf(text, sizeof text, " %s %02x", unit[(compute >> 20) & 3], unsigned(compute >> 12) & 0xff);
			s += text;
		}
	}
	if (f & F_SHIFT) {
		snprintf(text, sizeof text, " shift %02x", unsigned(opcode >> 16) & 0x3f);
		s += text;
	}
	if (f & F_UREG23) {
		snprintf(text, sizeof text, " ureg %02x %s", unsigned(opcode >> 23) & 0xff, (opcode >> 31) & 1 ? "w" : "r");
		s += text;
	}
	if (f & F_UREG2USEG) {
		snprintf(text, sizeof text, " %02x<-%02x", unsigned(opcode >> 23) & 0xff, unsigned(opcode >> 36) & 0xff);
		s += text;
	}
	if (f & (F_UREG32_GET | F_UREG32_SET)) {
		snprintf(text, sizeof text, " ureg %02x", unsigned(opcode >> 32) & 0xff);
		s += text;
	}
	if (f & F_BITOP) {
		snprintf(text, sizeof text, " op %u sreg %x", unsigned(opcode >> 37) & 7, unsigned(opcode >> 32) & 0xf);
		s += text;
	}
	return s;
}

/*****************************************************************************/
// The state.

static uint32_t randomReg(Rng& r) {
	static const uint32_t special[] = {0x00000000, 0x80000000, 0x3f800000, 0xbf800000, 0x3f000000, 0x40000000,
		0x7f800000, 0xff800000, 0x7fc00000, 0xffffffff, 0x7fffffff, 0x00000001, 0x007fffff, 0x00800000,
		0x80800000, 0x7f7fffff, 0xff7fffff, 0x4f000000, 0xcf000000, 0x4effffff, 0x4f800000, 0x33800000,
		0x0d800000, 0x00400000};
	switch (r.below(10)) {
	case 0:
		return r.below(9);
	case 1:
		return uint32_t(-int32_t(r.below(9)));
	case 2:
		return special[r.below(sizeof special / sizeof special[0])];
	case 3:
	case 4: {
		float const f = float(int32_t(r.u32() % 2001) - 1000) / float(1 + r.below(64));
		uint32_t bits;
		memcpy(&bits, &f, 4);
		return bits;
	}
	case 5:
		return (r.u32() & 0x807fffff) | (uint32_t(r.range(100, 155)) << 23);
	default:
		return r.u32();
	}
}

static void randomDag(Rng& r, adsp21062_device::sharc_internal_state::SHARC_DAG& dag, bool pm) {
	for (int k = 0; k < 8; k++) {
		dag.i[k] = pm ? pmAddress(r) : dmAddress(r);
		dag.m[k] = r.chance(75) ? smallSigned(r, -3, 3) : r.u32();
		dag.l[k] = r.chance(70) ? 0 : (r.chance(85) ? r.range(1, 8) : r.u32());
		if (r.chance(80)) {
			dag.b[k] = dag.i[k] - (dag.l[k] && dag.l[k] < 16 ? r.below(dag.l[k] + 1) : r.below(4));
		} else {
			dag.b[k] = r.u32();
		}
	}
}

// What the host does between steps: an IOP register written from outside (external_iop_write), a word
// into the external port's DMA buffer (external_dma_write), an IRQ line (execute_set_input).
struct HostAction {
	uint8_t kind;  // 0 none, 1 IOP write, 2 DMA write, 3 IRQ line
	uint32_t address;
	uint64_t data;
};

struct Test {
	uint32_t at;          // the test's first instruction
	uint64_t code[6];     // and the ones after it
	int cycles;           // cycles run
	uint8_t steps[40];    // in steps of so many
	HostAction host[40];  // and before each, the host's action
	int nsteps;
};

static void randomState(Rng& r, Test& t) {
	auto& c = *mame->m_core;
	memset(&c, 0, offsetof(adsp21062_device::sharc_internal_state, delayed_iop_timer));
	uint32_t const at = t.at;

	for (int k = 0; k < 16; k++) {
		c.r[k].r = int32_t(randomReg(r));
		c.reg_alt[k].r = int32_t(randomReg(r));
	}
	c.mrf = r.chance(50) ? r.next() : uint64_t(int64_t(int32_t(randomReg(r))));
	c.mrb = r.chance(50) ? r.next() : uint64_t(int64_t(int32_t(randomReg(r))));
	c.px = r.next() & 0xffffffffffffu;

	for (auto& p : c.pcstack) {
		p = r.chance(80) ? at + smallSigned(r, -4, 12) : pmAddress(r);
	}
	c.pcstkp = r.chance(80) ? r.below(6) : r.below(31);
	for (int k = 0; k < 6; k++) {
		uint32_t const type = r.below(4), code = r.below(32);
		uint32_t const addr = (r.chance(85) ? at + smallSigned(r, -1, 8) : pmAddress(r)) & 0xffffff;
		c.lastack[k] = type << 30 | code << 24 | addr;
		c.lcstack[k] = r.chance(80) ? r.range(1, 5) : r.u32();
	}
	c.lstkp = r.chance(95) ? r.below(6) : 6;
	c.status_stkp = r.below(6);
	for (auto& s : c.status_stack) {
		s.mode1 = r.u32() & 0x7fff8;
		s.astat = r.u32();
	}

	randomDag(r, c.dag1, false);
	randomDag(r, c.dag2, true);
	randomDag(r, c.dag1_alt, false);
	randomDag(r, c.dag2_alt, true);
	for (auto& d : c.dma) {
		d.control = r.chance(50) ? 0 : r.u32();
		if (&d == &c.dma[6] && r.chance(80)) {
			d.control = (d.control & ~0xc0u) | (r.chance(50) ? 0x80 : 0);  // packing external_dma_write knows
		}
		d.int_index = 0x20000 + r.below(0x8000);
		d.int_modifier = smallSigned(r, -2, 2);
		d.int_count = r.below(8);
		d.chain_ptr = r.u32() & 0x3ffff;
		d.gen_purpose = r.u32();
		d.ext_index = r.chance(50) ? 0x20000 + r.below(0x8000) : 0x400000 + r.below(0x10000);
		d.ext_modifier = smallSigned(r, -2, 2);
		d.ext_count = r.below(8);
	}

	c.mode1 = r.chance(80) ? r.u32() & 0x7fff8 : r.u32();
	if (r.chance(10)) {
		c.mode1 |= r.below(8);
	}
	c.mode2 = r.u32();
	c.astat = r.chance(50) ? r.u32() : (r.u32() & 0x3fff) | (r.u32() & 0xff000000);
	c.stky = r.u32() & 0x07e003e7;
	if (c.status_stkp == 0) {
		c.stky |= 0x01000000;
	} else if (r.chance(80)) {
		c.stky &= ~0x01000000;
	}
	c.irptl = r.chance(50) ? 0 : r.u32();
	c.imask = r.chance(30) ? 3 : r.u32();
	c.imaskp = r.u32();
	c.ustat1 = randomReg(r);
	c.ustat2 = randomReg(r);
	for (auto& f : c.flag) {
		f = r.below(2);
	}
	c.syscon = r.u32();
	c.sysstat = r.u32();

	c.pc = at - 1;
	c.daddr = at;
	c.faddr = at + 1;
	c.nfaddr = at + 2;
	c.delay_slot1 = r.chance(50) ? 0 : at + smallSigned(r, -2, 4);
	c.delay_slot2 = r.chance(50) ? 0 : at + smallSigned(r, -2, 4);
	if (r.chance(10)) {
		// a delayed branch in flight: the next two are its delay slots
		c.nfaddr = r.chance(80) ? at + smallSigned(r, -4, 12) : pmAddress(r);
		c.delay_slot1 = at - 1;
		c.delay_slot2 = at;
	}
	c.opcode = r.next() & 0xffffffffffffu;

	c.idle = r.chance(4);
	c.irq_pending = r.chance(85) ? 0 : (r.chance(70) ? 1 << r.below(12) : int32_t(r.u32()));
	c.active_irq_num = r.below(12);
	c.interrupt_active = r.below(2);
	c.write_stalled = r.chance(2);

	c.iop_delayed_reg = r.chance(50) ? 0x1c : r.u32();
	c.iop_delayed_data = r.u32();
	c.iop_write_num = r.u32();
	c.iop_data = r.u32();
	c.extdma_shift = uint8_t(r.below(3));

	c.systemreg_latency_reg = -1;
	if (r.chance(15)) {
		c.systemreg_latency_cycles = r.range(1, 2);
		c.systemreg_latency_reg = 0xb;
		c.systemreg_previous_data = c.mode1;
		c.systemreg_latency_data = c.mode1 ^ (r.u32() & 0x7fff8);
	} else {
		c.systemreg_latency_cycles = 0;
		c.systemreg_latency_data = r.u32();
		c.systemreg_previous_data = r.u32();
	}
	c.astat_old = r.chance(50) ? c.astat : r.u32();
	c.astat_old_old = r.chance(50) ? c.astat_old : r.u32();
	c.astat_old_old_old = r.chance(50) ? c.astat_old_old : r.u32();

	if (r.chance(7)) {
		// a DMA running on channel 6 or 7, inside the RAM
		int const ch = 6 + r.below(2);
		auto& op = c.dma_op[ch];
		op.src = r.chance(50) ? 0x20000 + r.below(0x8000) : 0x400000 + r.below(0x1000);
		op.dst = 0x20000 + r.below(0x8000);
		op.src_modifier = r.range(-1, 2);
		op.dst_modifier = r.range(-1, 2);
		op.src_count = r.range(1, 6);
		op.dst_count = r.range(1, 6);
		static const int pmodes[] = {0, 1, 4};  // the ones MAME's dma_run_cycle has
		op.pmode = r.chance(90) ? pmodes[r.below(3)] : r.below(5);
		op.chain_ptr = 0;
		op.chained_direction = 0;
		op.active = true;
		op.chained = false;
		c.dma_status |= 1 << ch;
	}
	for (auto& op : c.dma_op) {
		op.timer = &timer;
	}
	c.delayed_iop_timer = &timer;

	mame->m_dm_short_view.slot = ((c.mode1 & 0x4000) != 0) != r.chance(10) ? 0 : -1;
	mame->device_post_load();
}

// MAME's state, copied to arqMDL's core.
static void copyToArq() {
	auto const& m = *mame->m_core;
	arq::SHARC& a = sharcfuzzArq;
	for (int k = 0; k < 16; k++) {
		a.r[k] = uint32_t(m.r[k].r);
		a.reg_alt[k] = uint32_t(m.reg_alt[k].r);
	}
	a.pc = m.pc;
	a.mrf = m.mrf;
	a.mrb = m.mrb;
	memcpy(a.pcstack, m.pcstack, sizeof a.pcstack);
	memcpy(a.lcstack, m.lcstack, sizeof a.lcstack);
	memcpy(a.lastack, m.lastack, sizeof a.lastack);
	a.lstkp = m.lstkp;
	a.faddr = m.faddr;
	a.daddr = m.daddr;
	a.pcstk = m.pcstk;
	a.pcstkp = m.pcstkp;
	a.laddr.addr = m.laddr.addr;
	a.laddr.code = m.laddr.code;
	a.laddr.loop_type = m.laddr.loop_type;
	a.curlcntr = m.curlcntr;
	a.lcntr = m.lcntr;
	a.iop_write_num = m.iop_write_num;
	a.iop_data = m.iop_data;
	static_assert(sizeof a.dag1 == sizeof m.dag1);
	memcpy(&a.dag1, &m.dag1, sizeof a.dag1);
	memcpy(&a.dag2, &m.dag2, sizeof a.dag2);
	memcpy(&a.dag1_alt, &m.dag1_alt, sizeof a.dag1_alt);
	memcpy(&a.dag2_alt, &m.dag2_alt, sizeof a.dag2_alt);
	static_assert(sizeof a.dma == sizeof m.dma);
	memcpy(a.dma, m.dma, sizeof a.dma);
	a.mode1 = m.mode1;
	a.mode2 = m.mode2;
	a.astat = m.astat;
	a.stky = m.stky;
	a.irptl = m.irptl;
	a.imask = m.imask;
	a.imaskp = m.imaskp;
	a.ustat1 = m.ustat1;
	a.ustat2 = m.ustat2;
	memcpy(a.flag, m.flag, sizeof a.flag);
	a.syscon = m.syscon;
	a.sysstat = m.sysstat;
	for (int k = 0; k < 5; k++) {
		a.status_stack[k].mode1 = m.status_stack[k].mode1;
		a.status_stack[k].astat = m.status_stack[k].astat;
	}
	a.status_stkp = m.status_stkp;
	a.px = m.px;
	a.icount = m.icount;
	a.opcode = m.opcode;
	a.nfaddr = m.nfaddr;
	a.idle = m.idle;
	a.irq_pending = m.irq_pending;
	a.active_irq_num = m.active_irq_num;
	for (int k = 0; k < 12; k++) {
		auto const& s = m.dma_op[k];
		auto& d = a.dma_op[k];
		d.src = s.src;
		d.dst = s.dst;
		d.chain_ptr = s.chain_ptr;
		d.src_modifier = s.src_modifier;
		d.dst_modifier = s.dst_modifier;
		d.src_count = s.src_count;
		d.dst_count = s.dst_count;
		d.pmode = s.pmode;
		d.chained_direction = s.chained_direction;
		d.active = s.active;
		d.chained = s.chained;
	}
	a.dma_status = m.dma_status;
	a.write_stalled = m.write_stalled;
	a.interrupt_active = m.interrupt_active;
	a.iop_delayed_reg = m.iop_delayed_reg;
	a.iop_delayed_data = m.iop_delayed_data;
	a.iop_delay_cycles = 0;
	a.delay_slot1 = m.delay_slot1;
	a.delay_slot2 = m.delay_slot2;
	a.systemreg_latency_cycles = m.systemreg_latency_cycles;
	a.systemreg_latency_reg = m.systemreg_latency_reg;
	a.systemreg_latency_data = m.systemreg_latency_data;
	a.systemreg_previous_data = m.systemreg_previous_data;
	a.astat_old = m.astat_old;
	a.astat_old_old = m.astat_old_old;
	a.astat_old_old_old = m.astat_old_old_old;
	a.extdma_shift = m.extdma_shift;
	a.dm_short_se = mame->m_dm_short_view.slot == 0;
	a.slice_abort = 0;
	a.in_run = 0;
	a.slice_budget = 0;
	a.fatal = 0;
}

/*****************************************************************************/
// Comparing.

static std::string diffs;
static int ndiffs;

static void differ(const char* name, uint64_t m, uint64_t a) {
	char text[160];
	snprintf(text, sizeof text, " %s mame=%" PRIx64 " ours=%" PRIx64, name, m, a);
	if (diffs.size() < 1500) {
		diffs += text;
	}
	ndiffs++;
}

static void cmp(const char* name, uint64_t m, uint64_t a) {
	if (m != a) {
		differ(name, m, a);
	}
}

template <typename... Args>
static void cmpf(uint64_t m, uint64_t a, const char* format, Args... args) {
	if (m != a) {
		char name[64];
		snprintf(name, sizeof name, format, args...);
		differ(name, m, a);
	}
}

static void cmpDag(const char* name, const adsp21062_device::sharc_internal_state::SHARC_DAG& m, const arq::SHARC_DAG& a) {
	for (int k = 0; k < 8; k++) {
		cmpf(m.i[k], a.i[k], "%s.i%d", name, k);
		cmpf(m.m[k], a.m[k], "%s.m%d", name, k);
		cmpf(m.b[k], a.b[k], "%s.b%d", name, k);
		cmpf(m.l[k], a.l[k], "%s.l%d", name, k);
	}
}

static void compareState() {
	auto const& m = *mame->m_core;
	arq::SHARC const& a = sharcfuzzArq;
	for (int k = 0; k < 16; k++) {
		cmpf(uint32_t(m.r[k].r), a.r[k], "r%d", k);
		cmpf(uint32_t(m.reg_alt[k].r), a.reg_alt[k], "r%d'", k);
	}
	cmp("pc", m.pc, a.pc);
	cmp("daddr", m.daddr, a.daddr);
	cmp("faddr", m.faddr, a.faddr);
	cmp("nfaddr", m.nfaddr, a.nfaddr);
	cmp("mrf", m.mrf, a.mrf);
	cmp("mrb", m.mrb, a.mrb);
	for (int k = 0; k < 30; k++) {
		cmpf(m.pcstack[k], a.pcstack[k], "pcstack%d", k);
	}
	for (int k = 0; k < 6; k++) {
		cmpf(m.lcstack[k], a.lcstack[k], "lcstack%d", k);
		cmpf(m.lastack[k], a.lastack[k], "lastack%d", k);
	}
	cmp("lstkp", m.lstkp, a.lstkp);
	cmp("pcstk", m.pcstk, a.pcstk);
	cmp("pcstkp", m.pcstkp, a.pcstkp);
	cmp("laddr.addr", m.laddr.addr, a.laddr.addr);
	cmp("laddr.code", m.laddr.code, a.laddr.code);
	cmp("laddr.type", m.laddr.loop_type, a.laddr.loop_type);
	cmp("curlcntr", m.curlcntr, a.curlcntr);
	cmp("lcntr", m.lcntr, a.lcntr);
	cmp("iop_write_num", m.iop_write_num, a.iop_write_num);
	cmp("iop_data", m.iop_data, a.iop_data);
	cmpDag("dag1", m.dag1, a.dag1);
	cmpDag("dag2", m.dag2, a.dag2);
	cmpDag("dag1'", m.dag1_alt, a.dag1_alt);
	cmpDag("dag2'", m.dag2_alt, a.dag2_alt);
	for (int k = 0; k < 12; k++) {
		auto const& s = m.dma[k];
		auto const& d = a.dma[k];
		cmpf(s.control, d.control, "dma%d.control", k);
		cmpf(s.int_index, d.int_index, "dma%d.int_index", k);
		cmpf(s.int_modifier, d.int_modifier, "dma%d.int_modifier", k);
		cmpf(s.int_count, d.int_count, "dma%d.int_count", k);
		cmpf(s.chain_ptr, d.chain_ptr, "dma%d.chain_ptr", k);
		cmpf(s.gen_purpose, d.gen_purpose, "dma%d.gen_purpose", k);
		cmpf(s.ext_index, d.ext_index, "dma%d.ext_index", k);
		cmpf(s.ext_modifier, d.ext_modifier, "dma%d.ext_modifier", k);
		cmpf(s.ext_count, d.ext_count, "dma%d.ext_count", k);
		auto const& o = m.dma_op[k];
		auto const& p = a.dma_op[k];
		cmpf(o.src, p.src, "dma_op%d.src", k);
		cmpf(o.dst, p.dst, "dma_op%d.dst", k);
		cmpf(o.chain_ptr, p.chain_ptr, "dma_op%d.chain_ptr", k);
		cmpf(uint32_t(o.src_modifier), uint32_t(p.src_modifier), "dma_op%d.src_modifier", k);
		cmpf(uint32_t(o.dst_modifier), uint32_t(p.dst_modifier), "dma_op%d.dst_modifier", k);
		cmpf(uint32_t(o.src_count), uint32_t(p.src_count), "dma_op%d.src_count", k);
		cmpf(uint32_t(o.dst_count), uint32_t(p.dst_count), "dma_op%d.dst_count", k);
		cmpf(uint32_t(o.pmode), uint32_t(p.pmode), "dma_op%d.pmode", k);
		cmpf(uint32_t(o.chained_direction), uint32_t(p.chained_direction), "dma_op%d.chained_direction", k);
		cmpf(o.active, p.active, "dma_op%d.active", k);
		cmpf(o.chained, p.chained, "dma_op%d.chained", k);
	}
	cmp("mode1", m.mode1, a.mode1);
	cmp("mode2", m.mode2, a.mode2);
	cmp("astat", m.astat, a.astat);
	cmp("stky", m.stky, a.stky);
	cmp("irptl", m.irptl, a.irptl);
	cmp("imask", m.imask, a.imask);
	cmp("imaskp", m.imaskp, a.imaskp);
	cmp("ustat1", m.ustat1, a.ustat1);
	cmp("ustat2", m.ustat2, a.ustat2);
	for (int k = 0; k < 4; k++) {
		cmpf(m.flag[k], a.flag[k], "flag%d", k);
	}
	cmp("syscon", m.syscon, a.syscon);
	cmp("sysstat", m.sysstat, a.sysstat);
	for (int k = 0; k < 5; k++) {
		cmpf(m.status_stack[k].mode1, a.status_stack[k].mode1, "status_stack%d.mode1", k);
		cmpf(m.status_stack[k].astat, a.status_stack[k].astat, "status_stack%d.astat", k);
	}
	cmp("status_stkp", uint32_t(m.status_stkp), uint32_t(a.status_stkp));
	cmp("px", m.px, a.px);
	cmp("icount", uint32_t(m.icount), uint32_t(a.icount));
	cmp("opcode", m.opcode, a.opcode);
	cmp("idle", uint32_t(m.idle), uint32_t(a.idle));
	cmp("irq_pending", uint32_t(m.irq_pending), uint32_t(a.irq_pending));
	cmp("active_irq_num", uint32_t(m.active_irq_num), uint32_t(a.active_irq_num));
	cmp("dma_status", m.dma_status, a.dma_status);
	cmp("write_stalled", m.write_stalled, uint32_t(a.write_stalled));
	cmp("interrupt_active", uint32_t(m.interrupt_active), uint32_t(a.interrupt_active));
	cmp("iop_delayed_reg", m.iop_delayed_reg, a.iop_delayed_reg);
	cmp("iop_delayed_data", m.iop_delayed_data, a.iop_delayed_data);
	cmp("delay_slot1", m.delay_slot1, a.delay_slot1);
	cmp("delay_slot2", m.delay_slot2, a.delay_slot2);
	cmp("latency_cycles", uint32_t(m.systemreg_latency_cycles), uint32_t(a.systemreg_latency_cycles));
	cmp("latency_reg", uint32_t(m.systemreg_latency_reg), uint32_t(a.systemreg_latency_reg));
	cmp("latency_data", m.systemreg_latency_data, a.systemreg_latency_data);
	cmp("latency_previous", m.systemreg_previous_data, a.systemreg_previous_data);
	cmp("astat_old", m.astat_old, a.astat_old);
	cmp("astat_old_old", m.astat_old_old, a.astat_old_old);
	cmp("astat_old_old_old", m.astat_old_old_old, a.astat_old_old_old);
	cmp("extdma_shift", m.extdma_shift, a.extdma_shift);
	cmp("short_se", mame->m_dm_short_view.slot == 0, a.dm_short_se);
	cmp("ours_fatal", 0, a.fatal);
	for (uint32_t d : dirty) {
		unsigned const n = d >> 15, w = d & 0x7fff;
		cmpf(mameBlocks[n][w], sharcfuzzArq.blocks[n][w], "ram%u[%04x]", n, w);
	}
	if (sides[0].extWrites != sides[1].extWrites) {
		differ("ext_writes", sides[0].extWrites.size(), sides[1].extWrites.size());
	}
	if (sides[0].flagOuts != sides[1].flagOuts) {
		differ("flag_outs", sides[0].flagOuts.size(), sides[1].flagOuts.size());
	}
}

/*****************************************************************************/
// Running.

struct Group {
	unsigned count = 0;
	std::vector<std::string> examples;
};
static std::map<std::string, Group> groups;
static std::map<std::string, unsigned> skips;
static std::map<std::string, std::string> skipExamples;
static unsigned examplesPerGroup = 2;
static bool verbose, stats;
static uint64_t classRuns[CLASSES + 1];   // instructions run in tests that weren't skipped, per class
static uint8_t computeRuns[0x800];       // the computations among them (opcode bits 12-22)

static void dumpState(const char* title) {
	auto const& m = *mame->m_core;
	printf("%s\n", title);
	for (int k = 0; k < 16; k++) {
		printf(" r%-2d %08x%s", k, uint32_t(m.r[k].r), k % 8 == 7 ? "\n" : "");
	}
	for (int k = 0; k < 16; k++) {
		printf(" r%-2d'%08x%s", k, uint32_t(m.reg_alt[k].r), k % 8 == 7 ? "\n" : "");
	}
	printf(" mode1 %08x mode2 %08x astat %08x stky %08x imask %08x irptl %08x irq_pending %08x\n", m.mode1, m.mode2,
			m.astat, m.stky, m.imask, m.irptl, uint32_t(m.irq_pending));
	printf(" mrf %016" PRIx64 " mrb %016" PRIx64 " px %012" PRIx64 " astat_old %08x %08x %08x\n", m.mrf, m.mrb, m.px,
			m.astat_old, m.astat_old_old, m.astat_old_old_old);
	printf(" pc %06x daddr %06x faddr %06x nfaddr %06x delay %06x %06x idle %d stalled %d\n", m.pc, m.daddr, m.faddr,
			m.nfaddr, m.delay_slot1, m.delay_slot2, m.idle, m.write_stalled);
	printf(" pcstkp %u pcstk %06x lstkp %u laddr %06x/%x/%u curlcntr %08x lcntr %08x status_stkp %d\n", m.pcstkp,
			m.pcstk, m.lstkp, m.laddr.addr, m.laddr.code, m.laddr.loop_type, m.curlcntr, m.lcntr, m.status_stkp);
	printf(" latency %d reg %d data %08x previous %08x short_se %d dma_status %08x interrupt_active %d irq %d\n",
			m.systemreg_latency_cycles, m.systemreg_latency_reg, m.systemreg_latency_data, m.systemreg_previous_data,
			mame->m_dm_short_view.slot == 0, m.dma_status, m.interrupt_active, m.active_irq_num);
	for (int g = 0; g < 2; g++) {
		auto const& dag = g ? m.dag2 : m.dag1;
		for (int k = 0; k < 8; k++) {
			printf(" i%-2d %08x m %08x l %08x b %08x%s", g * 8 + k, dag.i[k], dag.m[k], dag.l[k], dag.b[k],
					k % 2 ? "\n" : "  ");
		}
	}
}

// Runs one test; returns 0 when both agree, 1 when they differ, -1 when it's skipped.
static int runTest(uint64_t seed, uint64_t index, int force) {
	Rng r{seed * 0x100000001b3u ^ (index + 1) * 0x9e3779b97f4a7c15u};
	r.next();
	Test t;
	t.at = r.chance(80) ? 0x20040 + r.below(0x5000 - 0x80) : 0x28040 + r.below(0x5000 - 0x80);
	randomState(r, t);
	uint32_t const mode1 = mame->m_core->mode1;
	for (int k = 0; k < 6; k++) {
		t.code[k] = makeInstruction(r, t.at + k, mode1, k == 0 ? force : -1);
	}
	t.cycles = r.chance(75) ? r.range(1, 10) : r.range(11, 40);
	t.nsteps = 0;
	for (int left = t.cycles; left > 0;) {
		int const step = std::min(left, r.chance(60) ? 1 : r.range(2, 8));
		HostAction& h = t.host[t.nsteps];
		h.kind = r.chance(85) ? 0 : uint8_t(r.range(1, 3));
		h.address = h.kind == 1 ? iopAddress(r) : h.kind == 2 ? r.below(64) : r.below(4);
		h.data = h.kind == 3 ? r.below(2) : r.chance(50) ? r.below(0x10000) : r.next();
		t.steps[t.nsteps++] = uint8_t(step);
		left -= step;
	}

	int result = 0;
	try {
		for (int k = 0; k < 6; k++) {
			mameWq(nullptr, t.at + k, t.code[k], ~uint64_t(0));
		}
	} catch (...) {
	}
	for (uint32_t d : dirty) {
		sharcfuzzArq.blocks[d >> 15][d & 0x7fff] = mameBlocks[d >> 15][d & 0x7fff];
	}
	copyToArq();
	if (verbose) {
		dumpState("state:");
		for (int k = 0; k < 6; k++) {
			printf(" %06x %012" PRIx64 " %s\n", t.at + k, t.code[k], describe(t.code[k]).c_str());
		}
	}

	std::string key, example;
	for (int s = 0; s < t.nsteps && !result; s++) {
		int const n = t.steps[s];
		sides[0] = Side();
		sides[1] = Side();
		const char* thrown = nullptr;
		HostAction const& h = t.host[s];
		try {
			if (h.kind == 1) {
				mame->external_iop_write(h.address, uint32_t(h.data));
			} else if (h.kind == 2) {
				mame->external_dma_write(h.address, h.data);
			} else if (h.kind == 3) {
				mame->execute_set_input(int(h.address), int(h.data));
			}
			mame->m_core->icount = n;
			while (mame->m_core->icount > 0) {
				mame->execute_run();
			}
		} catch (sharcfuzz_throw& e) {
			thrown = e.what;
		} catch (emu_fatalerror& e) {
			thrown = e.what;
		}
		if (thrown) {
			if (verbose) {
				printf("step %d: MAME stops: %s", s, thrown);
			}
			if (!skips[thrown]++) {
				char text[64];
				snprintf(text, sizeof text, " (seed %" PRIu64 " test %" PRIu64 ")", seed, index);
				skipExamples[thrown] = text;
			}
			result = -1;
			break;
		}
		if (h.kind == 1) {
			sharcfuzzArqExternalIopWrite(h.address, uint32_t(h.data));
		} else if (h.kind == 2) {
			sharcfuzzArqExternalDmaWrite(h.address, h.data);
		} else if (h.kind == 3) {
			sharcfuzzArqSetInput(int(h.address), int(h.data));
		}
		sharcfuzzArq.icount = 0;
		sharcfuzzArqRun(n);
		diffs.clear();
		ndiffs = 0;
		compareState();
		if (stats) {
			for (uint32_t pc : sides[0].pcs) {
				uint64_t const opcode = mameRq(nullptr, pc);
				int const k = classOf(opcode);
				classRuns[k < 0 ? CLASSES : k]++;
				if (k >= 0 && (classes[k].fields & F_COMPUTE) && (opcode & 0x7fffff)) {
					computeRuns[(opcode >> 12) & 0x7ff] = 1;
				}
			}
		}
		if (verbose) {
			printf("step %d (%d cycles):", s, n);
			for (uint32_t pc : sides[0].pcs) {
				printf(" %06x %012" PRIx64 " %s;", pc, mameRq(nullptr, pc), describe(mameRq(nullptr, pc)).c_str());
			}
			printf("\n%s%s\n", ndiffs ? " differs:" : " same", diffs.c_str());
			if (!sides[1].log.empty()) {
				printf(" ours logged: %s\n", sides[1].log.c_str());
			}
		}
		if (ndiffs) {
			result = 1;
			uint64_t const opcode = sides[0].pcs.empty() ? 0 : mameRq(nullptr, sides[0].pcs.back());
			key = sides[0].pcs.empty() ? std::string("no instruction (idle, interrupt)") : describe(opcode);
			if (h.kind) {
				static const char* const what[] = {"", "external_iop_write", "external_dma_write", "set_input"};
				key = std::string(what[h.kind]) + ", then " + key;
			}
			if (sides[0].pcs.size() > 1) {
				key += " (after others)";
			}
			char text[2048];
			snprintf(text, sizeof text, "seed %" PRIu64 " test %" PRIu64 " step %d pc %06x op %012" PRIx64 ":%s%s%s",
					seed, index, s, sides[0].pcs.empty() ? 0 : sides[0].pcs.back(), opcode, diffs.c_str(),
					sides[1].log.empty() ? "" : " ours logged: ", sides[1].log.c_str());
			example = text;
		}
	}

	// the whole RAM, then put both back
	if (result == 0 && memcmp(mameBlocks, sharcfuzzArq.blocks, sizeof sharcfuzzArq.blocks)) {
		result = 1;
		key = "ram written elsewhere";
		char text[256];
		snprintf(text, sizeof text, "seed %" PRIu64 " test %" PRIu64 ": the RAM differs where MAME didn't write", seed, index);
		example = text;
		if (verbose) {
			printf("%s\n", text);
		}
	}
	if (result == 1) {
		Group& g = groups[key];
		g.count++;
		if (g.examples.size() < examplesPerGroup) {
			g.examples.push_back(example);
		}
		memcpy(sharcfuzzArq.blocks, pristine, sizeof pristine);
		memcpy(mameBlocks, pristine, sizeof pristine);
	} else {
		for (uint32_t d : dirty) {
			unsigned const n = d >> 15, w = d & 0x7fff;
			mameBlocks[n][w] = pristine[n][w];
			sharcfuzzArq.blocks[n][w] = pristine[n][w];
		}
		// a skipped test's steps before MAME stopped weren't checked for writes elsewhere
		if (result < 0 && memcmp(sharcfuzzArq.blocks, pristine, sizeof pristine)) {
			memcpy(sharcfuzzArq.blocks, pristine, sizeof pristine);
		}
	}
	for (uint32_t d : dirty) {
		dirtyMark[d >> 15][d & 0x7fff] = 0;
	}
	dirty.clear();
	return result;
}

// The RAM every test starts from: random instructions where the program RAM is, random words after.
static void makePristine(uint64_t seed) {
	Rng r{seed ^ 0x5eed5eed5eedu};
	for (uint32_t a = 0x20000; a < 0x25000; a++) {
		mameWq(nullptr, a, makeInstruction(r, a, 0, -1), ~uint64_t(0));
		mameWq(nullptr, a + 0x8000, makeInstruction(r, a + 0x8000, 0, -1), ~uint64_t(0));
	}
	for (int n = 0; n < 2; n++) {
		for (uint32_t w = 0x7800; w < 0x8000; w++) {
			mameBlocks[n][w] = randomReg(r);
		}
	}
	for (uint32_t d : dirty) {
		dirtyMark[d >> 15][d & 0x7fff] = 0;
	}
	dirty.clear();
	memcpy(pristine, mameBlocks, sizeof pristine);
	memcpy(sharcfuzzArq.blocks, pristine, sizeof pristine);
}

static int usage() {
	fprintf(stderr, "usage: sharcfuzz [-class name] [-examples n] [-stats] seed count\n       sharcfuzz -replay seed index\n");
	return 2;
}

int main(int argc, char** argv) {
	int force = -1;
	bool replay = false;
	int arg = 1;
	for (; arg < argc && argv[arg][0] == '-'; arg++) {
		if (!strcmp(argv[arg], "-replay")) {
			replay = true;
		} else if (!strcmp(argv[arg], "-class") && arg + 1 < argc) {
			force = classNamed(argv[++arg]);
			if (force < 0) {
				fprintf(stderr, "sharcfuzz: no class %s\n", argv[arg]);
				return 2;
			}
		} else if (!strcmp(argv[arg], "-stats")) {
			stats = true;
		} else if (!strcmp(argv[arg], "-examples") && arg + 1 < argc) {
			examplesPerGroup = unsigned(atoi(argv[++arg]));
		} else {
			return usage();
		}
	}
	if (argc - arg != 2) {
		return usage();
	}
	uint64_t const seed = strtoull(argv[arg], nullptr, 0);
	uint64_t const count = strtoull(argv[arg + 1], nullptr, 0);

	mameStart();
	probe();
	makePristine(seed);
	printf("sharcfuzz: %zu computations, %zu shifts, %zu uregs read, %zu written\n", validCompute.size(),
			validShift.size(), validGet.size(), validSet.size());

	if (replay) {
		verbose = true;
		int const result = runTest(seed, count, force);
		printf("result: %s\n", result == 0 ? "same" : result > 0 ? "differs" : "skipped");
		return result > 0;
	}

	uint64_t same = 0, differ = 0, skipped = 0;
	for (uint64_t index = 0; index < count; index++) {
		int const result = runTest(seed, index, force);
		if (result == 0) {
			same++;
		} else if (result > 0) {
			differ++;
		} else {
			skipped++;
		}
	}
	printf("seed %" PRIu64 ": %" PRIu64 " tests, %" PRIu64 " the same, %" PRIu64 " different, %" PRIu64 " skipped\n",
			seed, count, same, differ, skipped);
	std::vector<std::pair<unsigned, std::string>> order;
	for (auto const& [key, g] : groups) {
		order.emplace_back(g.count, key);
	}
	std::sort(order.rbegin(), order.rend());
	for (auto const& [n, key] : order) {
		printf("DIFF %7u  %s\n", n, key.c_str());
		for (auto const& e : groups[key].examples) {
			printf("      %s\n", e.c_str());
		}
	}
	if (stats) {
		for (int k = 0; k <= CLASSES; k++) {
			printf("RAN %10" PRIu64 "  %s\n", classRuns[k], k < CLASSES ? classes[k].name : "unimplemented");
		}
		unsigned n = 0;
		for (uint32_t c : validCompute) {
			n += computeRuns[c >> 12];
		}
		printf("RAN %u of %zu computations\n", n, validCompute.size());
	}
	std::vector<std::pair<unsigned, std::string>> skipOrder;
	for (auto const& [why, n] : skips) {
		skipOrder.emplace_back(n, why);
	}
	std::sort(skipOrder.rbegin(), skipOrder.rend());
	for (size_t k = 0; k < skipOrder.size() && k < 12; k++) {
		std::string why = skipOrder[k].second;
		while (!why.empty() && why.back() == '\n') {
			why.pop_back();
		}
		printf("SKIP %7u  %s%s\n", skipOrder[k].first, why.c_str(), skipExamples[skipOrder[k].second].c_str());
	}
	return differ != 0;
}
