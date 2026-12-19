/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The 603e's floating point, from the PEM's chapters 3.3 and 4.6 and its instruction pages: included by
// ppc.inc.

// ---- Bits

enum {
	PPC_FX = 0x80000000, PPC_FEX = 0x40000000, PPC_VX = 0x20000000, PPC_OX = 0x10000000, PPC_UX = 0x08000000,
	PPC_ZX = 0x04000000, PPC_XX = 0x02000000, PPC_VXSNAN = 0x01000000, PPC_VXISI = 0x00800000,
	PPC_VXIDI = 0x00400000, PPC_VXZDZ = 0x00200000, PPC_VXIMZ = 0x00100000, PPC_VXVC = 0x00080000,
	PPC_FR = 0x00040000, PPC_FI = 0x00020000, PPC_FPRF = 0x0001f000, PPC_VXSOFT = 0x400, PPC_VXSQRT = 0x200,
	PPC_VXCVI = 0x100, PPC_VE = 0x80, PPC_OE = 0x40, PPC_UE = 0x20, PPC_ZE = 0x10, PPC_XE = 0x8,
};
#define PPC_FPSCR_EXC 0x1ff80700u   // the exception bits, whose setting sets FX
#define PPC_FPSCR_VXALL 0x01f80700u // the invalid operation bits, whose OR is VX

#define PPC_D_SIGN 0x8000000000000000u
#define PPC_D_EXP 0x7ff0000000000000u
#define PPC_D_QUIET 0x0008000000000000u
#define PPC_D_QNAN 0x7ff8000000000000u   // the QNaN an invalid operation gives

static inline double ppc_d(uint64_t b) {
	double d;
	memcpy(&d, &b, sizeof(d));
	return d;
}

static inline uint64_t ppc_b(double d) {
	uint64_t b;
	memcpy(&b, &d, sizeof(b));
	return b;
}

static inline bool ppc_isNan(uint64_t b) {
	return (b & ~PPC_D_SIGN) > PPC_D_EXP;
}

static inline bool ppc_isSnan(uint64_t b) {
	return ppc_isNan(b) && !(b & PPC_D_QUIET);
}

static inline bool ppc_isInf(uint64_t b) {
	return (b & ~PPC_D_SIGN) == PPC_D_EXP;
}

static inline bool ppc_isZero(uint64_t b) {
	return !(b & ~PPC_D_SIGN);
}

// A double rounded to single precision as a NaN is (its fraction cut short), the result kept in double.
static inline uint64_t ppc_nanSingle(uint64_t b) {
	return b & 0xffffffffe0000000u;
}

// ---- The FPSCR

// VX and FEX from the other bits.
static inline void ppc_fpscrSummary(void) {
	uint32_t f = ppc.fpscr & ~(PPC_VX | PPC_FEX);
	if (f & PPC_FPSCR_VXALL) {
		f |= PPC_VX;
	}
	if ((f >> 22) & f & 0xf8) {
		f |= PPC_FEX;
	}
	ppc.fpscr = f;
}

// Sets exception bits (sticky), and FX for any that weren't set (or, with PPC_FX_EVERY, for any: qemu's
// way, for tools/ppcfuzz.c).
#ifndef PPC_FX_EVERY
#define PPC_FX_EVERY 0
#endif
// Whether mtfsb1 sets FX as it sets an exception bit, as the PEM has it (qemu doesn't).
#ifndef PPC_MTFSB1_FX
#define PPC_MTFSB1_FX 1
#endif
static void ppc_fpException(uint32_t bits) {
	if (bits & (PPC_FX_EVERY ? ~0u : ~ppc.fpscr) & PPC_FPSCR_EXC) {
		ppc.fpscr |= PPC_FX;
	}
	ppc.fpscr |= bits;
	ppc_fpscrSummary();
}

// The FPRF of a result: its class and sign.
static void ppc_setFprf(uint64_t b) {
	bool const neg = (b >> 63) != 0;
	uint32_t c;
	if (ppc_isNan(b)) {
		c = 0x11;
	} else if (ppc_isInf(b)) {
		c = neg ? 0x09 : 0x05;
	} else if (ppc_isZero(b)) {
		c = neg ? 0x12 : 0x02;
	} else if (!(b & PPC_D_EXP)) {
		c = neg ? 0x18 : 0x14;
	} else {
		c = neg ? 0x08 : 0x04;
	}
	ppc.fpscr = (ppc.fpscr & ~PPC_FPRF) | c << 12;
}

static inline void ppc_cr1(void) {
	ppc.cr = (ppc.cr & 0xf0ffffff) | (ppc.fpscr >> 28) << 24;
	ppc.crInsn = ppc.insn;
}

static PPC_INLINE void ppc_fpAvailable(void) {
	if (PPC_UNLIKELY(!(ppc.msr & PPC_MSR_FP))) {
		ppc_throw(PPC_EXC_FPUNAVAIL, ppc.pc, ppc.msr & PPC_MSR_SAVED);
	}
}

// An enabled exception (FEX) with MSR[FE0] or [FE1] set: a program exception, after the instruction.
static PPC_INLINE void ppc_fpTrap(void) {
	if (PPC_UNLIKELY((ppc.fpscr & PPC_FEX) && (ppc.msr & (PPC_MSR_FE0 | PPC_MSR_FE1)))) {
		ppc_program(PPC_PROG_FP);
	}
}

