/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The ski cabinets' drive board, on Model 2 and Model 3 alike: see skiboard.c.

#ifndef SKIBOARD_H
#define SKIBOARD_H

#include <stdbool.h>
#include <stdint.h>

// Its state, kept in the main board's (no pointers, so a save state copies it).
struct SkiBoard {
	uint64_t startAt;  // when it began its start-up, in the main board's time units
	bool started;
	uint8_t report;    // what it reports once ready (a D0 to D7 command's low bits)
};

// Whether the set (by its name's CRC-32) is a ski cabinet's.
bool skiSet(uint32_t name);
void skiPower(struct SkiBoard* s);
// The main board's command byte, written at `at`, in units of which there are `hz` a second.
void skiCommand(struct SkiBoard* s, uint8_t command, uint64_t at, uint64_t hz);
// Its answer at `at`, with the foot sensors as the cabinet reads them (bits 0-3 the right's, 4-7 the
// left's, set while a foot is on).
uint8_t skiAnswer(const struct SkiBoard* s, uint64_t at, uint64_t hz, uint8_t feet);

#endif
