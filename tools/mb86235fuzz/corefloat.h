/* Copyright (c) 2026 Magnominus
 * SPDX-License-Identifier: GPL-2.0-or-later */

// For tools/mb86235fuzz.cpp: MAME's corefloat.h's u2f and f2u (std::bit_cast), with the headers it
// includes.

#ifndef MB86235FUZZ_COREFLOAT_H
#define MB86235FUZZ_COREFLOAT_H

#include <bit>
#include <cmath>
#include <cstdint>
#include <numbers>

constexpr float u2f(std::uint32_t v) noexcept {
	return std::bit_cast<float>(v);
}

constexpr std::uint32_t f2u(float f) noexcept {
	return std::bit_cast<std::uint32_t>(f);
}

#endif