// mffs's high word, which the PEM leaves undefined: a 750's (fctiw's), unless the machine says otherwise.
#ifndef PPC_MFFS_HIGH
#define PPC_MFFS_HIGH 0xfff80000u
#endif

static int const ppc_roundModes[4] = { FE_TONEAREST, FE_TOWARDZERO, FE_UPWARD, FE_DOWNWARD };

// ---- Arithmetic

enum { PPC_FADD, PPC_FSUB, PPC_FMUL, PPC_FDIV, PPC_FMADD, PPC_FMSUB, PPC_FNMADD, PPC_FNMSUB };

// The operation in the host's rounding mode given, rounded to the target precision (single precision's
// multiply-adds rounded once, by rounding to odd in double first); the host's exception flags it raised
// are left set.
static double ppc_fpCompute(int kind, bool single, double a, double b, double c, int mode) {
	volatile double va = a, vb = b, vc = c;
	volatile double r;
	fesetround(single && kind >= PPC_FMADD ? FE_TOWARDZERO : mode);
	switch (kind) {
	case PPC_FADD: r = va + vb; break;
	case PPC_FSUB: r = va - vb; break;
	case PPC_FMUL: r = va * vc; break;
	case PPC_FDIV: r = va / vb; break;
	case PPC_FMADD: case PPC_FNMADD: r = fma(va, vc, vb); break;
	default: r = fma(va, vc, -vb); break;
	}
	if (single) {
		if (kind >= PPC_FMADD) {
			if (fetestexcept(FE_INEXACT)) {
				r = ppc_d(ppc_b(r) | 1);   // to odd
			} else if (r == 0) {
				// exactly zero: its sign is the rounding mode's
				fesetround(mode);
				r = kind == PPC_FMADD || kind == PPC_FNMADD ? fma(va, vc, vb) : fma(va, vc, -vb);
			}
			feclearexcept(FE_ALL_EXCEPT);
			fesetround(mode);
		}
		volatile float f = (float) r;
		r = f;
	}
	return r;
}

// Whether ppc_fpArith takes the quick path (a test can turn it off, to compare the two).
#ifndef PPC_FP_QUICK
#define PPC_FP_QUICK 1
#endif

// x times y as a double and its error, exactly (Dekker's product, with Veltkamp's split; |x| and |y| below
// 2^500 and the product above 2^-900 in magnitude, so nothing overflows or underflows).
static PPC_INLINE double ppc_twoProduct(double x, double y, double* err) {
	double const p = x * y;
	double const sx = x * 134217729.0, sy = y * 134217729.0;   // 2^27 + 1
	double const xh = sx - (sx - x), xl = x - xh, yh = sy - (sy - y), yl = y - yh;
	*err = ((xh * yh - p) + xh * yl + xl * yh) + xl * yl;
	return p;
}

// x + y as a double and its error, exactly (Knuth's two-sum; nothing overflows).
static PPC_INLINE double ppc_twoSum(double x, double y, double* err) {
	double const s = x + y, t = s - x;
	*err = (x - (s - t)) + (y - t);
	return s;
}

// The sign (-1, 0 or 1) of p + pe + y + z exactly, where pe is p's product error (|pe| at most half
// p's last place): the four as a Shewchuk expansion, grown from [pe, p] by y then z with exact sums,
// whose sign is its largest nonzero term's.
static PPC_INLINE int ppc_signOf4(double p, double pe, double y, double z) {
	double h0, h1, g0, g1, g2;
	double const q1 = ppc_twoSum(ppc_twoSum(y, pe, &h0), p, &h1);
	double const q2 = ppc_twoSum(ppc_twoSum(ppc_twoSum(z, h0, &g0), h1, &g1), q1, &g2);
	double const top = q2 != 0 ? q2 : g2 != 0 ? g2 : g1 != 0 ? g1 : g0;
	return (top > 0) - (top < 0);
}

