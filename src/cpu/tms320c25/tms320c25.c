/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * See tms320c25.h. */

#include "tms320c25.h"

#include <string.h>

enum Place { INSIDE, ROM, OUTSIDE };                 // RAM on the chip, ROM on it, and the board's memory

struct Turn {
	struct Tms25* p;
	const struct Tms25Bus* b;
	enum Place fetched;                                // where the instruction is
	bool outside;                                      // its data is the board's
};

// ---- Registers

static inline unsigned arp(const struct Tms25* p) { return p->st0 >> 13; }
static inline uint16_t* current(struct Tms25* p) { return &p->ar[p->st0 >> 13]; }
static inline void setArp(struct Tms25* p, unsigned to) { p->st0 = (uint16_t)((p->st0 & 0x1FFF) | (to & 7) << 13); }
static inline void setArb(struct Tms25* p, unsigned to) { p->st1 = (uint16_t)((p->st1 & 0x1FFF) | (to & 7) << 13); }
static inline void flag0(struct Tms25* p, unsigned bit, bool on) { p->st0 = (uint16_t)(on ? p->st0 | bit : p->st0 & ~bit); }
static inline void flag1(struct Tms25* p, unsigned bit, bool on) { p->st1 = (uint16_t)(on ? p->st1 | bit : p->st1 & ~bit); }

static void setCnf(struct Tms25* p, bool on) {
	flag1(p, TMS25_CNF, on);
	p->fetchDelay = p->fetchCnf != on ? 2 : 0;
}

static void push(struct Tms25* p, uint16_t value) {
	memmove(p->stack + 1, p->stack, 7 * sizeof *p->stack);
	p->stack[0] = value;
}

static uint16_t pop(struct Tms25* p) {
	uint16_t top = p->stack[0];
	memmove(p->stack, p->stack + 1, 7 * sizeof *p->stack);  // the last one stays, twice
	return top;
}

static uint16_t backwards(uint16_t x) {
	x = (uint16_t)((x & 0x5555) << 1 | (x >> 1 & 0x5555));
	x = (uint16_t)((x & 0x3333) << 2 | (x >> 2 & 0x3333));
	x = (uint16_t)((x & 0x0F0F) << 4 | (x >> 4 & 0x0F0F));
	return (uint16_t)(x << 8 | x >> 8);
}

// ---- The timer: it counts down once a cycle, and the cycle after 0 it is PRD

uint16_t tms25Timer(const struct Tms25* p) { return (uint16_t)(p->timerZero - p->clock); }

static void timerCatchUp(struct Tms25* p) {
	if (p->clock < p->timerZero) { return; }
	if (!p->timerAsked) { p->ifr |= 1 << TMS25_TINT; }
	p->timerAsked = 1;
	if (p->clock == p->timerZero) { return; }          // TIM reads 0 now
	int64_t period = p->prd + 1, times = (p->clock - p->timerZero + period - 1) / period;
	p->timerZero += times * period;
	p->timerAsked = p->timerZero == p->clock;
	if (times > 1 || p->timerAsked) { p->ifr |= 1 << TMS25_TINT; }
}

// ---- Memory

static enum Place programPlace(const struct Turn* r, uint16_t at, bool cnf) {
	if (at >= 0xFF00 && cnf) { return INSIDE; }
	return at < TMS25_ROM && r->b->rom ? ROM : OUTSIDE;
}

static uint16_t programFrom(const struct Turn* r, uint16_t at, enum Place place) {
	if (place == INSIDE) { return r->p->b0[at & 0xFF]; }
	if (place == ROM) { return r->b->rom[at]; }
	const uint16_t* page = r->b->program[at >> TMS25_PAGE];
	return page ? page[at & ((1 << TMS25_PAGE) - 1)] : r->b->programReadOther ? r->b->programReadOther(r->b->board, at) : 0;
}

static void programTo(const struct Turn* r, uint16_t at, enum Place place, uint16_t data) {
	if (place == INSIDE) {
		r->p->b0[at & 0xFF] = data;
	} else if (place == OUTSIDE) {
		uint16_t* page = r->b->programWrite[at >> TMS25_PAGE];
		if (page) {
			page[at & ((1 << TMS25_PAGE) - 1)] = data;
		} else if (r->b->programWriteOther) {
			r->b->programWriteOther(r->b->board, at, data);
		}
	}
}

