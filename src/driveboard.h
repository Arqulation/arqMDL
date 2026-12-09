/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// Model 2's drive board (SJ25-0207-01), which turns the steering wheel's motor: see driveboard.c.

#ifndef DRIVEBOARD_H
#define DRIVEBOARD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

// At power-on: whether the set has the board (its program is in the set), with the main board's time
// units a second.
bool drivePower(uint64_t unitsPerSecond);
bool drivePresent(void);

// Has the board's A/D converter read 0xff on every channel, as in MAME, where nothing is wired to it
// (for comparing with MAME; mdlrun's -mamedrive).
extern bool driveMameAdc;

// With a file, each change in what the Z80 reads from or writes to an I/O port is written there, with
// driveTraceFrame: "frame r|w port value", as tools' MAME script logs it (mdlrun's -tdrive).
extern FILE* driveTrace;
extern uint32_t driveTraceFrame;

// The main board's command byte, written at `at` (in its units): the board takes it with an interrupt.
void driveCommand(uint8_t data, uint64_t at);
// The vertical blank's interrupt, at `at`.
void driveVblank(uint64_t at);
// Runs the board up to `at`.
void driveRunTo(uint64_t at);

// The wheel's position, as the board's A/D converter reads it on its first channel (0x80 ahead).
void driveWheel(uint8_t position);
// What the board drives the wheel's motor with: 0 to 63 (its torque, either way), 0 when it's off.
unsigned driveTorque(void);
// How far the torque has moved (in steps of 0 to 63, a change of direction counting both ways) since the
// last call.
unsigned driveJolts(void);

size_t driveStateSize(void);
void driveStateSave(void* data);
void driveStateLoad(const void* data);

#endif
