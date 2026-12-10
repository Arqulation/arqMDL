/* Copyright (c) 2026 Magnominus
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The MB86235 (src/cpu/mb86235) checked against MAME 0.289's own interpreter, in lockstep, on random
// code. A test program only: nothing here is in the core.
//
//   mb86235fuzz [-type n] [-examples n] [-stats] seed count
//   mb86235fuzz -replay seed index
//
// MAME's side is MAME's source, compiled here as it is: mb86235.h, mb86235ops.cpp and, from
// mb86235.cpp, execute_run and device_reset (tools/mb86235fuzz/extract.awk copies them out), against
// tools/mb86235fuzz/emu.h, machine/gen_fifo.h and corefloat.h, stand-ins for the little of MAME they
// use. arqMDL's side (tools/mb86235fuzz-arq.c) is src/cpu/mb86235/mb86235.inc built as the machine
// builds it. Each side has its own copy of everything the core touches outside itself, kept by the
// fuzzer alike: the program RAM (shared, read only), the internal A and B RAMs, an external bus that
// reads a word made from the address and records writes, and the FIFO in and out, kept as MAME's
// gen_fifo.cpp keeps them (8 entries, as on Model 2C; values pushed into a full FIFO wait in an
// overflow queue; a pop of an empty FIFO returns 0 and stalls the core, as Model 2C's
// on_fifo_empty_pre_sync does).
//
// Each test (made from seed and its index, so that -replay makes it again):
//   - a random state for MAME's core: registers (integers, floats of every kind, NaNs quiet and
//     signalling, infinities, denormals, values at the conversions' limits), address registers in and
//     out of the internal RAM, PR and its pointers, the PC stack, ST (repeating, looping), MOD, EB and
//     EO, a delay slot, a stall left over (has_stalled and its PC), random RAMs; the FIFO in empty, full
//     or partly filled, the FIFO out empty, full or overflowing; the same copied to arqMDL's core;
//   - random instructions at the PC (and the delay slot's and the stall's targets) over every type
//     (the transfers with their ALU and multiplier, the control ops, the immediate transfer), weighted
//     to valid fields and to FI and FO, in a program RAM of random instructions;
//   - 1 to 12 steps of 1 to 6 cycles, the whole state compared after each: every register, the stall
//     state, icount, both RAMs, both FIFOs, and the traffic in order (fetch addresses, external reads
//     and writes, FIFO queries, pops, pushes, clears and stalls).
// A test where MAME throws (fatalerror) is skipped. A difference is reported under the instruction that
// made it (its type, ALU op, multiplier op or control op); -replay prints that test's state and steps.
// -type n gives the test's first instruction that type (0-7, as bits 61-63); -stats counts what ran.
//
// Built by the CMake target mb86235fuzz (cmake -DARQMDL_MB86235FUZZ=<MAME 0.289's
// src/devices/cpu/mb86235>), or by hand from the repository's top, with MAME's directory in M:
//
//   awk -v names="$(cat tools/mb86235fuzz/functions)" -f tools/mb86235fuzz/extract.awk $M/mb86235.cpp
//       > mb86235fuzz-mame.ipp
//   cc -O3 -std=c11 -ffp-contract=off -Isrc/cpu/mb86235 -c tools/mb86235fuzz-arq.c -o mb86235fuzz-arq.o
//   c++ -O3 -std=c++20 -ffp-contract=off -fno-strict-aliasing -Itools/mb86235fuzz -I$M -I.
//       tools/mb86235fuzz.cpp mb86235fuzz-arq.o -o mb86235fuzz -lm

#include "emu.h"

#define private public
#define protected public
#include "mb86235.h"
#undef private
#undef protected

#include <algorithm>
#include <cinttypes>
#include <cstdarg>
#include <deque>
#include <map>

class mb86235_device::frontend {};

#define ENABLE_DRC 0
#include "mb86235fuzz-mame.ipp"

#include "mb86235ops.cpp"

namespace arq {
#include "../src/cpu/mb86235/mb86235.h"
}

extern "C" {
extern arq::MB86235 mb86235fuzzArq;
void mb86235fuzzArqRun(int cycles);
void mb86235fuzzArqStall(void);
uint64_t mb86235fuzzProgram(int side, uint32_t address);
uint32_t mb86235fuzzExtRead(int side, uint32_t address);
void mb86235fuzzExtWrite(int side, uint32_t address, uint32_t data);
int mb86235fuzzFifoEmpty(int side, int which);
int mb86235fuzzFifoFull(int side, int which);
uint32_t mb86235fuzzFifoPop(int side);
void mb86235fuzzFifoPush(int side, uint32_t value);
void mb86235fuzzFifoClear(int side, int which);
void mb86235fuzzHook(int side, uint32_t pc);
void mb86235fuzzArqLog(const char* format, ...);
}

/*****************************************************************************/
// MAME's device: what mb86235.cpp's constructor and device_start set for the interpreter, the rest stubs.

mb86235_device::mb86235_device(const machine_config& mconfig, const char* tag, device_t* owner, uint32_t clock)
		: m_core(nullptr) {
	(void) mconfig;
	(void) tag;
	(void) owner;
	(void) clock;
}

mb86235_device::~mb86235_device() {}

void mb86235_device::device_start() {}
mb86235_device::space_config_vector mb86235_device::memory_space_config() const {
	return {};
}
void mb86235_device::state_string_export(const device_state_entry& entry, std::string& str) const {
	(void) entry;
	(void) str;
}
std::unique_ptr<util::disasm_interface> mb86235_device::create_disassembler() {
	return nullptr;
}

