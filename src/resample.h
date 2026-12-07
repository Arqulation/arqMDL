/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// A stream of samples at one rate, resampled to the output's by averaging over each output sample's time.
// Lengths are in the main board's units times the output's rate, so that both periods are whole numbers.
// The sound board's chips and the digital sound board each have one.

#ifndef ARQ_MDL_RESAMPLE_H
#define ARQ_MDL_RESAMPLE_H

#include "model1.h"

#include <stdint.h>

enum { RESAMPLE_FIFO = 4096 };

struct Resampler {
	int64_t acc[2];
	uint64_t filled;                // of the output sample being made
	int32_t out[RESAMPLE_FIFO][2];  // those made, not yet taken
	uint32_t head, count;
};

static inline void resamplePush(struct Resampler* r, int32_t left, int32_t right, uint64_t length) {
	uint64_t const bin = M1_UNIT_HZ;
	while (length) {
		uint64_t const take = length < bin - r->filled ? length : bin - r->filled;
		r->acc[0] += (int64_t) left * (int64_t) take;
		r->acc[1] += (int64_t) right * (int64_t) take;
		r->filled += take;
		length -= take;
		if (r->filled == bin) {
			if (r->count < RESAMPLE_FIFO) {
				int32_t* o = r->out[(r->head + r->count) % RESAMPLE_FIFO];
				o[0] = (int32_t) (r->acc[0] / (int64_t) bin);
				o[1] = (int32_t) (r->acc[1] / (int64_t) bin);
				r->count++;
			}
			r->acc[0] = r->acc[1] = 0;
			r->filled = 0;
		}
	}
}

// The pair i places past the oldest not yet taken.
static inline const int32_t* resamplePeek(const struct Resampler* r, uint32_t i) {
	return r->out[(r->head + i) % RESAMPLE_FIFO];
}

static inline void resampleDrop(struct Resampler* r, uint32_t n) {
	r->head = (r->head + n) % RESAMPLE_FIFO;
	r->count -= n;
}

#endif
