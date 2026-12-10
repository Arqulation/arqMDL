/* Copyright (c) 2026 Magnominus
 * SPDX-License-Identifier: GPL-2.0-or-later */

// For tools/mb86235fuzz.cpp: names MAME's mb86235.h declares its recompiler's members with. The fuzzer
// runs MAME's interpreter only, so none of this does anything.

#ifndef MB86235FUZZ_DRCUML_H
#define MB86235FUZZ_DRCUML_H

#include "emu.h"

class drc_cache {
public:
	drc_cache() {}
	explicit drc_cache(size_t size) { (void) size; }
};

class drcuml_state {};
class drcuml_block {};

namespace uml {
class parameter {};
class code_handle {};
class code_label {
public:
	code_label(int n = 0) : label(n) {}
	int label;
};
}  // namespace uml

#endif