/*****************************************************************************/
// The world around the core, one per side (0 MAME, 1 arqMDL).

enum { FIFO_SIZE = 8 };

enum EventKind : uint8_t {
	E_FETCH, E_EXTR, E_EXTW, E_EMPTYQ, E_FULLQ, E_POP, E_POPEMPTY, E_PUSH, E_CLEAR, E_STALL,
};
static const char* const eventNames[] = {"fetch", "extr", "extw", "empty?", "full?", "pop", "pop-empty", "push", "clear", "stall"};

struct Event {
	uint8_t kind;
	uint32_t a, v;
	bool operator==(const Event& o) const { return kind == o.kind && a == o.a && v == o.v; }
};

struct Fifo {
	std::deque<uint32_t> values, extra;
	bool operator==(const Fifo& o) const { return values == o.values && extra == o.extra; }
};

struct Side {
	Fifo fifo[2];
	std::vector<Event> log;
	std::string arqLog;
};

static Side sides[2];
static mb86235_device* mame;
static generic_fifo_u32_device mameFifoIn(0), mameFifoOut(1);
static uint64_t program[0x1000];
static uint64_t pristine[0x1000];
static uint32_t mameRam[2][0x400];
static bool verbose;
static bool stats;
static unsigned examplesPerGroup = 2;

struct Rng {
	uint64_t s;
	uint64_t next() {
		s += 0x9e3779b97f4a7c15u;
		uint64_t z = s;
		z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9u;
		z = (z ^ (z >> 27)) * 0x94d049bb133111ebu;
		return z ^ (z >> 31);
	}
	uint32_t below(uint32_t n) { return uint32_t(next() % n); }
	bool chance(unsigned pct) { return below(100) < pct; }
	int range(int lo, int hi) { return lo + int(below(uint32_t(hi - lo + 1))); }
};

static uint32_t f2bits(float f) {
	uint32_t v;
	memcpy(&v, &f, 4);
	return v;
}

// A register's worth: integers small and large, and floats of every kind.
static uint32_t randomWord(Rng& r) {
	uint32_t const sign = r.chance(50) ? 0x80000000u : 0;
	switch (r.below(18)) {
	case 0:
		return sign;
	case 1:
		return r.below(16);
	case 2:
		return uint32_t(-int32_t(r.below(16)));
	case 3:
		return sign | f2bits(float(r.range(1, 300)));
	case 4:
	case 5:
		return sign | (uint32_t(r.range(100, 154)) << 23) | (r.below(0x800000));
	case 6:
		return sign | r.below(0x800000);  // denormal
	case 7:
		return sign | 0x7f800000u;  // infinity
	case 8:
		return sign | 0x7fc00000u | r.below(0x400000);  // quiet NaN
	case 9:
		return sign | 0x7f800000u | (r.below(0x3fffff) + 1);  // signalling NaN
	case 10: {
		static const float limits[] = {2147483648.0f, 2147483520.0f, 4294967296.0f, 4294967040.0f,
		                               9223372036854775808.0f, 9223371487098961920.0f, 255.0f, 255.5f,
		                               256.0f, 0.5f, 0.99999994f, 1.0f, 1.5f, 3.0f, 5.0f, 2.0f};
		return sign | f2bits(limits[r.below(16)]);
	}
	case 11: {
		static const uint32_t words[] = {0x7fffffffu, 0xffffffffu, 0x80000000u, 0x7f7fffffu, 0x00800000u,
		                                 0x00ffffffu, 0x000000ffu, 0x00000100u, 0x3f800000u, 0x80000001u};
		return words[r.below(10)];
	}
	case 12:
		return sign | (uint32_t(r.range(0, 30)) << 23) | r.below(0x800000);  // tiny
	case 13:
		return sign | (uint32_t(r.range(220, 254)) << 23) | r.below(0x800000);  // huge
	default:
		return uint32_t(r.next());
	}
}

static uint32_t extWord(uint32_t address) {
	Rng r{address * 0x2545f4914f6cdd1du + 0x1234567u};
	return randomWord(r);
}

static void record(int side, uint8_t kind, uint32_t a, uint32_t v) {
	sides[side].log.push_back(Event{kind, a, v});
}

static bool fifoEmpty(int side, int which) {
	bool const e = sides[side].fifo[which].values.empty();
	record(side, E_EMPTYQ, uint32_t(which), e);
	return e;
}

static bool fifoFull(int side, int which) {
	bool const f = sides[side].fifo[which].values.size() >= FIFO_SIZE;
	record(side, E_FULLQ, uint32_t(which), f);
	return f;
}

// gen_fifo.cpp's pop (the FIFO in, read by the core).
static uint32_t fifoPop(int side) {
	Fifo& f = sides[side].fifo[0];
	if (f.values.empty()) {
		record(side, E_POPEMPTY, 0, 0);
		record(side, E_STALL, 0, 0);
		if (side == 0) {
			mame->stall();
		} else {
			mb86235fuzzArqStall();
		}
		return 0;
	}
	uint32_t const v = f.values.front();
	f.values.pop_front();
	if (!f.extra.empty()) {
		f.values.push_back(f.extra.front());
		f.extra.pop_front();
	}
	record(side, E_POP, 0, v);
	return v;
}

// gen_fifo.cpp's push (the FIFO out, written by the core).
static void fifoPush(int side, uint32_t v) {
	Fifo& f = sides[side].fifo[1];
	if (!f.extra.empty() || f.values.size() >= FIFO_SIZE) {
		f.extra.push_back(v);
	} else {
		f.values.push_back(v);
	}
	record(side, E_PUSH, 1, v);
}