static uint16_t fetch(struct Turn* r) {
	struct Tms25* p = r->p;
	r->fetched = programPlace(r, p->pc, p->fetchCnf);
	uint16_t word = programFrom(r, p->pc++, r->fetched);
	if (p->fetchDelay && !--p->fetchDelay) { p->fetchCnf = (p->st1 & TMS25_CNF) != 0; }
	return word;
}

static uint16_t* ram(struct Tms25* p, uint16_t at) {  // on the chip, as data
	if (at >= 0x300 && at < 0x400) { return &p->b1[at & 0xFF]; }
	if (at >= 0x200 && at < 0x300) { return p->st1 & TMS25_CNF ? NULL : &p->b0[at & 0xFF]; }
	return at >= 0x60 && at < 0x80 ? &p->b2[at - 0x60] : NULL;
}

static uint16_t dataRead(struct Turn* r, uint16_t at) {
	struct Tms25* p = r->p;
	if (at >= 0x400) {
		r->outside = true;
		const uint16_t* page = r->b->read[at >> TMS25_PAGE];
		return page ? page[at & ((1 << TMS25_PAGE) - 1)] : r->b->readOther ? r->b->readOther(r->b->board, at) : 0;
	}
	const uint16_t* word = ram(p, at);
	if (word) { return *word; }
	switch (at) {
	case 0: return p->drr;
	case 1: return p->dxr;
	case 2: return tms25Timer(p);
	case 3: return p->prd;
	case 4: return p->imr | 0xFFC0;
	case 5: return p->greg | 0xFF00;
	}
	return 0;                                          // reserved: the guide calls it undefined
}

static void dataWrite(struct Turn* r, uint16_t at, uint16_t data) {
	struct Tms25* p = r->p;
	if (at >= 0x400) {
		r->outside = true;
		uint16_t* page = r->b->write[at >> TMS25_PAGE];
		if (page) {
			page[at & ((1 << TMS25_PAGE) - 1)] = data;
		} else if (r->b->writeOther) {
			r->b->writeOther(r->b->board, at, data);
		}
		return;
	}
	uint16_t* word = ram(p, at);
	if (word) {
		*word = data;
		return;
	}
	switch (at) {
	case 0: p->drr = data; break;
	case 1: p->dxr = data; break;
	case 2: p->timerZero = p->clock + data; p->timerAsked = 0; break;
	case 3: p->prd = data; break;
	case 4: p->imr = data & 0x3F; break;
	case 5: p->greg = data & 0xFF; break;
	}
}

// DMOV's half: only between words of RAM on the chip
static void moveUp(struct Turn* r, uint16_t at, uint16_t data) {
	uint16_t* to = ram(r->p, (uint16_t)(at + 1));
	if (to && ram(r->p, at)) { *to = data; }
}

// ---- Addresses

// What an indirect instruction does to AR(ARP) and ARP after it has used them
static void step(struct Tms25* p, uint16_t op, bool nextArp) {
	if (!(op & 0x80)) { return; }
	uint16_t* a = current(p);
	switch (op >> 4 & 7) {
	case 1: --*a; break;
	case 2: ++*a; break;
	case 4: *a = backwards((uint16_t)(backwards(*a) - backwards(p->ar[0]))); break;
	case 5: *a = (uint16_t)(*a - p->ar[0]); break;
	case 6: *a = (uint16_t)(*a + p->ar[0]); break;
	case 7: *a = backwards((uint16_t)(backwards(*a) + backwards(p->ar[0]))); break;
	}
	if (nextArp && op & 8) {
		setArb(p, arp(p));
		setArp(p, op);
	}
}

static inline uint16_t where(struct Tms25* p, uint16_t op) {
	return op & 0x80 ? *current(p) : (uint16_t)((p->st0 & 0x1FF) << 7 | (op & 0x7F));
}

static uint16_t load(struct Turn* r, uint16_t op) {
	uint16_t data = dataRead(r, where(r->p, op));
	step(r->p, op, true);
	return data;
}

static void store(struct Turn* r, uint16_t op, uint16_t data) {
	dataWrite(r, where(r->p, op), data);
	step(r->p, op, true);
}

// ---- Arithmetic

static inline uint32_t extended(const struct Tms25* p, uint16_t data) { return p->st1 & TMS25_SXM ? (uint32_t)(int16_t)data : data; }

