/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The PowerPC's floating-point quick paths (src/cpu/ppc/ppcfpu.inc's ppc_fpQuick and frsp's) against its
// full ones, which work in the host's floating-point environment: random operations on operands drawn
// from the classes the quick paths decide on (zeros of both signs, denormals, single precision's
// limits, sums and products that cancel exactly, ordinary and special values), each run both ways from
// the same FPSCR (random rounding mode, enables and sticky bits), frD and the FPSCR compared bit for bit.
// fctiw's rounding to nearest among them.
//
// With "fast", the arithmetic of Balanced and Fast (ppc_fpFast) against the full paths instead: frD
// and FPRF compared, the rest of the FPSCR not (Fast leaves FI, FR and the exception bits as they
// were). Single precision's multiply-adds may be a unit off in the last place there, and are counted
// apart; anything else different fails.
//
//   ppcfptest [cases [seed [fast]]]

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int quickOn = 1;
#define PPC_FP_QUICK quickOn

static uint8_t mem[16];
#define ppc cpu
#define PPC_FETCH(a) ((void) (a), 0u)
#define PPC_READ8(a) ((void) (a), mem[0])
#define PPC_READ16(a) ((void) (a), 0u)
#define PPC_READ32(a) ((void) (a), 0u)
#define PPC_READ64(a) ((void) (a), (uint64_t) 0)
#define PPC_WRITE8(a, v) ((void) (a), (void) (v))
#define PPC_WRITE16(a, v) ((void) (a), (void) (v))
#define PPC_WRITE32(a, v) ((void) (a), (void) (v))
#define PPC_WRITE64(a, v) ((void) (a), (void) (v))
static struct PPC cpu;
#include "ppc.inc"

static uint64_t rng;
static uint64_t next(void) {
	rng ^= rng << 13;
	rng ^= rng >> 7;
	rng ^= rng << 17;
	return rng;
}

static double withExp(int e) {
	return ldexp(1.0 + (double) (next() >> 12) * 0x1p-52, e);
}

// An operand of a random class; ref (when not NULL) for one that cancels with it.
static double operand(const double* ref) {
	double x;
	switch (next() % 14) {
	case 0: x = 0.0; break;
	case 1: x = ppc_d((next() & 0xfffffffffffffu) | 1); break;   // denormal
	case 2: x = withExp((int) (next() % 20) - 135); break;      // single's denormals and smallest normals
	case 3: x = withExp((int) (next() % 10) + 120); break;      // single's largest
	case 4: x = withExp((int) (next() % 40) - 20); break;
	case 5: x = withExp((int) (next() % 400) - 200); break;
	case 6: x = (double) (float) withExp((int) (next() % 40) - 20); break;   // a single
	case 7: x = (double) (int) (next() % 64); break;
	case 8: x = withExp((int) (next() % 100) + 450); break;     // around the quick paths' 2^500
	case 9: x = withExp((int) (next() % 100) - 950); break;     // around their 2^-900
	case 10: x = ref ? -*ref : 1.0; break;
	case 11: x = ppc_d(PPC_D_EXP); break;                       // infinity
	case 12: x = ppc_d(PPC_D_QNAN); break;
	default: x = (double) (float) (next() % 1000) / 8.0; break;
	}
	return next() & 1 ? -x : x;
}

int main(int argc, char** argv) {
	unsigned long const cases = argc > 1 ? strtoul(argv[1], NULL, 0) : 20000000;
	rng = argc > 2 ? strtoull(argv[2], NULL, 0) : 0x9e3779b97f4a7c15u;
	if (!rng) {
		rng = 1;
	}
	bool const fast = argc > 3 && !strcmp(argv[3], "fast");
	unsigned long bad = 0, quick = 0, ulp = 0;
	for (unsigned long i = 0; i < cases; i++) {
		int const kind = (int) (next() % 10);   // 8: frsp, 9: fctiw
		bool const single = next() & 1;
		double const a = operand(NULL);
		double c = operand(NULL);
		double b;
		if (kind >= PPC_FMADD && kind < 8 && next() % 3 == 0) {
			double const p = a * c;   // a product that (nearly) cancels
			b = (kind == PPC_FMSUB || kind == PPC_FNMSUB) ? p : -p;
		} else {
			b = operand(&a);
		}
		uint32_t fpscr = (uint32_t) next() & 0x9ff800ffu;   // sticky bits, enables, rounding mode
		if (next() % 4) {
			fpscr &= ~3u;
		}
		uint64_t res[2];
		uint32_t fs[2];
		for (int q = 0; q < 2; q++) {
			quickOn = fast || q;
			ppc_fpFast = fast && q;
			cpu.fpscr = fpscr;
			ppc_fpscrSummary();
			cpu.fpr[1] = 0x123456789abcdefu;
			if (kind == 8) {
				ppc_frsp(1, ppc_b(b));
			} else if (kind == 9) {
				ppc_fctiw(1, ppc_b(b), false);
			} else {
				ppc_fpArith(kind, single, 1, ppc_b(a), ppc_b(b), ppc_b(c));
			}
			res[q] = cpu.fpr[1];
			fs[q] = cpu.fpscr;
		}
		if (!(fpscr & 3)) {
			quick++;
		}
		if (fast) {
			fs[0] &= PPC_FPRF;
			fs[1] &= PPC_FPRF;
			if (fs[0] == fs[1] && single && kind >= PPC_FMADD && kind < 8 && res[0] != res[1] &&
			    (res[0] - res[1] == 1u << 29 || res[1] - res[0] == 1u << 29)) {
				ulp++;
				continue;
			}
		}
		if (res[0] != res[1] || fs[0] != fs[1]) {
			if (bad++ < 20) {
				printf("case %lu: kind %d single %d a %a b %a c %a fpscr %08x: full %016llx %08x, quick %016llx %08x\n", i,
					kind, single, a, b, c, fpscr, (unsigned long long) res[0], fs[0], (unsigned long long) res[1], fs[1]);
			}
		}
	}
	printf("%lu cases (%lu to nearest), %lu different", cases, quick, bad);
	if (fast) {
		printf(", %lu single multiply-adds a unit off", ulp);
	}
	printf("\n");
	return bad != 0;
}