static void fifoClear(int side, int which) {
	sides[side].fifo[which].values.clear();
	sides[side].fifo[which].extra.clear();
	record(side, E_CLEAR, uint32_t(which), 0);
}

static uint32_t extRead(int side, uint32_t address) {
	record(side, E_EXTR, address, 0);
	return extWord(address);
}

static void extWrite(int side, uint32_t address, uint32_t data) {
	record(side, E_EXTW, address, data);
}

// MAME's side (the shims call these).
uint64_t mb86235fuzz_read(int bus, offs_t a) {
	switch (bus) {
	case 0:
		return program[a];
	case 1:
		return mameRam[0][a];
	case 2:
		return mameRam[1][a];
	default:
		return extRead(0, a);
	}
}

void mb86235fuzz_write(int bus, offs_t a, uint64_t d) {
	switch (bus) {
	case 0:
		break;
	case 1:
		mameRam[0][a] = uint32_t(d);
		break;
	case 2:
		mameRam[1][a] = uint32_t(d);
		break;
	default:
		extWrite(0, a, uint32_t(d));
		break;
	}
}

bool mb86235fuzz_fifo_empty(int which) {
	return fifoEmpty(0, which);
}
bool mb86235fuzz_fifo_full(int which) {
	return fifoFull(0, which);
}
uint32_t mb86235fuzz_fifo_pop(int which) {
	(void) which;
	return fifoPop(0);
}
void mb86235fuzz_fifo_push(int which, uint32_t value) {
	(void) which;
	fifoPush(0, value);
}
void mb86235fuzz_fifo_clear(int which) {
	fifoClear(0, which);
}
void mb86235fuzz_instruction_hook(offs_t pc) {
	record(0, E_FETCH, pc, 0);
}

// arqMDL's side.
uint64_t mb86235fuzzProgram(int side, uint32_t address) {
	(void) side;
	return program[address & 0xfff];
}
uint32_t mb86235fuzzExtRead(int side, uint32_t address) {
	return extRead(side, address);
}
void mb86235fuzzExtWrite(int side, uint32_t address, uint32_t data) {
	extWrite(side, address, data);
}
int mb86235fuzzFifoEmpty(int side, int which) {
	return fifoEmpty(side, which);
}
int mb86235fuzzFifoFull(int side, int which) {
	return fifoFull(side, which);
}
uint32_t mb86235fuzzFifoPop(int side) {
	return fifoPop(side);
}
void mb86235fuzzFifoPush(int side, uint32_t value) {
	fifoPush(side, value);
}
void mb86235fuzzFifoClear(int side, int which) {
	fifoClear(side, which);
}
void mb86235fuzzHook(int side, uint32_t pc) {
	record(side, E_FETCH, pc, 0);
}
void mb86235fuzzArqLog(const char* format, ...) {
	char text[256];
	va_list args;
	va_start(args, format);
	vsnprintf(text, sizeof text, format, args);
	va_end(args);
	sides[1].arqLog += text;
}

/*****************************************************************************/
// Instructions.

static const char* const aluNames[32] = {
	"FADD", "FADDZ", "FSUB", "FSUBZ", "FCMP", "FABS", "FABC", "NOP", "FEA", "FES", "FRCP", "FRSQ", "FLOG", "CIF", "CFI", "CFIB",
	"ADD", "ADDZ", "SUB", "SUBZ", "CMP", "ABS", "ATR", "ATRZ", "AND", "OR", "XOR", "NOT", "LSR", "LSL", "ASR", "ASL"};
static const char* const copNames[32] = {
	"NOP", "REP", "SETL", "CLRF", "PUSH", "POP", "cop06", "cop07", "SETM", "SETMCBSA", "SETMCBSB", "SETMRF", "SETMRDY", "SETMWAIT", "cop0e", "cop0f",
	"DBcc", "DBNcc", "DJMP", "DBLP", "DBBC", "DBBS", "cop16", "cop17", "DCcc", "DCNcc", "DCALL", "DRET", "cop1c", "cop1d", "cop1e", "cop1f"};

static uint64_t setf(uint64_t op, int lo, int width, uint64_t v) {
	uint64_t const m = ((uint64_t(1) << width) - 1) << lo;
	return (op & ~m) | ((v << lo) & m);
}

template <typename T>
static T pick(Rng& r, const std::vector<T>& list) {
	return list[r.below(uint32_t(list.size()))];
}

static std::vector<uint8_t> getRegs, setRegs, eaModes, srcFloat, srcInt;

static void makeLists() {
	for (uint8_t k = 0; k < 0x30; k++) {
		getRegs.push_back(k);
		setRegs.push_back(k);
	}
	for (uint8_t k : {0x30, 0x34, 0x35, 0x36, 0x37}) {
		getRegs.push_back(k);
	}
	for (uint8_t k : {0x30, 0x34, 0x35}) {
		setRegs.push_back(k);
	}
	for (uint8_t k = 0; k < 16; k++) {
		if (k != 0xc) {
			eaModes.push_back(k);
		}
	}
	for (uint8_t k = 0; k < 0x14; k++) {
		srcFloat.push_back(k);
		srcInt.push_back(k);
	}
	for (uint8_t k = 0x18; k < 0x20; k++) {
		srcFloat.push_back(k);
		if (k < 0x1b) {
			srcInt.push_back(k);
		}
	}
}

// A transfer register to read: FI often, else a valid one (now and then any).
static uint32_t pickGet(Rng& r) {
	if (r.chance(15)) {
		return 0x31;
	}
	return r.below(1000) < 995 ? pick(r, getRegs) : r.below(0x40);
}

