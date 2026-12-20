/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The ski cabinets' drive board, which works the skis' motors and reads their foot sensors. Its program
// isn't in the sets (MAME has no board, and the sets stop on a drive board error), so this follows
// what the games ask of it, with Supermodel's reading of its answers (behaviour only). The main board
// writes it a command on its 315-5649's port E and reads its answer on port D.
//
// From power-on it waits for the main board, whose port E lines float high until they're driven: once
// the command isn't 0xff it starts up, reporting CF, CE, CD and CC in turn (the skis' motors starting
// and centring, here at rest), each for a second, and then is ready. The games wait for CE, then send
// their settings and wait for the board's status to read 0xff, all well. Once ready it reports what
// the last D0 to D7 command picked: D0 its status (0xff, nothing at fault), D1 its DIP switches (0xcf),
// D4 the foot sensors (0x0f the right's, 0xf0 the left's), anything else 0xff. Its other commands work
// the motors (4x vibrates, 1x stops, Ax the service mode's tests, Cx the game's state), which only the
// skis feel.

#include "skiboard.h"

enum { STEP_MS = 1000, STEPS = 4 };

bool skiSet(uint32_t name) {
	return name == 0x08f41827 || name == 0x990a42f9;
}

void skiPower(struct SkiBoard* s) {
	s->startAt = 0;
	s->started = false;
	s->report = 0;
}

void skiCommand(struct SkiBoard* s, uint8_t command, uint64_t at, uint64_t hz) {
	(void) hz;
	if (!s->started && command != 0xff) {
		s->started = true;
		s->startAt = at;
	}
	if ((command & 0xf0) == 0xd0) {
		s->report = command & 7;
	}
}

uint8_t skiAnswer(const struct SkiBoard* s, uint64_t at, uint64_t hz, uint8_t feet) {
	if (!s->started) {
		return 0xcf;
	}
	uint64_t const step = (at - s->startAt) / (hz / 1000 * STEP_MS);
	if (step < STEPS) {
		return (uint8_t) (0xcf - step);
	}
	switch (s->report) {
	case 1:
		return 0xcf;
	case 4:
		return feet;
	default:
		return 0xff;
	}
}
