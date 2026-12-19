/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Follows MAME 0.289's msm6242.cpp and emu/dirtc.cpp (BSD-3-Clause; copyright Aaron Giles and
 * Nathan Woods); see LICENSES/BSD-3-Clause-MAME.txt. */

#include "rtc72421.h"

#include <string.h>
#include <time.h>

enum {
	REG_S1, REG_S10, REG_MI1, REG_MI10, REG_H1, REG_H10, REG_D1, REG_D10,
	REG_MO1, REG_MO10, REG_Y1, REG_Y10, REG_W, REG_CD, REG_CE, REG_CF,
};

void rtc72421Power(struct Rtc72421* r, int64_t localTime) {
	memset(r, 0, sizeof(*r));
	r->base = localTime;
	// MAME's device_start: CE's STD bit and CF's 24-hour mode
	r->reg[1] = 0x6;
	r->reg[2] = 0x4;
}

// The calendar at a time (MAME counts its registers on from the time it started with: the same), as
// gmtime has it, worked out here: the C library's takes a lock and looks at the time zone each call,
// and the games read the clock often. Days to a date as in Howard Hinnant's civil_from_days.
static void calendar(int64_t t, struct tm* out) {
	int64_t days = t / 86400, secs = t % 86400;
	if (secs < 0) {
		secs += 86400;
		days--;
	}
	out->tm_hour = (int) (secs / 3600);
	out->tm_min = (int) (secs / 60 % 60);
	out->tm_sec = (int) (secs % 60);
	out->tm_wday = (int) ((days % 7 + 11) % 7);  // 1970-01-01 was a Thursday
	int64_t const z = days + 719468;
	int64_t const era = (z >= 0 ? z : z - 146096) / 146097;
	int64_t const doe = z - era * 146097;
	int64_t const yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	int64_t const doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	int64_t const mp = (5 * doy + 2) / 153;
	int64_t const month = mp < 10 ? mp + 3 : mp - 9;
	int64_t const year = yoe + era * 400 + (month <= 2);
	out->tm_mday = (int) (doy - (153 * mp + 2) / 5 + 1);
	out->tm_mon = (int) (month - 1);
	out->tm_year = (int) (year - 1900);
}

uint8_t rtc72421Read(const struct Rtc72421* r, int offset, uint64_t ticks) {
	struct tm c;
	calendar(r->base + (int64_t) (ticks / RTC72421_HZ), &c);
	int const year = c.tm_year % 100, month = c.tm_mon + 1;
	switch (offset & 15) {
	case REG_S1: return (uint8_t) (c.tm_sec % 10);
	case REG_S10: return (uint8_t) (c.tm_sec / 10 % 10);
	case REG_MI1: return (uint8_t) (c.tm_min % 10);
	case REG_MI10: return (uint8_t) (c.tm_min / 10 % 10);
	case REG_H1:
	case REG_H10: {
		int hour = c.tm_hour, pm = 0;
		if (!(r->reg[2] & 0x04)) {
			// 12-hour mode
			pm = hour >= 12;
			hour %= 12;
			hour = hour ? hour : 12;
		}
		return (uint8_t) ((offset & 15) == REG_H1 ? hour % 10 : hour / 10 | pm << 2);
	}
	case REG_D1: return (uint8_t) (c.tm_mday % 10);
	case REG_D10: return (uint8_t) (c.tm_mday / 10 % 10);
	case REG_MO1: return (uint8_t) (month % 10);
	case REG_MO10: return (uint8_t) (month / 10 % 10);
	case REG_Y1: return (uint8_t) (year % 10);
	case REG_Y10: return (uint8_t) (year / 10 % 10);
	case REG_W: return (uint8_t) c.tm_wday;  // MAME's day of the week less one: Sunday 0
	default: return r->reg[(offset & 15) - REG_CD];
	}
}

void rtc72421Write(struct Rtc72421* r, int offset, uint8_t data) {
	switch (offset & 15) {
	case REG_CD:
		// 30-second adjust and hold; the IRQ flag and busy are read-only (and the IRQ flag, unwired, is
		// never set)
		r->reg[0] = (uint8_t) ((data & 0x09) | (r->reg[0] & 0x06));
		break;
	case REG_CE:
		r->reg[1] = data & 0x0f;
		break;
	case REG_CF:
		// the 12/24-hour bit changes only as RESET goes from 1 to 0
		if (!(data & 0x01) && (r->reg[2] & 0x01)) {
			r->reg[2] = (uint8_t) ((r->reg[2] & ~0x04) | (data & 0x04));
		} else {
			r->reg[2] = (uint8_t) ((data & 0x0b) | (r->reg[2] & 4));
		}
		break;
	}
}