// One to write: FO often, PRP and PWP now and then (they stop MAME on values past 23).
static uint32_t pickSet(Rng& r) {
	if (r.chance(10)) {
		return 0x32 + r.below(2);
	}
	if (r.below(1000) < 15) {
		return 0x36 + r.below(2);
	}
	return r.below(1000) < 995 ? pick(r, setRegs) : r.below(0x40);
}

static uint32_t eaMode(Rng& r) {
	return r.below(1000) < 995 ? pick(r, eaModes) : 0xc;
}

static bool secondSrc(uint32_t aop) {
	return !((aop & 0x1c) == 0x1c || (aop & 0x1e) == 0x16 || (aop & 0x0f) == 0x05 || (aop & 0x18) == 0x08);
}

static uint32_t aluSrc2(Rng& r, uint32_t aop) {
	if (!secondSrc(aop)) {
		return r.below(32);
	}
	if (r.below(1000) < 5) {
		return r.below(32);
	}
	return (aop & 0x10) ? pick(r, srcInt) : pick(r, srcFloat);
}

static uint32_t mulSrc2(Rng& r, bool isf) {
	if (r.below(1000) < 5) {
		return r.below(32);
	}
	return isf ? pick(r, srcFloat) : pick(r, srcInt);
}

static uint64_t makeAlu1(Rng& r, uint64_t op) {
	bool const alu = r.chance(65);
	op = setf(op, 41, 1, alu);
	uint32_t aop = r.below(32);
	if (!alu && r.chance(40)) {
		aop = 0;  // MUL rather than FMUL
	}
	op = setf(op, 56, 5, aop);
	op = setf(op, 52, 4, r.below(16));
	op = setf(op, 47, 5, alu ? aluSrc2(r, aop) : mulSrc2(r, aop != 0));
	op = setf(op, 42, 5, r.below(32));
	return op;
}

static uint64_t makeAlu2(Rng& r, uint64_t op) {
	uint32_t const aop = r.below(32);
	op = setf(op, 56, 5, aop);
	op = setf(op, 52, 4, r.below(16));
	op = setf(op, 47, 5, aluSrc2(r, aop));
	op = setf(op, 42, 5, r.below(32));
	bool const mop = r.chance(60);
	op = setf(op, 41, 1, mop);
	op = setf(op, 37, 4, r.below(16));
	op = setf(op, 32, 5, mulSrc2(r, mop));
	op = setf(op, 27, 5, r.below(32));
	return op;
}

// An address field of a transfer (7 bits: 0x40 and up an address, below a register) to read or write.
static uint32_t transferField(Rng& r, bool write, bool allowImm) {
	if (r.chance(45)) {
		uint32_t f = 0x40 | r.below(0x40);
		if (!allowImm && f == 0x58 && r.chance(98)) {
			f = 0x59;
		}
		return f;
	}
	return write ? pickSet(r) : pickGet(r);
}

static const int typeWeights[8] = {150, 200, 100, 3, 150, 200, 100, 97};

static uint64_t makeInstruction(Rng& r, int force) {
	int type = force;
	if (type < 0) {
		int n = int(r.below(1000));
		for (type = 0; type < 7 && n >= typeWeights[type]; type++) {
			n -= typeWeights[type];
		}
	}
	uint64_t op = r.next();
	if (r.below(1000) < 5) {
		return setf(op, 61, 3, uint64_t(type));  // fields left random
	}
	op = setf(op, 61, 3, uint64_t(type));
	switch (type) {
	case 0:  // double transfer 1, ALU and multiplier
		op = makeAlu2(r, op);
		op = setf(op, 25, 2, r.below(1000) < 995 ? r.below(3) : 3);
		op = setf(op, 0, 4, eaMode(r));
		break;
	case 1:  // transfer 1, ALU and multiplier
		op = makeAlu2(r, op);
		if (r.chance(50)) {
			op = setf(op, 26, 1, 1);
			bool const toInt = r.chance(50);
			op = setf(op, 25, 1, toInt);
			op = setf(op, 12, 7, transferField(r, toInt, false));
		} else {
			op = setf(op, 26, 1, 0);
			op = setf(op, 19, 7, transferField(r, false, true));
			op = setf(op, 12, 7, transferField(r, true, false));
		}
		op = setf(op, 0, 4, eaMode(r));
		if (r.chance(50)) {
			op = setf(op, 7, 5, r.below(4));
		}
		break;
	case 2:  // control, ALU and multiplier
	case 6:  // control, ALU or multiplier
	{
		op = type == 2 ? makeAlu2(r, op) : makeAlu1(r, op);
		static const uint8_t cops[] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d,
		                               0x10, 0x10, 0x11, 0x11, 0x12, 0x13, 0x13, 0x14, 0x15, 0x18, 0x19, 0x1a, 0x1b};
		uint32_t const cop = r.below(1000) < 995 ? cops[r.below(sizeof cops)] : r.below(32);
		op = setf(op, 22, 5, cop);
		switch (cop) {
		case 0x10:
		case 0x11:
		case 0x18:
		case 0x19:
			op = setf(op, 16, 6, r.chance(80) ? r.below(19) : r.chance(98) ? 20 + r.below(5) : r.below(64));
			break;
		case 0x01:
		case 0x02:
			if (r.chance(30)) {
				op = setf(op, 16, 6, 0x3f);
			} else {
				op = setf(op, 16, 6, r.below(0x3f));
				if (r.chance(70)) {
					op = setf(op, 0, 16, r.below(6));
				}
			}
			break;
		case 0x04:
			op = setf(op, 6, 6, pickGet(r));
			break;
		case 0x05:
			op = setf(op, 6, 6, pickSet(r));
			break;
		}
		if ((cop & 0x10) && r.chance(50)) {
			op = setf(op, 12, 1, 1);
		}
		break;
	}
	case 4:  // double transfer 2, ALU or multiplier
	{
		op = makeAlu1(r, op);
		uint32_t const sda = r.below(1000) < 995 ? r.below(3) : 3;
		uint32_t const sdb = r.below(1000) < 995 ? r.below(3) : 3;
		op = setf(op, 38, 2, sda);
		op = setf(op, 18, 2, sdb);
		op = setf(op, 20, 4, eaMode(r));
		op = setf(op, 0, 4, eaMode(r));
		if (sdb != 2) {
			uint32_t bs = pickGet(r);
			for (int k = 0; k < 8 && bs < 0x20; k++) {
				bs = pickGet(r);
			}
			op = setf(op, 13, 5, bs < 0x20 ? 0x10 : bs & 0x1f);
		}
		if (sdb != 1) {
			uint32_t bd = pickSet(r);
			for (int k = 0; k < 8 && bd < 0x20; k++) {
				bd = pickSet(r);
			}
			op = setf(op, 8, 5, bd < 0x20 ? 0x10 : bd & 0x1f);
		}
		break;
	}
	case 5:  // transfer 2, ALU or multiplier
		op = makeAlu1(r, op);
		if (r.chance(50)) {
			op = setf(op, 38, 1, 1);
			bool const toInt = r.chance(50);
			op = setf(op, 37, 1, toInt);
			op = setf(op, 24, 7, transferField(r, toInt, !toInt));
		} else {
			op = setf(op, 38, 1, 0);
			op = setf(op, 31, 7, transferField(r, false, true));
			op = setf(op, 24, 7, transferField(r, true, false));
		}
		op = setf(op, 0, 4, eaMode(r));
		if (r.chance(50)) {
			op = setf(op, 7, 14, r.below(4));
		}
		break;
	case 7:  // immediate transfer
		op = setf(op, 19, 7, transferField(r, true, false));
		op = setf(op, 0, 4, eaMode(r));
		if (r.chance(40)) {
			op = setf(op, 27, 32, r.below(24));
		} else if (r.chance(50)) {
			op = setf(op, 27, 32, randomWord(r));
		}
		break;
	}
	return op;
}

