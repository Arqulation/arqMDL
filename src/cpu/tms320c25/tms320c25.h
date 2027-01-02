/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * After Texas Instruments' TMS320C2x User's Guide (1604907-9761, January 1993), with MAME's devices/cpu/tms320c2x beside it. */

// Texas Instruments' TMS320C25: a signal processor of 16-bit words with a 32-bit accumulator, a multiplier, eight address registers, 544 words of RAM on the
// chip, 4K words of ROM on it if it's made with one, and a timer. A cycle is four of its crystal's. Cycles are counted as the guide's appendix D has them, by
// where the program and the data are, with the board's wait states.
// Not done: the serial port (DRR and DXR are words that stay as they're written) and HOLD.

#ifndef TMS320C25_H
#define TMS320C25_H

#include <stdbool.h>
#include <stdint.h>

enum { TMS25_PAGE = 10, TMS25_PAGES = 64, TMS25_ROM = 0x1000 };  // 1K words to a page
enum Tms25Line { TMS25_INT0, TMS25_INT1, TMS25_INT2, TMS25_TINT, TMS25_RINT, TMS25_XINT };
enum {
	TMS25_OV = 0x1000, TMS25_OVM = 0x0800, TMS25_INTM = 0x0200,                       // ST0, with ARP above and DP below
	TMS25_CNF = 0x1000, TMS25_TC = 0x0800, TMS25_SXM = 0x0400, TMS25_C = 0x0200,      // ST1, with ARB above and PM below
	TMS25_HM = 0x0040, TMS25_FSM = 0x0020, TMS25_XF = 0x0010, TMS25_FO = 0x0008, TMS25_TXM = 0x0004,
};

struct Tms25 {                                        // part of a board's state
	int64_t clock;                                     // cycles from the frame's start
	int64_t timerZero;                                 // when TIM is 0 next
	uint32_t acc, product;
	uint16_t t, pc, st0, st1;
	uint16_t ar[8], stack[8];                          // stack[0] is its top
	uint16_t b0[256], b1[256], b2[32];
	uint16_t drr, dxr, prd, imr, greg;
	uint8_t ifr, lines;                                // a bit for each of enum Tms25Line: latched, and held
	uint8_t rptc;
	uint8_t repeats;                                   // the next instruction is RPT's or RPTK's
	uint8_t enabling;                                  // EINT was the last one: no interrupt before the next is done
	uint8_t idle;
	uint8_t timerAsked;                                // for its interrupt, at this 0
	uint8_t fetchCnf, fetchDelay;                      // where instructions see B0: CNF's change reaches them two fetches late
};

struct Tms25Bus {
	const uint16_t* rom;                               // the ROM on the chip, 4K words; NULL: MP/MC is high and it isn't there
	const uint16_t* program[TMS25_PAGES];            // memory off the chip; NULL for the functions below
	uint16_t* programWrite[TMS25_PAGES];
	const uint16_t* read[TMS25_PAGES];               // page 0 is always on the chip
	uint16_t* write[TMS25_PAGES];
	void* board;
	uint16_t (*programReadOther)(void* board, uint16_t at);
	void (*programWriteOther)(void* board, uint16_t at, uint16_t data);
	uint16_t (*readOther)(void* board, uint16_t at);
	void (*writeOther)(void* board, uint16_t at, uint16_t data);
	uint16_t (*in)(void* board, unsigned port);
	void (*out)(void* board, unsigned port, uint16_t data);
	bool (*bio)(void* board);                          // the BIO pin is low; or NULL
	void (*xf)(void* board, bool high);                // the XF pin was written; or NULL
	uint16_t programWaits, dataWaits, portWaits;         // cycles more for a word off the chip
};

void tms25Power(struct Tms25* p);                    // what the guide leaves undefined starts as 0; then it is reset
void tms25Reset(struct Tms25* p);                    // RAM, the accumulator, AR, ARP, DP, OVM, TC and IMR stay
void tms25Run(struct Tms25* p, const struct Tms25Bus* b, int64_t until);
void tms25Irq(struct Tms25* p, enum Tms25Line line, bool on);  // an edge is kept until it's taken; a line that is held asks again
void tms25Frame(struct Tms25* p, int64_t cycles);    // the clock goes back by a frame
uint16_t tms25Timer(const struct Tms25* p);

#endif