static void result(struct Tms25* p, int64_t sum) {   // with overflow, and saturation if OVM asks for it
	p->acc = (uint32_t)sum;
	if (sum != (int32_t)sum) {
		p->st0 |= TMS25_OV;
		if (p->st0 & TMS25_OVM) { p->acc = sum < 0 ? 0x80000000 : 0x7FFFFFFF; }
	}
}

static void add(struct Tms25* p, uint32_t value, unsigned carry) {
	bool out = ((uint64_t)p->acc + value + carry) >> 32;
	result(p, (int64_t)(int32_t)p->acc + (int32_t)value + carry);
	flag1(p, TMS25_C, out);
}

static void subtract(struct Tms25* p, uint32_t value, unsigned borrow) {
	bool under = (uint64_t)p->acc < (uint64_t)value + borrow;
	result(p, (int64_t)(int32_t)p->acc - (int32_t)value - borrow);
	flag1(p, TMS25_C, !under);
}

static uint32_t shifted(const struct Tms25* p) {     // P through its shifter
	switch (p->st1 & 3) {
	case 1: return p->product << 1;
	case 2: return p->product << 4;
	case 3: return (uint32_t)((int32_t)p->product >> 6);
	}
	return p->product;
}

static void multiply(struct Tms25* p, uint16_t by) { p->product = (uint32_t)((int16_t)p->t * (int16_t)by); }

// ---- Cycles: appendix D's classes, done n times

static int off(const struct Turn* r) { return r->fetched == OUTSIDE; }

static int ordinary(const struct Turn* r, int n) {   // I: it reads
	return n + (r->outside ? 1 + n * r->b->dataWaits : 0) + off(r) * r->b->programWaits;
}

static int loads(const struct Turn* r, int n) {      // II: it reads what addresses depend on
	return n + (r->outside ? n + n * r->b->dataWaits : 0) + off(r) * r->b->programWaits;
}

static int stores(const struct Turn* r, int n) {     // III
	return n + (r->outside ? n * r->b->dataWaits + off(r) : 0) + off(r) * r->b->programWaits;
}

static int within(const struct Turn* r, int n) { return n + off(r) * r->b->programWaits; }  // IV

static int jumped(const struct Turn* r, int words) {  // VII and VIII, gone to pc
	enum Place to = programPlace(r, r->p->pc, r->p->fetchCnf);
	return (to == INSIDE ? 2 : 3) + ((to == OUTSIDE) + words * off(r)) * r->b->programWaits;
}

static int multiplies(const struct Turn* r, int n, enum Place table) {  // VI
	return (table == INSIDE && r->fetched == INSIDE ? 2 : 3) + n + (r->outside ? n + n * r->b->dataWaits : 0) +
		((table == OUTSIDE ? n : 0) + 2 * off(r)) * r->b->programWaits;
}

static int inputs(const struct Turn* r, int n) {     // IX
	return (r->outside ? 2 * n + n * r->b->dataWaits + off(r) : 1 + n) + n * r->b->portWaits + off(r) * r->b->programWaits;
}

static int outputs(const struct Turn* r, int n) {    // X
	return (r->outside ? 2 * n + n * r->b->dataWaits : n) + off(r) + n * r->b->portWaits + off(r) * r->b->programWaits;
}

static int tableReads(const struct Turn* r, int n, enum Place table) {  // XI
	return (table == INSIDE ? 1 : 2) + (r->fetched != INSIDE) + n + (r->outside ? n * r->b->dataWaits + (table == OUTSIDE ? n - 1 : 0) : 0) +
		((table == OUTSIDE ? n : 0) + off(r)) * r->b->programWaits;
}

static int tableWrites(const struct Turn* r, int n, enum Place table) {  // XII
	return 1 + (r->fetched != INSIDE) + n + (r->outside ? n * r->b->dataWaits + (table == INSIDE ? 1 : n) : 0) +
		((table == INSIDE ? 0 : n) + off(r)) * r->b->programWaits;
}

static int dataMoves(const struct Turn* r, int n, bool from, bool to) {  // XIII
	return 2 + n + (from ? (to ? n : 1) : 0) + (from + to) * n * r->b->dataWaits + 2 * off(r) * r->b->programWaits;
}

