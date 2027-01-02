/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// System 21's second 68000, the slave (namco21cpu.h).

#define CPU (n21.cpu[1])
#define SUB true
#define RESET namco21SubReset
#define RUN namco21SubRun
#define LOADED namco21SubLoaded
#include "namco21cpu.inc"