static std::string describe(uint64_t op) {
	int const type = int(op >> 61);
	std::string s;
	char text[64];
	auto alu1 = [&]() {
		if ((op >> 41) & 1) {
			s += std::string(" ") + aluNames[(op >> 56) & 0x1f];
		} else {
			s += ((op >> 56) & 0x1f) ? " FMUL" : " MUL";
		}
	};
	auto alu2 = [&]() {
		s += std::string(" ") + aluNames[(op >> 56) & 0x1f];
		s += ((op >> 41) & 1) ? "+FMUL" : "+MUL";
	};
	switch (type) {
	case 0:
		snprintf(text, sizeof text, "xfer2_1 sd%d", int((op >> 25) & 3));
		s = text;
		alu2();
		break;
	case 1:
		s = ((op >> 26) & 1) ? (((op >> 25) & 1) ? "xfer1_1 ext>int" : "xfer1_1 int>ext") : "xfer1_1";
		alu2();
		break;
	case 2:
	case 6:
		s = std::string("control ") + copNames[(op >> 22) & 0x1f];
		if (type == 2) {
			alu2();
		} else {
			alu1();
		}
		break;
	case 4:
		snprintf(text, sizeof text, "xfer2_2 sda%d sdb%d", int((op >> 38) & 3), int((op >> 18) & 3));
		s = text;
		alu1();
		break;
	case 5:
		s = ((op >> 38) & 1) ? (((op >> 37) & 1) ? "xfer1_2 ext>int" : "xfer1_2 int>ext") : "xfer1_2";
		alu1();
		break;
	case 7:
		s = "xfer1_3";
		break;
	default:
		s = "type3";
		break;
	}
	return s;
}

/*****************************************************************************/
// Tests.