static int programMoves(const struct Turn* r, int n, enum Place table) {  // XIV
	return (table == INSIDE && r->fetched == INSIDE ? 2 : 3) + n + (r->outside ? n * r->b->dataWaits + (table == OUTSIDE ? n - 1 : 0) : 0) +
		((table == OUTSIDE ? n : 0) + 2 * off(r)) * r->b->programWaits;
}

// ---- Instructions

static int branch(struct Turn* r, uint16_t op, bool taken) {
	uint16_t to = fetch(r);
	step(r->p, op, true);
	if (!taken) { return 2 + 2 * off(r) * r->b->programWaits; }
	r->p->pc = to;
	return jumped(r, 2);
}

static int go(struct Turn* r, uint16_t to) {
	r->p->pc = to;
	return jumped(r, 1);
}

static int longImmediate(struct Turn* r, uint16_t op) {
	struct Tms25* p = r->p;
	uint16_t word = fetch(r);
	unsigned shift = op >> 8 & 15;
	uint32_t number = extended(p, word) << shift, bits = (uint32_t)word << shift;
	switch (op & 7) {
	case 0: p->ar[shift & 7] = word; break;            // LRLK
	case 1: p->acc = number; break;                    // LALK
	case 2: add(p, number, 0); break;                  // ADLK
	case 3: subtract(p, number, 0); break;             // SBLK
	case 4: p->acc &= bits; break;                     // ANDK
	case 5: p->acc |= bits; break;                     // ORK
	case 6: p->acc ^= bits; break;                     // XORK
	}
	return 2 + 2 * off(r) * r->b->programWaits;
}

static int control(struct Turn* r, uint16_t op, int n) {  // CExx: no operand
	struct Tms25* p = r->p;
	for (int i = 0; i < n; ++i) {
		uint32_t was = p->acc;
		switch (op & 0xFF) {
		case 0x00: flag0(p, TMS25_INTM, false); p->enabling = 1; break;  // EINT
		case 0x01: flag0(p, TMS25_INTM, true); break;    // DINT
		case 0x02: flag0(p, TMS25_OVM, false); break;    // ROVM
		case 0x03: flag0(p, TMS25_OVM, true); break;     // SOVM
		case 0x04: setCnf(p, false); break;              // CNFD
		case 0x05: setCnf(p, true); break;               // CNFP
		case 0x06: flag1(p, TMS25_SXM, false); break;    // RSXM
		case 0x07: flag1(p, TMS25_SXM, true); break;     // SSXM
		case 0x08: case 0x09: case 0x0A: case 0x0B: p->st1 = (uint16_t)((p->st1 & ~3) | (op & 3)); break;  // SPM
		case 0x0C: case 0x0D:                            // RXF, SXF
			flag1(p, TMS25_XF, op & 1);
			if (r->b->xf) { r->b->xf(r->b->board, op & 1); }
			break;
		case 0x0E: case 0x0F: flag1(p, TMS25_FO, op & 1); break;  // FORT
		case 0x14: p->acc = shifted(p); break;           // PAC
		case 0x15: add(p, shifted(p), 0); break;         // APAC
		case 0x16: subtract(p, shifted(p), 0); break;    // SPAC
		case 0x18: p->acc <<= 1; flag1(p, TMS25_C, was >> 31); break;  // SFL
		case 0x19:                                       // SFR
			p->acc = p->st1 & TMS25_SXM ? (uint32_t)((int32_t)was >> 1) : was >> 1;
			flag1(p, TMS25_C, was & 1);
			break;
		case 0x1B:                                       // ABS
			if (was >> 31) { result(p, -(int64_t)(int32_t)was); }
			flag1(p, TMS25_C, false);
			break;
		case 0x1C: push(p, (uint16_t)p->acc); break;     // PUSH
		case 0x1D: p->acc = pop(p); break;               // POP
		case 0x1E: push(p, p->pc); return go(r, 0x1E);   // TRAP
		case 0x1F:                                       // IDLE
			flag0(p, TMS25_INTM, false);
			p->idle = 1;
			return 1 + off(r) * r->b->programWaits;        // appendix D: at least 3 with the way to the interrupt, which has its own
		case 0x20: flag1(p, TMS25_TXM, false); break;    // RTXM
		case 0x21: flag1(p, TMS25_TXM, true); break;     // STXM
		case 0x23:                                       // NEG
			result(p, -(int64_t)(int32_t)was);
			flag1(p, TMS25_C, !was);
			break;
		case 0x24: push(p, p->pc); return go(r, (uint16_t)p->acc);  // CALA
		case 0x25: return go(r, (uint16_t)p->acc);       // BACC
		case 0x26: return go(r, pop(p));                 // RET
		case 0x27: p->acc = ~was; break;                 // CMPL
		case 0x30: flag1(p, TMS25_C, false); break;      // RC
		case 0x31: flag1(p, TMS25_C, true); break;       // SC
		case 0x32: flag1(p, TMS25_TC, false); break;     // RTC
		case 0x33: flag1(p, TMS25_TC, true); break;      // STC
		case 0x34:                                       // ROL
			p->acc = was << 1 | (p->st1 & TMS25_C ? 1 : 0);
			flag1(p, TMS25_C, was >> 31);
			break;
		case 0x35:                                       // ROR
			p->acc = was >> 1 | (p->st1 & TMS25_C ? 0x80000000 : 0);
			flag1(p, TMS25_C, was & 1);
			break;
		case 0x36: flag1(p, TMS25_FSM, false); break;    // RFSM
		case 0x37: flag1(p, TMS25_FSM, true); break;     // SFSM
		case 0x38: flag1(p, TMS25_HM, false); break;     // RHM
		case 0x39: flag1(p, TMS25_HM, true); break;      // SHM
		case 0x50: flag1(p, TMS25_TC, *current(p) == p->ar[0]); break;  // CMPR
		case 0x51: flag1(p, TMS25_TC, *current(p) < p->ar[0]); break;
		case 0x52: flag1(p, TMS25_TC, *current(p) > p->ar[0]); break;
		case 0x53: flag1(p, TMS25_TC, *current(p) != p->ar[0]); break;
		default:
			if ((op & 0x8F) == 0x82) {                     // NORM
				bool done = !was || (was >> 31 ^ (was >> 30 & 1));
				flag1(p, TMS25_TC, done);
				if (!done) {
					p->acc = was << 1;
					step(p, op, false);
				}
			}
		}
	}
	return within(r, n);
}