// ppc_fpQuick's multiply-adds: a times c plus or minus b, rounded once, its sign then flipped for the
// negative ones. The double result less the exact one comes from ppc_signOf4; a single precision
// result is rounded from the double rounded to odd (as ppc_fpCompute does it), which, inexact, is the
// double neighbor of the exact result whose last bit is 1, and so never a single precision number.
static PPC_INLINE bool ppc_fpQuickFused(int kind, bool single, double a, double b, double c, double* out,
		bool* inexact, bool* roundedUp) {
	double const y = kind == PPC_FMSUB || kind == PPC_FNMSUB ? -b : b;
	if (!(fabs(a) < 0x1p500 && fabs(c) < 0x1p500 && fabs(y) < 0x1p500)) {
		return false;
	}
	if (a == 0 || c == 0) {
		// The product exactly zero: the result is y, or a zero signed as the host rounds to nearest, exactly
		// (in double; a single precision one rounded from it once, as from the double rounded to odd).
		double const r = fma(a, c, y);
		if (r != 0 && !(fabs(r) > 0x1p-900)) {   // (tiny: ppc_fpArith may raise UX)
			return false;
		}
		double f = r;
		int sign = 0;
		if (single) {
			if (r != 0 && !(fabs(r) > 0x1p-120 && fabs(r) < 0x1p126)) {
				return false;
			}
			volatile float const v = (float) r;
			f = v;
			sign = (f > r) - (f < r);
		}
		*out = kind >= PPC_FNMADD ? -f : f;
		*inexact = sign != 0;
		*roundedUp = sign != 0 && (sign > 0) == (f > 0);
		return true;
	}
	if (!(fabs(a * c) > 0x1p-900)) {
		return false;
	}
	double const r = fma(a, c, y);
	if (r == 0) {
		// Exactly zero (the product's last place is above the smallest denormal, so a sum that isn't zero
		// can't round to one), +0 to nearest.
		*out = kind >= PPC_FNMADD ? -r : r;
		*inexact = *roundedUp = false;
		return true;
	}
	if (!(fabs(r) > 0x1p-900)) {   // (tiny)
		return false;
	}
	double pe;
	double const p = ppc_twoProduct(a, c, &pe);
	int const e = ppc_signOf4(p, pe, y, -r);   // the exact result less r
	double f = r;
	int sign;   // the result less the exact one
	if (single) {
		if (!(fabs(r) > 0x1p-120 && fabs(r) < 0x1p126)) {
			return false;
		}
		uint64_t bits = ppc_b(r);
		if (e != 0 && !(bits & 1)) {
			bits += (e > 0) == (r > 0) ? 1 : (uint64_t) -1;   // to odd: the other neighbor
		}
		double const odd = ppc_d(bits);
		volatile float const v = (float) odd;
		f = v;
		sign = f != odd ? (f > odd) - (f < odd) : -e;
	} else {
		sign = -e;
	}
	*out = kind >= PPC_FNMADD ? -f : f;
	*inexact = sign != 0;
	*roundedUp = sign != 0 && (sign > 0) == (f > 0);
	return true;
}

// The common case without the host's floating-point environment, which costs several library calls an
// operation: round to nearest; an add, subtract, multiply, divide or multiply-add of finite numbers
// whose result is well inside the target precision's normal range, so nothing overflows or underflows.
// Gives what ppc_fpArith would: the result, whether it is inexact, and whether its magnitude was rounded
// up (FR, which ppc_fpArith finds by doing the operation again toward zero). Here the sign of the exact result
// less the rounded one comes from an error-free sum, product or division remainder; a single
// precision result is rounded from the double one, and is the exact result's neighbor on the side
// that difference and the double's error say. False for any other case.
static PPC_INLINE bool ppc_fpQuick(int kind, bool single, double a, double b, double c, double* out, bool* inexact,
		bool* roundedUp) {
	if ((ppc.fpscr & 3) != 0) {
		return false;
	}
	if (kind >= PPC_FMADD) {
		return ppc_fpQuickFused(kind, single, a, b, c, out, inexact, roundedUp);
	}
	double const y = kind == PPC_FMUL ? c : kind == PPC_FSUB ? -b : b;
	if (!(fabs(a) < 0x1p500 && fabs(y) < 0x1p500)) {   // (NaNs and infinities too)
		return false;
	}
	double r, e;   // the double result, and the sign of the exact result less it (as -1, 0 or 1)
	if (kind <= PPC_FSUB) {
		r = a + y;
		if (r != 0 && !(fabs(r) > 0x1p-900)) {   // (tiny: ppc_fpArith may raise UX)
			return false;
		}
		double const t = r - a;
		double const err = (a - (r - t)) + (y - t);   // (Knuth's two-sum: exact)
		e = (err > 0) - (err < 0);
	} else if (kind == PPC_FMUL) {
		r = a * y;
		if (a == 0 || y == 0) {
			e = 0;   // a zero, exactly
		} else {
			if (!(fabs(r) > 0x1p-900)) {
				return false;
			}
			double err;
			ppc_twoProduct(a, y, &err);
			e = (err > 0) - (err < 0);
		}
	} else if (a == 0 && y != 0) {
		r = a / y;   // a zero, exactly
		e = 0;
	} else {
		if (!(fabs(a) > 0x1p-900 && y != 0)) {
			return false;
		}
		r = a / y;
		if (!(fabs(r) > 0x1p-900 && fabs(r) < 0x1p500)) {
			return false;
		}
		// the remainder a - r*y: a - p exact (p is within a factor of 2 of a), so its sign is right
		double pe;
		double const p = ppc_twoProduct(r, y, &pe);
		double const rem = (a - p) - pe;
		e = ((rem > 0) - (rem < 0)) * (y > 0 ? 1 : -1);
	}
	double f = r, d = 0;   // the result, and it less the double one
	if (single) {
		if (r != 0 && !(fabs(r) > 0x1p-120 && fabs(r) < 0x1p126)) {
			return false;
		}
		volatile float const v = (float) r;
		f = v;
		d = f - r;   // (exact)
	}
	// the result less the exact one: d - e's sign, as d is 0 or at least twice the double's error
	int const s = d != 0 ? (d > 0) - (d < 0) : (int) -e;
	if (f == 0) {
		*out = f;   // an exact sum of zero (its sign is the host's, to nearest)
		*inexact = *roundedUp = false;
		return s == 0;
	}
	*out = f;
	*inexact = s != 0;
	*roundedUp = s != 0 && (s > 0) == (f > 0);
	return true;
}

