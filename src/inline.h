/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// What the hot paths ask of the compiler, where its own choice of what to inline costs speed (and shifts
// with any edit near them): ALWAYS_INLINE for a small step of one, OUT_OF_LINE for a rarer path kept out
// of one. They change no result.

#ifndef ARQ_MDL_INLINE_H
#define ARQ_MDL_INLINE_H

#if defined(__GNUC__)
#define ALWAYS_INLINE inline __attribute__((always_inline))
#define OUT_OF_LINE __attribute__((noinline))
#else
#define ALWAYS_INLINE inline
#define OUT_OF_LINE
#endif

#endif