static void randomState(Rng& r) {
	mb86235_device::mb86235_internal_state& c = *mame->m_core;
	memset(&c, 0, sizeof c);
	c.pc = r.chance(90) ? r.below(0x1000) : 0xff8 + r.below(16);
	c.ppc = r.below(0x1000);
	c.delay_slot = r.chance(15);
	c.delay_pc = r.below(0x1000);
	for (int k = 0; k < 8; k++) {
		c.aa[k] = randomWord(r);
		c.ab[k] = randomWord(r);
		c.ma[k] = randomWord(r);
		c.mb[k] = randomWord(r);
		c.ar[k] = r.chance(50) ? r.below(0x400) : r.chance(50) ? r.below(0x4000) : 0x3ff0 + r.below(16);
	}
	c.sp = r.chance(85) ? r.below(0x400) : uint32_t(r.next());
	c.eb = r.chance(50) ? (r.below(0x400) << 14) : r.chance(50) ? r.below(0x1000000) : uint32_t(r.next());
	c.eo = r.chance(50) ? r.below(0x100) : uint32_t(r.next());
	c.rpc = r.chance(60) ? r.below(5) : uint32_t(r.next());
	c.lpc = r.chance(60) ? r.below(5) : uint32_t(r.next());
	c.prp = r.below(24);
	c.pwp = r.below(24);
	for (uint32_t& p : c.pr) {
		p = randomWord(r);
	}
	c.mod = r.chance(80) ? r.below(0x10000) : uint32_t(r.next());
	c.st = uint32_t(r.next()) & ~uint32_t(RP);
	if (r.chance(15)) {
		c.st |= RP;
	}
	c.pcp = r.below(4);
	for (uint32_t& p : c.pcs) {
		p = r.chance(80) ? r.below(0x1000) : uint32_t(r.next());
	}
	c.pdr = randomWord(r);
	c.ddr = randomWord(r);
	c.cur_fifo_state.has_stalled = r.chance(10);
	c.cur_fifo_state.pc = r.chance(90) ? r.below(0x1000) : uint32_t(r.next());

	for (auto& ram : mameRam) {
		for (uint32_t& w : ram) {
			w = r.chance(80) ? randomWord(r) : r.below(0x1000);
		}
	}

	Fifo& in = sides[0].fifo[0];
	Fifo& out = sides[0].fifo[1];
	in = Fifo();
	out = Fifo();
	unsigned n = r.chance(35) ? 0 : r.chance(25) ? FIFO_SIZE : r.range(1, FIFO_SIZE - 1);
	for (unsigned k = 0; k < n; k++) {
		in.values.push_back(randomWord(r));
	}
	n = r.chance(30) ? 0 : r.chance(40) ? FIFO_SIZE : r.range(1, FIFO_SIZE - 1);
	for (unsigned k = 0; k < n; k++) {
		out.values.push_back(randomWord(r));
	}
	if (n == FIFO_SIZE && r.chance(25)) {
		out.extra.push_back(randomWord(r));
	}
	sides[1].fifo[0] = in;
	sides[1].fifo[1] = out;
}

static void copyToArq() {
	mb86235_device::mb86235_internal_state const& c = *mame->m_core;
	arq::MB86235& a = mb86235fuzzArq;
	memset(&a, 0, sizeof a);
	a.pc = c.pc;
	a.delay_pc = c.delay_pc;
	a.ppc = c.ppc;
	for (int k = 0; k < 8; k++) {
		a.aa[k] = c.aa[k];
		a.ab[k] = c.ab[k];
		a.ma[k] = c.ma[k];
		a.mb[k] = c.mb[k];
		a.ar[k] = c.ar[k];
	}
	a.sp = c.sp;
	a.eb = c.eb;
	a.eo = c.eo;
	a.rpc = c.rpc;
	a.lpc = c.lpc;
	a.prp = c.prp;
	a.pwp = c.pwp;
	memcpy(a.pr, c.pr, sizeof a.pr);
	a.mod = c.mod;
	a.st = c.st;
	a.icount = c.icount;
	a.pcp = c.pcp;
	memcpy(a.pcs, c.pcs, sizeof a.pcs);
	a.pdr = c.pdr;
	a.ddr = c.ddr;
	a.delay_slot = c.delay_slot;
	a.has_stalled = c.cur_fifo_state.has_stalled;
	a.fifo_pc = c.cur_fifo_state.pc;
	memcpy(a.ram_a, mameRam[0], sizeof a.ram_a);
	memcpy(a.ram_b, mameRam[1], sizeof a.ram_b);
}

static std::string diffs;
static int ndiffs;

static void cmp(const char* name, uint64_t m, uint64_t a) {
	if (m != a) {
		ndiffs++;
		if (ndiffs <= 6) {
			char text[128];
			snprintf(text, sizeof text, " %s %" PRIx64 "/%" PRIx64, name, m, a);
			diffs += text;
		}
	}
}

static void compareState() {
	mb86235_device::mb86235_internal_state const& c = *mame->m_core;
	arq::MB86235 const& a = mb86235fuzzArq;
	char name[32];
	cmp("pc", c.pc, a.pc);
	cmp("delay_pc", c.delay_pc, a.delay_pc);
	cmp("ppc", c.ppc, a.ppc);
	for (int k = 0; k < 8; k++) {
		snprintf(name, sizeof name, "aa%d", k);
		cmp(name, c.aa[k], a.aa[k]);
		snprintf(name, sizeof name, "ab%d", k);
		cmp(name, c.ab[k], a.ab[k]);
		snprintf(name, sizeof name, "ma%d", k);
		cmp(name, c.ma[k], a.ma[k]);
		snprintf(name, sizeof name, "mb%d", k);
		cmp(name, c.mb[k], a.mb[k]);
		snprintf(name, sizeof name, "ar%d", k);
		cmp(name, c.ar[k], a.ar[k]);
	}
	cmp("sp", c.sp, a.sp);
	cmp("eb", c.eb, a.eb);
	cmp("eo", c.eo, a.eo);
	cmp("rpc", c.rpc, a.rpc);
	cmp("lpc", c.lpc, a.lpc);
	cmp("prp", c.prp, a.prp);
	cmp("pwp", c.pwp, a.pwp);
	for (int k = 0; k < 24; k++) {
		snprintf(name, sizeof name, "pr%d", k);
		cmp(name, c.pr[k], a.pr[k]);
	}
	cmp("mod", c.mod, a.mod);
	cmp("st", c.st, a.st);
	cmp("icount", uint32_t(c.icount), uint32_t(a.icount));
	cmp("pcp", c.pcp, a.pcp);
	for (int k = 0; k < 4; k++) {
		snprintf(name, sizeof name, "pcs%d", k);
		cmp(name, c.pcs[k], a.pcs[k]);
	}
	cmp("pdr", c.pdr, a.pdr);
	cmp("ddr", c.ddr, a.ddr);
	cmp("delay_slot", c.delay_slot, a.delay_slot);
	cmp("has_stalled", c.cur_fifo_state.has_stalled, a.has_stalled);
	cmp("fifo_pc", c.cur_fifo_state.pc, a.fifo_pc);
	cmp("fatal", 0, a.fatal);
	for (int k = 0; k < 0x400; k++) {
		if (mameRam[0][k] != a.ram_a[k]) {
			snprintf(name, sizeof name, "ram_a[%03x]", k);
			cmp(name, mameRam[0][k], a.ram_a[k]);
		}
		if (mameRam[1][k] != a.ram_b[k]) {
			snprintf(name, sizeof name, "ram_b[%03x]", k);
			cmp(name, mameRam[1][k], a.ram_b[k]);
		}
	}
	for (int k = 0; k < 2; k++) {
		if (!(sides[0].fifo[k] == sides[1].fifo[k])) {
			cmp(k ? "fifo out" : "fifo in", sides[0].fifo[k].values.size() * 100 + sides[0].fifo[k].extra.size(),
					sides[1].fifo[k].values.size() * 100 + sides[1].fifo[k].extra.size() + (1u << 31));
		}
	}
	std::vector<Event> const& lm = sides[0].log;
	std::vector<Event> const& la = sides[1].log;
	if (lm != la) {
		size_t k = 0;
		while (k < lm.size() && k < la.size() && lm[k] == la[k]) {
			k++;
		}
		char text[160];
		auto show = [](const std::vector<Event>& l, size_t k) {
			char t[64];
			if (k >= l.size()) {
				return std::string("(none)");
			}
			snprintf(t, sizeof t, "%s %x %x", eventNames[l[k].kind], l[k].a, l[k].v);
			return std::string(t);
		};
		snprintf(text, sizeof text, " traffic[%zu] %s/%s", k, show(lm, k).c_str(), show(la, k).c_str());
		ndiffs++;
		if (ndiffs <= 6) {
			diffs += text;
		}
	}
}

