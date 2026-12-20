/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// Model 3's drive boards, which turn a wheel's or a lever's motor: see m3drive.c.

#ifndef M3DRIVE_H
#define M3DRIVE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// At power-on: whether the set has a board (its program is in the set), with the main board's clocks a
// second.
bool m3drivePower(uint64_t mainHz);
bool m3drivePresent(void);

// The main board's command byte, written at `at` (in its clocks), and the board's answer read then.
void m3driveCommand(uint8_t data, uint64_t at);
uint8_t m3driveAnswer(uint64_t at);
// Runs the board up to `at`.
void m3driveRunTo(uint64_t at);

size_t m3driveStateSize(void);
void m3driveStateSave(void* data);
void m3driveStateLoad(const void* data);

#endif