static void subtractIf(struct Tms25* p, uint16_t by) {  // SUBC: a step of a division
	uint32_t was = p->acc, value = extended(p, by) << 15, left = was - value;
	int64_t exact = (int64_t)(int32_t)was - (int32_t)value;
	if (exact != (int32_t)exact) { p->st0 |= TMS25_OV; }
	flag1(p, TMS25_C, was >= value);
	p->acc = left >> 31 ? was << 1 : left << 1 | 1;
}

static void loadSt0(struct Tms25* p, uint16_t data) { p->st0 = (uint16_t)((data & ~TMS25_INTM) | (p->st0 & TMS25_INTM) | 0x0400); }

static void loadSt1(struct Turn* r, uint16_t data) {
	struct Tms25* p = r->p;
	p->st1 = (uint16_t)((data & ~TMS25_CNF) | (p->st1 & TMS25_CNF) | 0x0180);
	setCnf(p, data & TMS25_CNF);
	setArp(p, data >> 13);
	if (r->b->xf) { r->b->xf(r->b->board, data & TMS25_XF); }
}

static int runOne(struct Turn* r, uint16_t op, int n) {
	struct Tms25* p = r->p;
	const struct Tms25Bus* b = r->b;
	unsigned top = op >> 8, shift = top & 15;
	uint16_t data;
	switch (top) {
	case 0x7E: *current(p) = (uint16_t)(*current(p) + (op & 0xFF)); return within(r, 1);  // ADRK
	case 0x7F: *current(p) = (uint16_t)(*current(p) - (op & 0xFF)); return within(r, 1);  // SBRK
	case 0xC0: case 0xC1: case 0xC2: case 0xC3: case 0xC4: case 0xC5: case 0xC6: case 0xC7: p->ar[top & 7] = op & 0xFF; return within(r, 1);  // LARK
	case 0xC8: case 0xC9: p->st0 = (uint16_t)((p->st0 & 0xFE00) | (op & 0x1FF)); return within(r, 1);  // LDPK
	case 0xCA: p->acc = op & 0xFF; return within(r, 1);  // LACK
	case 0xCB: p->rptc = op & 0xFF; p->repeats = 1; return within(r, 1);  // RPTK
	case 0xCC: add(p, op & 0xFF, 0); return within(r, 1);  // ADDK
	case 0xCD: subtract(p, op & 0xFF, 0); return within(r, 1);  // SUBK
	case 0xCE: return control(r, op, n);
	case 0x4B: p->rptc = (uint8_t)load(r, op); p->repeats = 1; return ordinary(r, 1);  // RPT
	case 0x5E: return branch(r, op, p->st1 & TMS25_C);  // BC
	case 0x5F: return branch(r, op, !(p->st1 & TMS25_C));  // BNC
	case 0xF0: case 0xF7: {                            // BV, BNV: OV is 0 after either
		bool over = p->st0 & TMS25_OV;
		flag0(p, TMS25_OV, false);
		return branch(r, op, top == 0xF0 ? over : !over);
	}
	case 0xF1: return branch(r, op, (int32_t)p->acc > 0);  // BGZ
	case 0xF2: return branch(r, op, (int32_t)p->acc <= 0);  // BLEZ
	case 0xF3: return branch(r, op, (int32_t)p->acc < 0);  // BLZ
	case 0xF4: return branch(r, op, (int32_t)p->acc >= 0);  // BGEZ
	case 0xF5: return branch(r, op, p->acc);           // BNZ
	case 0xF6: return branch(r, op, !p->acc);          // BZ
	case 0xF8: return branch(r, op, !(p->st1 & TMS25_TC));  // BBZ
	case 0xF9: return branch(r, op, p->st1 & TMS25_TC);  // BBNZ
	case 0xFA: return branch(r, op, b->bio && b->bio(b->board));  // BIOZ
	case 0xFB: return branch(r, op, *current(p));      // BANZ: before AR(ARP) is changed
	case 0xFE: push(p, (uint16_t)(p->pc + 1)); return branch(r, op, true);  // CALL
	case 0xFF: return branch(r, op, true);             // B
	case 0x55:                                         // MAR, LARP, NOP
		for (int i = 0; i < n; ++i) { step(p, op, true); }
		return within(r, n);
	case 0x58: case 0x59: {                            // TBLR, TBLW
		uint16_t at = (uint16_t)p->acc;
		enum Place place = programPlace(r, at, p->st1 & TMS25_CNF);
		for (int i = 0; i < n; ++i, ++at) {
			enum Place here = programPlace(r, at, p->st1 & TMS25_CNF);
			if (top == 0x58) {
				store(r, op, programFrom(r, at, here));
			} else {
				programTo(r, at, here, load(r, op));
			}
		}
		return top == 0x58 ? tableReads(r, n, place) : tableWrites(r, n, place);
	}
	case 0x5C: case 0x5D: {                            // MACD, MAC
		uint16_t at = fetch(r);
		enum Place place = programPlace(r, at, p->st1 & TMS25_CNF);
		for (int i = 0; i < n; ++i, ++at) {
			uint16_t from = where(p, op);
			add(p, shifted(p), 0);
			uint16_t by = programFrom(r, at, programPlace(r, at, p->st1 & TMS25_CNF));
			p->t = dataRead(r, from);
			multiply(p, by);
			if (top == 0x5C) { moveUp(r, from, p->t); }
			step(p, op, true);
		}
		return multiplies(r, n, place);
	}
	case 0xFC: {                                       // BLKP
		uint16_t at = fetch(r);
		enum Place place = programPlace(r, at, p->st1 & TMS25_CNF);
		for (int i = 0; i < n; ++i, ++at) { store(r, op, programFrom(r, at, programPlace(r, at, p->st1 & TMS25_CNF))); }
		return programMoves(r, n, place);
	}
	case 0xFD: {                                       // BLKD
		uint16_t at = fetch(r);
		bool from = false, to = false;
		for (int i = 0; i < n; ++i, ++at) {
			r->outside = false;
			data = dataRead(r, at);
			from |= r->outside;
			r->outside = false;
			store(r, op, data);
			to |= r->outside;
		}
		return dataMoves(r, n, from, to);
	}
	}
	if (top >= 0xD0 && top < 0xE0) { return longImmediate(r, op); }
	if (top >= 0xA0 && top < 0xC0) {                   // MPYK
		multiply(p, (uint16_t)((op & 0x1FFF) ^ 0x1000) - 0x1000);
		return within(r, 1);
	}
	if (top >= 0x80 && top < 0x90) {                   // IN
		for (int i = 0; i < n; ++i) { store(r, op, b->in ? b->in(b->board, shift) : 0); }
		return inputs(r, n);
	}
	if (top >= 0xE0 && top < 0xF0) {                   // OUT
		for (int i = 0; i < n; ++i) {
			data = load(r, op);
			if (b->out) { b->out(b->board, shift, data); }
		}
		return outputs(r, n);
	}
	if ((top >= 0x60 && top < 0x7B) || top == 0x7C || top == 0x7D) {  // those that store
		for (int i = 0; i < n; ++i) {
			switch (top) {
			case 0x78: case 0x79:                          // SST, SST1: page 0 when it's direct
				data = top == 0x78 ? p->st0 : p->st1;
				dataWrite(r, op & 0x80 ? *current(p) : op & 0x7F, data);
				step(p, op, true);
				break;
			case 0x7A: store(r, op, pop(p)); break;        // POPD
			case 0x7C: store(r, op, (uint16_t)shifted(p)); break;  // SPL
			case 0x7D: store(r, op, (uint16_t)(shifted(p) >> 16)); break;  // SPH
			default:
				store(r, op, top >= 0x70 ? p->ar[top & 7] : (uint16_t)(top < 0x68 ? p->acc << (top & 7) : (p->acc << (top & 7)) >> 16));  // SAR, SACL, SACH
			}
		}
		return stores(r, n);
	}

	// The rest read a word
	for (int i = 0; i < n; ++i) {
		if (top == 0x50 || top == 0x51) {                // LST, LST1: a next ARP is ignored
			data = dataRead(r, where(p, op));
			step(p, op, false);
			if (top == 0x50) {
				loadSt0(p, data);
			} else {
				loadSt1(r, data);
			}
			continue;
		}
		uint16_t at = where(p, op);
		data = load(r, op);
		if (top == 0x56 || top == 0x3F) { moveUp(r, at, data); }  // DMOV, LTD
		switch (top) {
		case 0x38: multiply(p, data); break;             // MPY
		case 0x39: add(p, shifted(p), 0); p->t = data; multiply(p, data); break;  // SQRA
		case 0x3A: add(p, shifted(p), 0); multiply(p, data); break;  // MPYA
		case 0x3B: subtract(p, shifted(p), 0); multiply(p, data); break;  // MPYS
		case 0x3C: p->t = data; break;                   // LT
		case 0x3D: case 0x3F: p->t = data; add(p, shifted(p), 0); break;  // LTA, LTD
		case 0x3E: p->t = data; p->acc = shifted(p); break;  // LTP
		case 0x40: p->acc = (uint32_t)data << 16; break;  // ZALH
		case 0x41: p->acc = data; break;                 // ZALS
		case 0x42: p->acc = extended(p, data) << (p->t & 15); break;  // LACT
		case 0x43: add(p, data, p->st1 & TMS25_C ? 1 : 0); break;  // ADDC
		case 0x44: {                                     // SUBH: C can only be cleared
			bool was = p->st1 & TMS25_C;
			subtract(p, (uint32_t)data << 16, 0);
			if (!was) { flag1(p, TMS25_C, false); }
			break;
		}
		case 0x45: subtract(p, data, 0); break;          // SUBS
		case 0x46: subtract(p, extended(p, data) << (p->t & 15), 0); break;  // SUBT
		case 0x47: subtractIf(p, data); break;           // SUBC
		case 0x48: {                                     // ADDH: C can only be set
			bool was = p->st1 & TMS25_C;
			add(p, (uint32_t)data << 16, 0);
			if (was) { flag1(p, TMS25_C, true); }
			break;
		}
		case 0x49: add(p, data, 0); break;               // ADDS
		case 0x4A: add(p, extended(p, data) << (p->t & 15), 0); break;  // ADDT
		case 0x4C: p->acc ^= data; break;                // XOR
		case 0x4D: p->acc |= data; break;                // OR
		case 0x4E: p->acc &= data; break;                // AND
		case 0x4F: subtract(p, data, p->st1 & TMS25_C ? 0 : 1); break;  // SUBB
		case 0x52: p->st0 = (uint16_t)((p->st0 & 0xFE00) | (data & 0x1FF)); break;  // LDP
		case 0x53: p->product = (uint32_t)data << 16 | (p->product & 0xFFFF); break;  // LPH
		case 0x54: push(p, data); break;                 // PSHD
		case 0x57: flag1(p, TMS25_TC, data >> (15 - (p->t & 15)) & 1); break;  // BITT
		case 0x5A: subtract(p, shifted(p), 0); p->t = data; multiply(p, data); break;  // SQRS
		case 0x5B: p->t = data; subtract(p, shifted(p), 0); break;  // LTS
		case 0x7B: p->acc = (uint32_t)data << 16 | 0x8000; break;  // ZALR
		case 0xCF: p->product = (uint32_t)p->t * data; break;  // MPYU
		default:
			if (top < 0x10) {
				add(p, extended(p, data) << shift, 0);       // ADD
			} else if (top < 0x20) {
				subtract(p, extended(p, data) << shift, 0);  // SUB
			} else if (top < 0x30) {
				p->acc = extended(p, data) << shift;         // LAC
			} else if (top < 0x38) {
				p->ar[top & 7] = data;                       // LAR: what is loaded stays, whatever step did
			} else if (top >= 0x90 && top < 0xA0) {
				flag1(p, TMS25_TC, data >> (15 - shift) & 1);  // BIT
			}
		}
	}
	bool second = (top >= 0x30 && top < 0x38) || (top >= 0x50 && top <= 0x52);
	return second ? loads(r, n) : ordinary(r, n);
}