static void dumpState(const char* title) {
	mb86235_device::mb86235_internal_state const& c = *mame->m_core;
	printf("%s pc %x ppc %x delay %d/%x stalled %d/%x st %08x mod %x rpc %x lpc %x sp %x eb %x eo %x prp %d pwp %d pcp %d pcs %x %x %x %x\n",
			title, c.pc, c.ppc, c.delay_slot, c.delay_pc, c.cur_fifo_state.has_stalled, c.cur_fifo_state.pc, c.st, c.mod,
			c.rpc, c.lpc, c.sp, c.eb, c.eo, c.prp, c.pwp, c.pcp, c.pcs[0], c.pcs[1], c.pcs[2], c.pcs[3]);
	for (int k = 0; k < 8; k++) {
		printf("  aa%d %08x ab%d %08x ma%d %08x mb%d %08x ar%d %04x pr %08x %08x %08x\n", k, c.aa[k], k, c.ab[k], k,
				c.ma[k], k, c.mb[k], k, c.ar[k], c.pr[k], c.pr[k + 8], c.pr[k + 16]);
	}
	printf("  pdr %08x ddr %08x fifo in %zu (+%zu) out %zu (+%zu)\n", c.pdr, c.ddr, sides[0].fifo[0].values.size(),
			sides[0].fifo[0].extra.size(), sides[0].fifo[1].values.size(), sides[0].fifo[1].extra.size());
}

struct Group {
	unsigned count = 0;
	std::vector<std::string> examples;
};
static std::map<std::string, Group> groups;
static std::map<std::string, unsigned> skips;
static std::map<std::string, std::string> skipExamples;
static uint64_t typeRuns[8], aluRuns[32], copRuns[32], stallRuns, emptyPops, pushesFull;