// The PEM's exponent-adjusted result for an enabled overflow or underflow, in the host's long double.
static double ppc_fpAdjusted(int kind, bool single, double a, double b, double c, bool overflow) {
	long double x;
	switch (kind) {
	case PPC_FADD: x = (long double) a + b; break;
	case PPC_FSUB: x = (long double) a - b; break;
	case PPC_FMUL: x = (long double) a * c; break;
	case PPC_FDIV: x = (long double) a / b; break;
	case PPC_FMADD: case PPC_FNMADD: x = fmal(a, c, b); break;
	default: x = fmal(a, c, -b); break;
	}
	x = ldexpl(x, (single ? 192 : 1536) * (overflow ? -1 : 1));
	return single ? (double) (float) x : (double) x;
}

// An arithmetic instruction: frD from frA, frB and frC as kind uses them.
// Fast floating point (ppc_fpFast, the boards' Balanced and Fast modes): to nearest with no exception
// enabled, finite operands and a normal or zero result, the host's own arithmetic. The result is the
// exact one but for single precision's multiply-adds, which round twice (through double), and so can
// be one unit off in their last place; and FI, FR and the exception bits (XX among them) are left as
// they were. Everything else takes the exact path.
static bool ppc_fpFast;

// ppc_setFprf for a result known to be normal or zero.
static PPC_INLINE void ppc_fastFprf(uint64_t b, bool zero) {
	bool const neg = (b >> 63) != 0;
	uint32_t const c = zero ? (neg ? 0x12 : 0x02) : (neg ? 0x08 : 0x04);
	ppc.fpscr = (ppc.fpscr & ~PPC_FPRF) | c << 12;
}

static PPC_INLINE bool ppc_fpFastArith(int kind, bool single, unsigned d, uint64_t a, uint64_t b, uint64_t c) {
	if (ppc.fpscr & (3 | PPC_VE | PPC_OE | PPC_UE | PPC_ZE | PPC_XE)) {
		return false;
	}
	bool const usesB = kind != PPC_FMUL, usesC = kind == PPC_FMUL || kind >= PPC_FMADD;
	if ((~a & PPC_D_EXP) == 0 || (usesB && (~b & PPC_D_EXP) == 0) || (usesC && (~c & PPC_D_EXP) == 0)) {
		return false;
	}
	double const da = ppc_d(a), db = ppc_d(b), dc = ppc_d(c);
	double r;
	switch (kind) {
	case PPC_FADD: r = da + db; break;
	case PPC_FSUB: r = da - db; break;
	case PPC_FMUL: r = da * dc; break;
	case PPC_FDIV:
		if (db == 0) {
			return false;
		}
		r = da / db;
		break;
	case PPC_FMADD: case PPC_FNMADD: r = fma(da, dc, db); break;
	default: r = fma(da, dc, -db); break;
	}
	if (single) {
		r = (float) r;
	}
	if (r != 0 && !(fabs(r) >= (single ? 0x1p-126 : 0x1p-1022) && fabs(r) <= (single ? FLT_MAX : DBL_MAX))) {
		return false;   // overflow, underflow or a NaN
	}
	if (kind >= PPC_FNMADD) {
		r = -r;
	}
	uint64_t const result = ppc_b(r);
	ppc.fpr[d] = result;
	ppc_fastFprf(result, r == 0);
	return true;
}

