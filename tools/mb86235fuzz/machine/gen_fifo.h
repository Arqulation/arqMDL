/* Copyright (c) 2026 Magnominus
 * SPDX-License-Identifier: GPL-2.0-or-later */

// For tools/mb86235fuzz.cpp: MAME's generic_fifo_u32_device as far as the MB86235 uses it (is_empty,
// is_full, pop, push, clear). The fuzzer keeps the FIFO, as MAME's gen_fifo.cpp keeps it (values past
// the size wait in an overflow queue; a pop of an empty FIFO returns 0 and calls the core's stall, as
// Model 2C's on_fifo_empty_pre_sync does).

#ifndef MB86235FUZZ_GEN_FIFO_H
#define MB86235FUZZ_GEN_FIFO_H

#include "emu.h"

bool mb86235fuzz_fifo_empty(int which);
bool mb86235fuzz_fifo_full(int which);
uint32_t mb86235fuzz_fifo_pop(int which);
void mb86235fuzz_fifo_push(int which, uint32_t value);
void mb86235fuzz_fifo_clear(int which);

class generic_fifo_u32_device {
public:
	explicit generic_fifo_u32_device(int which) : which(which) {}
	bool is_empty() const { return mb86235fuzz_fifo_empty(which); }
	bool is_full() const { return mb86235fuzz_fifo_full(which); }
	u32 pop() { return mb86235fuzz_fifo_pop(which); }
	void push(u32 value) { mb86235fuzz_fifo_push(which, value); }
	void clear() { mb86235fuzz_fifo_clear(which); }

private:
	int which;  // 0 in, 1 out
};

#endif