// ---- Running

static bool interrupts(struct Turn* r) {
	static const uint8_t vectors[6] = { 0x02, 0x04, 0x06, 0x18, 0x1A, 0x1C };
	struct Tms25* p = r->p;
	unsigned asked = (p->ifr | p->lines) & p->imr;
	if (!asked || p->st0 & TMS25_INTM || p->enabling) { return false; }
	unsigned line = 0;
	while (!(asked >> line & 1)) { ++line; }
	p->ifr &= (uint8_t)~(1 << line);
	p->st0 |= TMS25_INTM;
	p->idle = 0;
	push(p, p->pc);
	r->fetched = programPlace(r, p->pc, p->fetchCnf);
	p->clock += go(r, vectors[line]);
	return true;
}

void tms25Run(struct Tms25* p, const struct Tms25Bus* b, int64_t until) {
	struct Turn r = { .p = p, .b = b };
	while (p->clock < until) {
		timerCatchUp(p);
		if (!p->repeats && interrupts(&r)) { continue; }
		p->enabling = 0;
		if (p->idle) {                                   // only the timer can wake it before the turn ends
			p->clock = p->timerZero > p->clock && p->timerZero < until ? p->timerZero : until;
			continue;
		}
		int n = 1;
		if (p->repeats) {
			n = p->rptc + 1;
			p->repeats = 0;
			p->rptc = 0;
		}
		r.outside = false;
		uint16_t op = fetch(&r);
		p->clock += runOne(&r, op, n);
	}
	timerCatchUp(p);
}

