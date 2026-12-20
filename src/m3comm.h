/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// Model 3's comm board, its 68000 running with nothing linked: see m3comm.c.

#ifndef M3COMM_H
#define M3COMM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// At power-on, with the main board's clocks a second: the board's RAM cleared, its 68000 held in reset.
void m3commPower(uint64_t mainHz);
// Runs the 68000 up to `at` (in the main board's clocks), if it's out of reset.
void m3commRunTo(uint64_t at);
// Whether the 68000 is out of reset: what the main board reads of the board can then change without it.
bool m3commRunning(void);

// The main board's side (MAME's m3_map), each brought up to `at` first: the comm RAM's bank the 68000
// has picked (a byte at a time, at the main board's offsets), its I/O registers (16 bits, as the
// 68000 sees them; a write to 0x88 interrupts it) and the 68000's RAM (16 bits as the main board sees
// them, each word's bytes swapped).
uint8_t m3commRamRead(uint32_t offset, uint64_t at);
void m3commRamWrite(uint32_t offset, uint8_t data, uint64_t at);
uint16_t m3commIoRead(unsigned reg, uint64_t at);
void m3commIoWrite(unsigned reg, uint16_t data, uint16_t mask, uint64_t at);
uint16_t m3comm68kRead(uint32_t word, uint64_t at);
void m3comm68kWrite(uint32_t word, uint16_t data, uint64_t at);

uint64_t m3commInstructions(void);

size_t m3commStateSize(void);
void m3commStateSave(void* data);
void m3commStateLoad(const void* data);

#endif
