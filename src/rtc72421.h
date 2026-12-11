/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// Epson's RTC-72421 real-time clock (Model 3's), as MAME 0.289's msm6242.cpp has it (BSD-3-Clause;
// see LICENSES/BSD-3-Clause-MAME.txt): sixteen 4-bit registers, the time in BCD digits and three
// control registers. Its time runs from the host's local time at power-on, as MAME's does, counted in
// its 32,768 Hz ticks. Its interrupt output isn't wired on Model 3, so it isn't here.

#ifndef ARQ_MDL_RTC72421_H
#define ARQ_MDL_RTC72421_H

#include <stdint.h>

enum { RTC72421_HZ = 32768 };

// No pointers, so that a save state is a copy of it.
struct Rtc72421 {
	int64_t base;    // the time at tick 0, in seconds since 1970 (local time, as if it were UTC)
	uint8_t reg[3];  // the control registers D, E and F
};

// Power-on at the time given (seconds since 1970, local).
void rtc72421Power(struct Rtc72421* r, int64_t localTime);
// A register (0 to 15), ticks being the ticks since power-on.
uint8_t rtc72421Read(const struct Rtc72421* r, int offset, uint64_t ticks);
void rtc72421Write(struct Rtc72421* r, int offset, uint8_t data);

#endif