void tms25Irq(struct Tms25* p, enum Tms25Line line, bool on) {
	uint8_t bit = (uint8_t)(1 << line);
	if (on && !(p->lines & bit)) { p->ifr |= bit; }
	p->lines = on ? p->lines | bit : p->lines & (uint8_t)~bit;
}

void tms25Frame(struct Tms25* p, int64_t cycles) {
	p->clock -= cycles;
	p->timerZero -= cycles;
}

void tms25Reset(struct Tms25* p) {
	p->pc = 0;
	p->st0 = (uint16_t)((p->st0 & ~TMS25_OV) | TMS25_INTM | 0x0400);
	p->st1 = (uint16_t)((p->st1 & (0xE000 | TMS25_TC)) | TMS25_SXM | TMS25_C | 0x0180 | TMS25_HM | TMS25_FSM | TMS25_XF);
	p->ifr = 0;
	p->rptc = p->repeats = p->enabling = p->idle = 0;
	p->fetchCnf = p->fetchDelay = 0;
	p->timerAsked = 0;
	p->greg = 0;
	p->prd = 0xFFFF;
	p->timerZero = p->clock + 0xFFFF;
}

void tms25Power(struct Tms25* p) {
	memset(p, 0, sizeof *p);
	tms25Reset(p);
}