static void ppc_fpArith(int kind, bool single, unsigned d, uint64_t a, uint64_t b, uint64_t c) {
	if (ppc_fpFast && ppc_fpFastArith(kind, single, d, a, b, c)) {
		return;
	}
	bool const usesB = kind != PPC_FMUL, usesC = kind == PPC_FMUL || kind >= PPC_FMADD;
	uint32_t inv = 0;
	if (ppc_isSnan(a) || (usesB && ppc_isSnan(b)) || (usesC && ppc_isSnan(c))) {
		inv |= PPC_VXSNAN;
	}
	// a multiply-add's infinity times zero is invalid whatever frB is (a NaN among them: the PEM's 3.3.6)
	if (kind >= PPC_FMADD && ((ppc_isInf(a) && ppc_isZero(c)) || (ppc_isZero(a) && ppc_isInf(c)))) {
		inv |= PPC_VXIMZ;
	}
	uint64_t result;
	bool const nan = ppc_isNan(a) || (usesB && ppc_isNan(b)) || (usesC && ppc_isNan(c));
	if (nan) {
		result = (ppc_isNan(a) ? a : usesB && ppc_isNan(b) ? b : c) | PPC_D_QUIET;
	} else {
		// the invalid operations, and division by zero
		switch (kind) {
		case PPC_FADD: case PPC_FSUB:
			if (ppc_isInf(a) && ppc_isInf(b) && (((a ^ b) >> 63) ^ (kind == PPC_FSUB))) {
				inv |= PPC_VXISI;
			}
			break;
		case PPC_FMUL:
			if ((ppc_isInf(a) && ppc_isZero(c)) || (ppc_isZero(a) && ppc_isInf(c))) {
				inv |= PPC_VXIMZ;
			}
			break;
		case PPC_FDIV:
			if (ppc_isInf(a) && ppc_isInf(b)) {
				inv |= PPC_VXIDI;
			} else if (ppc_isZero(a) && ppc_isZero(b)) {
				inv |= PPC_VXZDZ;
			} else if (ppc_isZero(b) && !ppc_isInf(a)) {
				ppc_fpException(PPC_ZX);
				ppc.fpscr &= ~(PPC_FR | PPC_FI);
				if (ppc.fpscr & PPC_ZE) {
					return;
				}
				result = ((a ^ b) & PPC_D_SIGN) | PPC_D_EXP;
				ppc.fpr[d] = result;
				ppc_setFprf(result);
				return;
			}
			break;
		default:
			if (!(inv & PPC_VXIMZ) && (ppc_isInf(a) || ppc_isInf(c)) && ppc_isInf(b) &&
			           ((((a ^ c ^ b) >> 63) & 1) ^ (kind == PPC_FMSUB || kind == PPC_FNMSUB))) {
				inv |= PPC_VXISI;
			}
			break;
		}
		result = PPC_D_QNAN;
	}
	if (inv) {
		ppc_fpException(inv);
		ppc.fpscr &= ~(PPC_FR | PPC_FI);
		if (ppc.fpscr & PPC_VE) {
			return;
		}
	}
	if (nan || inv) {
		ppc.fpscr &= ~(PPC_FR | PPC_FI);
		if (single) {
			result = ppc_nanSingle(result);
		}
		ppc.fpr[d] = result;
		ppc_setFprf(result);
		return;
	}

	double const da = ppc_d(a), db = ppc_d(b), dc = ppc_d(c);
	double quick;
	bool quickInexact, quickUp;
	if (PPC_FP_QUICK && ppc_fpQuick(kind, single, da, db, dc, &quick, &quickInexact, &quickUp)) {
		ppc_fpException(quickInexact ? PPC_XX : 0);
		ppc.fpscr = (ppc.fpscr & ~(PPC_FR | PPC_FI)) | (quickInexact ? PPC_FI : 0) | (quickUp ? PPC_FR : 0);
		result = ppc_b(quick);
		ppc.fpr[d] = result;
		ppc_setFprf(result);
		return;
	}
	int const mode = ppc_roundModes[ppc.fpscr & 3];
	fenv_t env;
	feholdexcept(&env);
	double r = ppc_fpCompute(kind, single, da, db, dc, mode);
	int const flags = fetestexcept(FE_ALL_EXCEPT);
	bool const inexact = (flags & FE_INEXACT) != 0;
	bool roundedUp = false;
	if (inexact && mode != FE_TOWARDZERO) {
		feclearexcept(FE_ALL_EXCEPT);
		roundedUp = r != ppc_fpCompute(kind, single, da, db, dc, FE_TOWARDZERO);
	}
	fesetenv(&env);
	if (kind >= PPC_FNMADD) {
		r = -r;
	}

	uint32_t exc = 0;
	bool const tiny = r != 0 && fabs(r) < (single ? (double) 1.17549435e-38f : 2.2250738585072014e-308);
	if (flags & FE_OVERFLOW) {
		exc |= PPC_OX;
		if (ppc.fpscr & PPC_OE) {
			r = ppc_fpAdjusted(kind, single, da, db, dc, true);
			if (kind >= PPC_FNMADD) {
				r = -r;
			}
		}
	} else if (ppc.fpscr & PPC_UE ? tiny : (flags & FE_UNDERFLOW) != 0) {
		exc |= PPC_UX;
		if (ppc.fpscr & PPC_UE) {
			r = ppc_fpAdjusted(kind, single, da, db, dc, false);
			if (kind >= PPC_FNMADD) {
				r = -r;
			}
		}
	}
	if (inexact) {
		exc |= PPC_XX;
	}
	ppc_fpException(exc);
	ppc.fpscr = (ppc.fpscr & ~(PPC_FR | PPC_FI)) | (inexact ? PPC_FI : 0) | (roundedUp ? PPC_FR : 0);
	result = ppc_b(r);
	ppc.fpr[d] = result;
	ppc_setFprf(result);
}

// frsp: frB rounded to single precision.
static void ppc_frsp(unsigned d, uint64_t b) {
	if (ppc_isNan(b)) {
		if (ppc_isSnan(b)) {
			ppc_fpException(PPC_VXSNAN);
			ppc.fpscr &= ~(PPC_FR | PPC_FI);
			if (ppc.fpscr & PPC_VE) {
				return;
			}
		}
		ppc.fpr[d] = ppc_nanSingle(b | PPC_D_QUIET);
		ppc.fpscr &= ~(PPC_FR | PPC_FI);
		ppc_setFprf(ppc.fpr[d]);
		return;
	}
	if (PPC_FP_QUICK && !(ppc.fpscr & 3)) {
		// To nearest, a zero or a value well inside single precision's normal range: the host's conversion,
		// which can't overflow or underflow.
		double const x = ppc_d(b);
		if (x == 0 || (fabs(x) > 0x1p-120 && fabs(x) < 0x1p126)) {
			volatile float const v = (float) x;
			double const f = v;
			if (ppc_fpFast && !(ppc.fpscr & PPC_XE)) {
				// Fast: FI, FR and XX left as they were (ppc_fpFastArith)
				ppc.fpr[d] = ppc_b(f);
				ppc_fastFprf(ppc.fpr[d], f == 0);
				return;
			}
			bool const inexact = f != x;
			ppc_fpException(inexact ? PPC_XX : 0);
			ppc.fpscr = (ppc.fpscr & ~(PPC_FR | PPC_FI)) | (inexact ? PPC_FI : 0) |
				(fabs(f) > fabs(x) ? PPC_FR : 0);
			ppc.fpr[d] = ppc_b(f);
			ppc_setFprf(ppc.fpr[d]);
			return;
		}
	}
	int const mode = ppc_roundModes[ppc.fpscr & 3];
	fenv_t env;
	feholdexcept(&env);
	fesetround(mode);
	volatile double vb = ppc_d(b);
	volatile float f = (float) vb;
	int const flags = fetestexcept(FE_ALL_EXCEPT);
	bool roundedUp = false;
	if ((flags & FE_INEXACT) && mode != FE_TOWARDZERO) {
		fesetround(FE_TOWARDZERO);
		volatile float t = (float) vb;
		roundedUp = f != t;
	}
	fesetenv(&env);
	double r = f;
	bool const tiny = r != 0 && fabs(r) < (double) 1.17549435e-38f;
	uint32_t exc = flags & FE_INEXACT ? PPC_XX : 0;
	if (flags & FE_OVERFLOW) {
		exc |= PPC_OX;
		if (ppc.fpscr & PPC_OE) {
			r = (double) (float) ldexp(ppc_d(b), -192);
		}
	} else if (ppc.fpscr & PPC_UE ? tiny : (flags & FE_UNDERFLOW) != 0) {
		exc |= PPC_UX;
		if (ppc.fpscr & PPC_UE) {
			r = (double) (float) ldexp(ppc_d(b), 192);
		}
	}
	ppc_fpException(exc);
	ppc.fpscr = (ppc.fpscr & ~(PPC_FR | PPC_FI)) | (flags & FE_INEXACT ? PPC_FI : 0) | (roundedUp ? PPC_FR : 0);
	ppc.fpr[d] = ppc_b(r);
	ppc_setFprf(ppc.fpr[d]);
}