static int runTest(uint64_t seed, uint64_t index, int force) {
	Rng r{seed * 0x100000001b3u ^ (index + 1) * 0x9e3779b97f4a7c15u};
	r.next();
	randomState(r);
	mb86235_device::mb86235_internal_state& c = *mame->m_core;
	std::vector<uint32_t> placed;
	for (int k = 0; k < 8; k++) {
		placed.push_back((c.pc + k) & 0xfff);
	}
	for (int k = 0; k < 2; k++) {
		placed.push_back((c.delay_pc + k) & 0xfff);
		placed.push_back((c.cur_fifo_state.pc + k) & 0xfff);
	}
	for (size_t k = 0; k < placed.size(); k++) {
		program[placed[k]] = makeInstruction(r, k == 0 ? force : -1);
	}
	if (c.cur_fifo_state.has_stalled && force >= 0) {
		program[c.cur_fifo_state.pc & 0xfff] = makeInstruction(r, force);
	}
	if (c.delay_slot && force >= 0) {
		program[c.pc & 0xfff] = makeInstruction(r, force);
	}
	int const nsteps = r.range(1, 12);
	int steps[12];
	for (int s = 0; s < nsteps; s++) {
		steps[s] = r.chance(70) ? 1 : r.range(2, 6);
	}
	copyToArq();
	if (verbose) {
		dumpState("state:");
		for (uint32_t a : placed) {
			printf("  %03x %016" PRIx64 " %s\n", a, program[a], describe(program[a]).c_str());
		}
	}

	int result = 0;
	std::string key, example;
	// -replay runs each step an instruction at a time (icount 1, as many times as the step's cycles
	// last: the same instructions as one run), comparing after each.
	int budget = 0;
	for (int s = 0; s < nsteps && !result;) {
		if (verbose && budget <= 0) {
			budget = steps[s];
		}
		int const n = verbose ? 1 : steps[s];
		for (Side& side : sides) {
			side.log.clear();
			side.arqLog.clear();
		}
		const char* thrown = nullptr;
		try {
			c.icount = n;
			mame->execute_run();
		} catch (mb86235fuzz_throw& e) {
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
		mb86235fuzzArq.icount = 0;
		mb86235fuzzArqRun(n);
		diffs.clear();
		ndiffs = 0;
		compareState();
		uint64_t lastOp = 0;
		int fetched = 0;
		for (const Event& e : sides[0].log) {
			if (e.kind == E_FETCH) {
				lastOp = program[e.a & 0xfff];
				fetched++;
				if (stats) {
					int const type = int(lastOp >> 61);
					typeRuns[type]++;
					if (type == 2 || type == 6) {
						copRuns[(lastOp >> 22) & 0x1f]++;
					}
					if (type != 7 && (type != 6 || ((lastOp >> 41) & 1))) {
						aluRuns[(lastOp >> 56) & 0x1f]++;
					}
				}
			} else if (stats && e.kind == E_POPEMPTY) {
				emptyPops++;
			} else if (stats && e.kind == E_PUSH && sides[0].fifo[1].extra.size()) {
				pushesFull++;
			}
		}
		if (stats && c.cur_fifo_state.has_stalled) {
			stallRuns++;
		}
		if (verbose) {
			printf("step %d (%d cycles):", s, n);
			for (const Event& e : sides[0].log) {
				if (e.kind == E_FETCH) {
					printf(" %03x %016" PRIx64 " %s;", e.a, program[e.a & 0xfff], describe(program[e.a & 0xfff]).c_str());
				}
			}
			printf("\n%s%s\n", ndiffs ? " differs:" : " same", diffs.c_str());
			for (int side = 0; side < 2; side++) {
				printf("  %s traffic:", side ? "ours" : "MAME");
				for (const Event& e : sides[side].log) {
					if (e.kind != E_FETCH) {
						printf(" %s %x %x;", eventNames[e.kind], e.a, e.v);
					}
				}
				printf("\n");
			}
			if (!sides[1].arqLog.empty()) {
				printf("  ours logged: %s\n", sides[1].arqLog.c_str());
			}
		}
		if (ndiffs) {
			result = 1;
			key = fetched ? describe(lastOp) : std::string("no instruction");
			if (fetched > 1) {
				key += " (after others)";
			}
			char text[1024];
			snprintf(text, sizeof text, "seed %" PRIu64 " test %" PRIu64 " step %d op %016" PRIx64 ":%s%s%s", seed, index, s,
					lastOp, diffs.c_str(), sides[1].arqLog.empty() ? "" : " ours logged: ", sides[1].arqLog.c_str());
			example = text;
		}
		if (verbose) {
			budget -= n - c.icount;
			if (budget <= 0) {
				s++;
			}
		} else {
			s++;
		}
	}
	if (result == 1) {
		Group& g = groups[key];
		g.count++;
		if (g.examples.size() < examplesPerGroup) {
			g.examples.push_back(example);
		}
	}
	for (uint32_t a : placed) {
		program[a] = pristine[a];
	}
	return result;
}

static int usage() {
	fprintf(stderr, "usage: mb86235fuzz [-type n] [-examples n] [-stats] seed count\n       mb86235fuzz -replay seed index\n");
	return 2;
}

int main(int argc, char** argv) {
	int force = -1;
	bool replay = false;
	int arg = 1;
	for (; arg < argc && argv[arg][0] == '-'; arg++) {
		if (!strcmp(argv[arg], "-replay")) {
			replay = true;
		} else if (!strcmp(argv[arg], "-type") && arg + 1 < argc) {
			force = atoi(argv[++arg]) & 7;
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

	makeLists();
	static mb86235_device device(machine_config(), "tgpx4", nullptr, 20000000);
	static mb86235_device::mb86235_internal_state core;
	mame = &device;
	mame->m_core = &core;
	mame->m_pcache.bus = 0;
	mame->m_program.bus = 0;
	mame->m_dataa.bus = 1;
	mame->m_datab.bus = 2;
	mame->m_external.bus = 3;
	mame->m_fifoin.ptr = &mameFifoIn;
	mame->m_fifoout.ptr = &mameFifoOut;
	Rng pr{seed ^ 0x5eed5eed5eedu};
	for (uint64_t& w : pristine) {
		w = makeInstruction(pr, -1);
	}
	memcpy(program, pristine, sizeof program);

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
		for (int k = 0; k < 8; k++) {
			printf("RAN %10" PRIu64 "  type %d\n", typeRuns[k], k);
		}
		for (int k = 0; k < 32; k++) {
			printf("RAN %10" PRIu64 "  alu %s\n", aluRuns[k], aluNames[k]);
		}
		for (int k = 0; k < 32; k++) {
			if (copRuns[k]) {
				printf("RAN %10" PRIu64 "  control %s\n", copRuns[k], copNames[k]);
			}
		}
		printf("RAN %10" PRIu64 "  pops of an empty FIFO in, %" PRIu64 " steps ending stalled, %" PRIu64 " pushes overflowing\n",
				emptyPops, stallRuns, pushesFull);
	}
	std::vector<std::pair<unsigned, std::string>> skipOrder;
	for (auto const& [why, n] : skips) {
		skipOrder.emplace_back(n, why);
	}
	std::sort(skipOrder.rbegin(), skipOrder.rend());
	for (size_t k = 0; k < skipOrder.size() && k < 16; k++) {
		std::string why = skipOrder[k].second;
		while (!why.empty() && why.back() == '\n') {
			why.pop_back();
		}
		printf("SKIP %7u  %s%s\n", skipOrder[k].first, why.c_str(), skipExamples[skipOrder[k].second].c_str());
	}
	return differ != 0;
}
