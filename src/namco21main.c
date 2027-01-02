/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// System 21's first 68000, the master (namco21cpu.h).

#define CPU (n21.cpu[0])
#define SUB false
#define RESET namco21MainReset
#define RUN namco21MainRun
#define LOADED namco21MainLoaded
#include "namco21cpu.inc"