// fctiw and fctiwz: frB to a 32-bit integer, in frD's low word (its high word, which the PEM leaves
// undefined, 0xfff80000 as a 750's, unless the machine says otherwise). FPRF is left as it was
// (undefined).
#ifndef PPC_FCTIW_HIGH
#define PPC_FCTIW_HIGH(v, nan) 0xfff80000u
#endif
static void ppc_fctiw(unsigned d, uint64_t b, bool towardZero) {
	uint32_t v;
	uint32_t exc = 0;
	bool inexact = false, roundedUp = false;
	if (ppc_isNan(b)) {
		exc = PPC_VXCVI | (ppc_isSnan(b) ? PPC_VXSNAN : 0);
		v = 0x80000000;
	} else if (ppc_isInf(b)) {
		exc = PPC_VXCVI;
		v = b >> 63 ? 0x80000000 : 0x7fffffff;
	} else {
		double const x = ppc_d(b);
		double i;
		switch (towardZero ? 1 : ppc.fpscr & 3) {
		case 0:   // to nearest, ties to even: the host's own rounding is to nearest outside ppc_fpArith
			i = PPC_FP_QUICK ? rint(x) : x - remainder(x, 1.0);
			break;
		case 1: i = trunc(x); break;
		case 2: i = ceil(x); break;
		default: i = floor(x); break;
		}
		if (i > 2147483647.0) {
			exc = PPC_VXCVI;
			v = 0x7fffffff;
		} else if (i < -2147483648.0) {
			exc = PPC_VXCVI;
			v = 0x80000000;
		} else {
			v = (uint32_t) (int32_t) i;
			inexact = i != x;
			roundedUp = fabs(i) > fabs(x);
		}
	}
	if (exc) {
		ppc_fpException(exc);
		ppc.fpscr &= ~(PPC_FR | PPC_FI);
		if (ppc.fpscr & PPC_VE) {
			return;
		}
	} else {
		ppc_fpException(inexact ? PPC_XX : 0);
		ppc.fpscr = (ppc.fpscr & ~(PPC_FR | PPC_FI)) | (inexact ? PPC_FI : 0) | (roundedUp ? PPC_FR : 0);
	}
	ppc.fpr[d] = (uint64_t) PPC_FCTIW_HIGH(v, ppc_isNan(b)) << 32 | v;
}

static void ppc_fcmp(unsigned crf, uint64_t a, uint64_t b, bool ordered) {
	uint32_t c;
	if (ppc_isNan(a) || ppc_isNan(b)) {
		c = 1;
		bool const snan = ppc_isSnan(a) || ppc_isSnan(b);
		uint32_t exc = snan ? PPC_VXSNAN : 0;
		if (ordered && (!snan || !(ppc.fpscr & PPC_VE))) {
			exc |= PPC_VXVC;
		}
		ppc.fpscr = (ppc.fpscr & ~0xf000u) | c << 12;
		ppc_fpException(exc);
	} else {
		double const x = ppc_d(a), y = ppc_d(b);
		c = x < y ? 8 : x > y ? 4 : 2;
		ppc.fpscr = (ppc.fpscr & ~0xf000u) | c << 12;
	}
	ppc_setCrField(crf, c);
}

// fres: a single-precision estimate of 1 / frB (here the correctly rounded one).
static void ppc_fres(unsigned d, uint64_t b) {
	if (ppc_isZero(b)) {
		ppc_fpException(PPC_ZX);
		ppc.fpscr &= ~(PPC_FR | PPC_FI);
		if (ppc.fpscr & PPC_ZE) {
			return;
		}
		ppc.fpr[d] = (b & PPC_D_SIGN) | PPC_D_EXP;
		ppc_setFprf(ppc.fpr[d]);
		return;
	}
	ppc_fpArith(PPC_FDIV, true, d, 0x3ff0000000000000u, b, 0);
}

// frsqrte: a double-precision estimate of 1 / sqrt(frB) (here the correctly rounded one).
static void ppc_frsqrte(unsigned d, uint64_t b) {
	uint64_t r;
	if (ppc_isNan(b)) {
		if (ppc_isSnan(b)) {
			ppc_fpException(PPC_VXSNAN);
			if (ppc.fpscr & PPC_VE) {
				return;
			}
		}
		r = b | PPC_D_QUIET;
	} else if (ppc_isZero(b)) {
		ppc_fpException(PPC_ZX);
		if (ppc.fpscr & PPC_ZE) {
			return;
		}
		r = (b & PPC_D_SIGN) | PPC_D_EXP;
	} else if (b >> 63) {
		ppc_fpException(PPC_VXSQRT);
		if (ppc.fpscr & PPC_VE) {
			return;
		}
		r = PPC_D_QNAN;
	} else if (ppc_isInf(b)) {
		r = 0;
	} else {
		r = ppc_b(1.0 / sqrt(ppc_d(b)));
	}
	ppc.fpscr &= ~(PPC_FR | PPC_FI);
	ppc.fpr[d] = r;
	ppc_setFprf(r);
}

// ---- Loads and stores

// lfs's conversion: a single's bits to a double's, a NaN kept as it is (not quieted).
static uint64_t ppc_singleToDouble(uint32_t w) {
	if ((w & 0x7f800000) == 0x7f800000) {
		return (uint64_t) (w & 0x80000000) << 32 | PPC_D_EXP | (uint64_t) (w & 0x7fffff) << 29;
	}
	float f;
	memcpy(&f, &w, sizeof(f));
	return ppc_b((double) f);
}

// stfs's conversion, the PEM's: no rounding, and a value too small for a single denormalized (to zero
// at the last, where the PEM leaves the result undefined).
static uint32_t ppc_doubleToSingle(uint64_t b) {
	unsigned const exp = (unsigned) (b >> 52) & 0x7ff;
	if (exp > 896 || ppc_isZero(b)) {
		return (uint32_t) (b >> 32 & 0xc0000000) | (uint32_t) (b >> 29 & 0x3fffffff);
	}
	int e = (int) exp - 1023;
	uint64_t frac = 0x8000000000000000u | (b & 0xfffffffffffffu) << 11;
	while (e < -126) {
		frac >>= 1;
		e++;
	}
	return (uint32_t) (b >> 32 & 0x80000000) | (uint32_t) (frac >> 40 & 0x7fffff);
}

static void ppc_fpLoadStoreEa(unsigned kind, uint32_t ea, bool update) {
	unsigned const rd = PPC_RD;
	switch (kind) {
	case 0: {   // lfs
		if (ea & 3) {
			ppc_alignment(ea);
		}
		ppc.fpr[rd] = ppc_singleToDouble(ppc_read32(ea));
		break;
	}
	case 1: ppc.fpr[rd] = ppc_read64(ea); break;   // lfd
	case 2:                                        // stfs
		if (ea & 3) {
			ppc_alignment(ea);
		}
		ppc_write32(ea, ppc_doubleToSingle(ppc.fpr[rd]));
		break;
	default: ppc_write64(ea, ppc.fpr[rd]); break;  // stfd
	}
	if (update) {
		ppc.gpr[PPC_RA] = ea;
	}
}

// Opcodes 48 to 55: lfs, lfsu, lfd, lfdu, stfs, stfsu, stfd, stfdu.
static void ppc_fpLoadStore(void) {
	ppc_fpAvailable();
	unsigned const o = ppc.op >> 26;
	bool const update = o & 1;
	ppc_fpLoadStoreEa((o - 48) >> 1, (update ? ppc.gpr[PPC_RA] : PPC_RA0) + PPC_SIMM, update);
}

// Their indexed forms, and stfiwx.
static void ppc_fpLoadStoreX(void) {
	ppc_fpAvailable();
	unsigned const xo = ppc.op >> 1 & 0x3ff;
	if (xo == 983) {   // stfiwx
		uint32_t const ea = PPC_RA0 + ppc.gpr[PPC_RB];
		if (ea & 3) {
			ppc_alignment(ea);
		}
		ppc_write32(ea, (uint32_t) ppc.fpr[PPC_RD]);
		return;
	}
	bool const update = (xo >> 5) & 1;   // 567, 631, 695, 759
	ppc_fpLoadStoreEa((xo - 535) >> 6, (update ? ppc.gpr[PPC_RA] : PPC_RA0) + ppc.gpr[PPC_RB], update);
}

// ---- Opcodes 59 and 63

static int ppc_fpOp59(void) {
	ppc_fpAvailable();
	uint32_t const op = ppc.op;
	unsigned const d = PPC_RD;
	uint64_t const a = ppc.fpr[PPC_RA], b = ppc.fpr[PPC_RB], c = ppc.fpr[PPC_RC];
	switch (op >> 1 & 31) {
	case 18: ppc_fpArith(PPC_FDIV, true, d, a, b, c); break;
	case 20: ppc_fpArith(PPC_FSUB, true, d, a, b, c); break;
	case 21: ppc_fpArith(PPC_FADD, true, d, a, b, c); break;
	case 24: ppc_fres(d, b); break;
	case 25: ppc_fpArith(PPC_FMUL, true, d, a, b, c); break;
	case 28: ppc_fpArith(PPC_FMSUB, true, d, a, b, c); break;
	case 29: ppc_fpArith(PPC_FMADD, true, d, a, b, c); break;
	case 30: ppc_fpArith(PPC_FNMSUB, true, d, a, b, c); break;
	case 31: ppc_fpArith(PPC_FNMADD, true, d, a, b, c); break;
	default: ppc_illegal(); break;   // fsqrts, which the 603e lacks, among them
	}
	if (op & 1) {
		ppc_cr1();
	}
	ppc_fpTrap();
	return 1;
}

// mtfsf's and mtfsfi's write of the fields in mask m: FX only as written, in field 0 (the PEM: "FPSCR[FX]
// is altered only if FM[0] = 1"), whatever exception bits go from 0 to 1; FEX and VX from the rest. Bit
// 20, reserved, stays clear.
static void ppc_mtfsFields(uint32_t m, uint32_t v) {
	m &= ~0x800u;
	ppc.fpscr = (ppc.fpscr & ~m) | (v & m);
	ppc_fpscrSummary();
}

static int ppc_fpOp63(void) {
	ppc_fpAvailable();
	uint32_t const op = ppc.op;
	unsigned const d = PPC_RD;
	uint64_t const a = ppc.fpr[PPC_RA], b = ppc.fpr[PPC_RB], c = ppc.fpr[PPC_RC];
	switch (op >> 1 & 31) {
	case 18: ppc_fpArith(PPC_FDIV, false, d, a, b, c); goto rc;
	case 20: ppc_fpArith(PPC_FSUB, false, d, a, b, c); goto rc;
	case 21: ppc_fpArith(PPC_FADD, false, d, a, b, c); goto rc;
	case 22: ppc_illegal(); return 1;   // fsqrt, which the 603e lacks
	case 23:                            // fsel
		ppc.fpr[d] = !ppc_isNan(a) && ppc_d(a) >= 0.0 ? c : b;
		goto rc;
	case 25: ppc_fpArith(PPC_FMUL, false, d, a, b, c); goto rc;
	case 26: ppc_frsqrte(d, b); goto rc;
	case 28: ppc_fpArith(PPC_FMSUB, false, d, a, b, c); goto rc;
	case 29: ppc_fpArith(PPC_FMADD, false, d, a, b, c); goto rc;
	case 30: ppc_fpArith(PPC_FNMSUB, false, d, a, b, c); goto rc;
	case 31: ppc_fpArith(PPC_FNMADD, false, d, a, b, c); goto rc;
	}
	switch (op >> 1 & 0x3ff) {
	case 0: ppc_fcmp(d >> 2, a, b, false); ppc_fpTrap(); return 1;    // fcmpu
	case 32: ppc_fcmp(d >> 2, a, b, true); ppc_fpTrap(); return 1;    // fcmpo
	case 12: ppc_frsp(d, b); goto rc;
	case 14: ppc_fctiw(d, b, false); goto rc;
	case 15: ppc_fctiw(d, b, true); goto rc;
	case 40: ppc.fpr[d] = b ^ PPC_D_SIGN; goto rc;         // fneg
	case 72: ppc.fpr[d] = b; goto rc;                      // fmr
	case 136: ppc.fpr[d] = b | PPC_D_SIGN; goto rc;        // fnabs
	case 264: ppc.fpr[d] = b & ~PPC_D_SIGN; goto rc;       // fabs
	case 583: ppc.fpr[d] = (uint64_t) PPC_MFFS_HIGH << 32 | ppc.fpscr; goto rc;   // mffs
	case 64: {                                             // mcrfs
		unsigned const s = PPC_RA >> 2;
		unsigned const shift = 28 - 4 * s;
		ppc_setCrField(d >> 2, ppc.fpscr >> shift & 15);
		ppc.fpscr &= ~((PPC_FPSCR_EXC | PPC_FX) & (0xfu << shift));
		ppc_fpscrSummary();
		ppc_fpTrap();
		return 1;
	}
	case 38: case 70: {                                    // mtfsb1, mtfsb0
		unsigned const bit = d;
		uint32_t const m = 0x80000000u >> bit;
		if (bit != 1 && bit != 2 && bit != 20) {
			if ((op >> 1 & 0x3ff) == 38) {
#if PPC_MTFSB1_FX
				ppc_fpException(m);
#else
				ppc.fpscr |= m;
				ppc_fpscrSummary();
#endif
			} else {
				ppc.fpscr &= ~m;
				ppc_fpscrSummary();
			}
		}
		goto rc;
	}
	case 134: {                                            // mtfsfi
		unsigned const shift = 28 - 4 * (d >> 2);
		ppc_mtfsFields(0xfu << shift, (op >> 12 & 15) << shift);
		goto rc;
	}
	case 711: {                                            // mtfsf
		unsigned const fm = op >> 17 & 0xff;
		uint32_t m = 0;
		for (int i = 0; i < 8; i++) {
			if (fm & (0x80 >> i)) {
				m |= 0xf0000000u >> (4 * i);
			}
		}
		ppc_mtfsFields(m, (uint32_t) b);
		goto rc;
	}
	}
	ppc_illegal();
	return 1;
rc:
	if (op & 1) {
		ppc_cr1();
	}
	ppc_fpTrap();
	return 1;
}
