/* Copyright (c) 2026 Magnominus
 * SPDX-License-Identifier: GPL-2.0-or-later */

// Checks arqMDL's PowerPC (src/cpu/ppc) against qemu-ppc, on random code. MAME's PowerPC is a recompiler
// only, so the reference is qemu's user-mode emulator, which runs a Linux program for a 603e:
//
//   ppcfuzz gen SEED CASES OUT.elf     writes a big-endian PowerPC Linux program: for each case, set every
//                                      register to random values (special floating-point values among
//                                      them), run a few random user-level instructions, and write all
//                                      the registers and a scratch area to standard output
//   qemu-ppc -cpu 603e_v1.3 OUT.elf > OUT.qemu
//   ppcfuzz cmp OUT.elf OUT.qemu       runs the same program here (its system calls caught at the sc
//                                      vector) and lists each case whose registers differ
//
// qemu-ppc takes enabled floating-point exceptions (MSR[FE0] and [FE1] set), so the FPSCR's enables are
// left clear (mtfsf, mtfsfi and mtfsb1 don't write them). Cases where an instruction gave a result the
// PEM leaves undefined are skipped, as are mffs's and fctiw's high words, and FPRF after fctiw. fres
// and frsqrte aren't generated (the 603e's estimates are its own). Where qemu doesn't do what the PEM
// says, the comparison leaves it out: FR (qemu doesn't keep it), FI and FPRF's C bit after a compare
// (qemu clears FI and sets C), FI after an overflow (qemu doesn't set it), and XER's reserved bits (qemu
// keeps them); and this build sets FX as qemu does, at every exception rather than only when an
// exception bit goes from 0 to 1 (PPC_FX_EVERY) but not at mtfsb1 (PPC_MTFSB1_FX), and gives mffs's and fctiw's high words as qemu does.

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ppc.h"
#ifdef ARQMDL_PPC_JIT
#include <setjmp.h>
#include <sys/mman.h>
#include "jit.h"
#endif

// ---- Memory: one flat area, where the program is loaded

#define BASE 0x10000000u
#define MEMSIZE (64u << 20)
static uint8_t* mem;
static bool badAccess;
static bool undefinedResult;

static uint8_t* at(uint32_t a, unsigned size) {
	if (a < BASE || a - BASE + size > MEMSIZE) {
		badAccess = true;
		static uint8_t junk[8];
		return junk;
	}
	return mem + (a - BASE);
}

static uint32_t rd8(uint32_t a) { return *at(a, 1); }
static uint32_t rd16(uint32_t a) { uint8_t* p = at(a, 2); return (uint32_t) p[0] << 8 | p[1]; }
static uint32_t rd32(uint32_t a) {
	uint8_t* p = at(a, 4);
	return (uint32_t) p[0] << 24 | (uint32_t) p[1] << 16 | (uint32_t) p[2] << 8 | p[3];
}
static uint64_t rd64(uint32_t a) { return (uint64_t) rd32(a) << 32 | rd32(a + 4); }
static void wr8(uint32_t a, uint32_t v) { *at(a, 1) = (uint8_t) v; }
static void wr16(uint32_t a, uint32_t v) { uint8_t* p = at(a, 2); p[0] = (uint8_t) (v >> 8); p[1] = (uint8_t) v; }
static void wr32(uint32_t a, uint32_t v) {
	uint8_t* p = at(a, 4);
	p[0] = (uint8_t) (v >> 24); p[1] = (uint8_t) (v >> 16); p[2] = (uint8_t) (v >> 8); p[3] = (uint8_t) v;
}
static void wr64(uint32_t a, uint64_t v) { wr32(a, (uint32_t) (v >> 32)); wr32(a + 4, (uint32_t) v); }

static struct PPC ppcFuzz;
#define ppc ppcFuzz
#define PPC_FETCH(a) ((a) < 0x2000 ? 0 : rd32(a))
#define PPC_READ8(a) rd8(a)
#define PPC_READ16(a) rd16(a)
#define PPC_READ32(a) rd32(a)
#define PPC_READ64(a) rd64(a)
#define PPC_WRITE8(a, v) wr8((a), (v))
#define PPC_WRITE16(a, v) wr16((a), (v))
#define PPC_WRITE32(a, v) wr32((a), (v))
#define PPC_WRITE64(a, v) wr64((a), (v))
#define PPC_UNDEFINED() (undefinedResult = true)
#define PPC_FX_EVERY 1    // qemu sets FX at every exception
#define PPC_MTFSB1_FX 0   // but not at mtfsb1
#define PPC_MFFS_HIGH 0   // qemu's high words
#define PPC_FCTIW_HIGH(v, nan) (!(nan) && (v) >> 31 ? 0xffffffffu : 0)
#include "ppc.inc"

// ---- Random numbers

static uint64_t rngState;

static uint64_t rnd(void) {
	rngState ^= rngState >> 12;
	rngState ^= rngState << 25;
	rngState ^= rngState >> 27;
	return rngState * 0x2545f4914f6cdd1du;
}

static uint32_t rn(uint32_t n) {
	return (uint32_t) (rnd() % n);
}

// ---- Instructions

#define DF(op, rt, ra, d) ((uint32_t) (op) << 26 | (uint32_t) (rt) << 21 | (uint32_t) (ra) << 16 | ((uint32_t) (d) & 0xffff))
#define XF(op, rt, ra, rb, xo, rc) \
	((uint32_t) (op) << 26 | (uint32_t) (rt) << 21 | (uint32_t) (ra) << 16 | (uint32_t) (rb) << 11 | (uint32_t) (xo) << 1 | (uint32_t) (rc))
#define AF(op, t, a, b, c, xo, rc) \
	((uint32_t) (op) << 26 | (uint32_t) (t) << 21 | (uint32_t) (a) << 16 | (uint32_t) (b) << 11 | (uint32_t) (c) << 6 | (uint32_t) (xo) << 1 | (uint32_t) (rc))
#define MF(op, s, a, sh, mb, me, rc) \
	((uint32_t) (op) << 26 | (uint32_t) (s) << 21 | (uint32_t) (a) << 16 | (uint32_t) (sh) << 11 | (uint32_t) (mb) << 6 | (uint32_t) (me) << 1 | (uint32_t) (rc))
#define SPRF(spr) (((uint32_t) (spr) & 31) << 16 | ((uint32_t) (spr) >> 5) << 11)

static uint32_t dst(void) { return rn(31); }   // r0-r30: r31 is the data's base
static uint32_t src(void) { return rn(32); }

// A random user-level instruction; *branch set for one that may skip the next.
static uint32_t genInsn(bool* branch) {
	*branch = false;
	static const unsigned xoArith[] = { 8, 10, 40, 104, 136, 138, 200, 202, 232, 234, 266, 11, 75, 235, 459, 491 };
	static const unsigned xoLogic[] = { 28, 60, 124, 284, 316, 412, 444, 476, 24, 536, 792 };
	static const unsigned xoCr[] = { 33, 129, 193, 225, 257, 289, 417, 449 };
	static const unsigned dOps[] = { 14, 15, 12, 13, 8, 7 };
	static const unsigned dLogic[] = { 28, 29, 24, 25, 26, 27 };
	static const unsigned fA[] = { 21, 20, 25, 18, 29, 28, 31, 30, 23 };
	static const unsigned fX[] = { 40, 72, 136, 264 };
	static const unsigned bos[] = { 0, 2, 4, 8, 10, 12, 16, 18, 20 };
	unsigned const sprs[] = { 1, 8, 9 };
	unsigned const k = rn(100);
	uint32_t const sel = (uint32_t) rnd();
	if (k < 10) {
		unsigned const op = dOps[sel % 6];
		return DF(op, dst(), src(), rnd());
	}
	if (k < 15) {
		return DF(dLogic[sel % 6], src(), dst(), rnd());
	}
	if (k < 18) {   // cmpi, cmpli
		return DF(sel & 1 ? 11 : 10, rn(8) << 2, src(), rnd());
	}
	if (k < 24) {
		unsigned const op = (unsigned[]) { 20, 21, 23 }[sel % 3];
		return MF(op, src(), dst(), rn(32), rn(32), rn(32), rn(2));
	}
	if (k < 36) {
		unsigned const xo = xoArith[sel % 16];
		bool const oe = xo != 11 && xo != 75 && rn(2);
		uint32_t const rb = xo == 104 || (xo >= 200 && xo <= 234) ? 0 : src();
		return XF(31, dst(), src(), rb, (oe ? 512 : 0) + xo, rn(2));
	}
	if (k < 46) {
		return XF(31, src(), dst(), src(), xoLogic[sel % 11], rn(2));
	}
	if (k < 50) {
		unsigned const which = sel % 4;
		unsigned const xo = (unsigned[]) { 824, 26, 922, 954 }[which];
		return XF(31, src(), dst(), which == 0 ? rn(32) : 0, xo, rn(2));
	}
	if (k < 53) {   // cmp, cmpl
		return XF(31, rn(8) << 2, src(), src(), sel & 1 ? 32 : 0, 0);
	}
	if (k < 57) {
		switch (sel % 6) {
		case 0: return XF(31, dst(), 0, 0, 19, 0);                                    // mfcr
		case 1: return XF(31, src(), 0, 0, 144, 0) | rn(256) << 12;                   // mtcrf
		case 2: return XF(31, rn(8) << 2, 0, 0, 512, 0);                              // mcrxr
		case 3: return XF(31, dst(), 0, 0, 339, 0) | SPRF(sprs[rn(3)]);               // mfspr
		case 4: return XF(31, src(), 0, 0, 467, 0) | SPRF(sprs[rn(3)]);               // mtspr
		default: return XF(19, rn(8) << 2, rn(8) << 2, 0, 0, 0);                      // mcrf
		}
	}
	if (k < 61) {
		return XF(19, rn(32), rn(32), rn(32), xoCr[sel % 8], 0);
	}
	if (k < 64) {   // a branch over the next instruction
		*branch = true;
		if (sel & 1) {
			return 18u << 26 | 8 | rn(2);
		}
		return DF(16, bos[rn(9)], rn(32), 8) | rn(2);
	}
	if (k < 72) {   // loads and stores to the scratch area
		unsigned const which = sel % 11;
		unsigned const op = (unsigned[]) { 32, 34, 40, 42, 36, 38, 44, 48, 50, 52, 54 }[which];
		uint32_t const d = 0x400 + (which >= 7 ? rn(62) * 4 : rn(0xfc));
		uint32_t const r = op == 36 || op == 38 || op == 44 || op >= 48 ? src() : dst();
		return DF(op, r, 31, d);
	}
	if (k < 88) {
		unsigned const xo = fA[sel % 9];
		bool const single = xo != 23 && (rnd() & 1);
		uint32_t const fb = xo == 25 ? 0 : rn(32), fc = xo == 21 || xo == 20 || xo == 18 ? 0 : rn(32);
		return AF(single ? 59 : 63, rn(32), rn(32), fb, fc, xo, rn(2));
	}
	if (k < 92) {
		switch (sel % 4) {
		case 0: return XF(63, rn(32), 0, rn(32), fX[rn(4)], rn(2));
		case 1: {   // frsp, fctiw, fctiwz
			static const unsigned xo[] = { 12, 14, 15 };
			return XF(63, rn(32), 0, rn(32), xo[rn(3)], rn(2));
		}
		case 2: return XF(63, rn(8) << 2, rn(32), rn(32), sel & 4 ? 32 : 0, 0);    // fcmpu, fcmpo
		default: return XF(63, rn(32), 0, 0, 583, rn(2));                          // mffs
		}
	}
	switch (sel % 5) {
	case 0: return XF(63, rn(8) << 2, rn(8) << 2, 0, 64, 0);                          // mcrfs
	case 1: return XF(63, rn(32), 0, 0, 70, rn(2));                                   // mtfsb0
	case 2: {                                                                          // mtfsb1
		unsigned const bit = rn(26);   // not the enables or NI
		return XF(63, bit < 24 ? bit : bit + 6, 0, 0, 38, rn(2));
	}
	case 3: {                                                                          // mtfsfi
		unsigned const f = rn(8);
		return XF(63, f << 2, 0, 0, 134, rn(2)) | (f == 6 ? 0 : f == 7 ? rn(4) : rn(16)) << 12;
	}
	default: return XF(63, 0, 0, rn(32), 711, rn(2)) | (rn(256) & 0xfc) << 17;      // mtfsf
	}
}

static uint32_t genGpr(void) {
	switch (rn(8)) {
	case 0: return 0;
	case 1: return 0xffffffff;
	case 2: return 0x80000000 + rn(3) - 1;
	case 3: return rn(64);
	case 4: return (uint32_t) -(int32_t) rn(64);
	default: return (uint32_t) rnd();
	}
}

static uint64_t genFpr(void) {
	uint64_t const sign = rnd() & 1 ? 0x8000000000000000u : 0;
	switch (rn(16)) {
	case 0: return sign;
	case 1: return sign | 0x7ff0000000000000u;                                         // infinity
	case 2: return sign | 0x7ff8000000000000u | (rnd() & 0x7ffffffffffffu);          // QNaN
	case 3: return sign | 0x7ff0000000000000u | (rnd() & 0x7ffffffffffffu) | 1;      // SNaN
	case 4: return sign | (rnd() & 0xfffffffffffffu);                                 // denormal
	case 5: return sign | 0x3ff0000000000000u;                                        // 1
	case 6: {   // a single-precision value
		uint32_t w = (uint32_t) rnd();
		if ((w & 0x7f800000) == 0x7f800000) {
			w ^= 0x00800000;
		}
		float f;
		memcpy(&f, &w, 4);
		double d = f;
		uint64_t b;
		memcpy(&b, &d, 8);
		return b;
	}
	case 7: return sign | (uint64_t) (0x380 + rn(0x18)) << 52 | (rnd() & 0xfffffffffffffu);   // single's denormal range
	case 8: return sign | (uint64_t) (0x47e + rn(3)) << 52 | (rnd() & 0xfffffffffffffu);      // near single's overflow
	case 9: return sign | (uint64_t) (0x7fd + rn(2)) << 52 | (rnd() & 0xfffffffffffffu);      // near double's overflow
	case 10: {  // an integer, or one and a half
		double d = (double) (int32_t) genGpr() + (rnd() & 1 ? 0.5 : 0);
		uint64_t b;
		memcpy(&b, &d, 8);
		return b;
	}
	case 11: return sign | (uint64_t) (0x3fe + rn(4)) << 52 | (rnd() & 0xfffffffffffffu);
	default: return rnd();
	}
}

// ---- The program

enum { STRIDE = 0x800, OUT = 0x400, OUTSIZE = 0x298 };

static uint8_t* img;
static uint32_t imgSize;

static void put32(uint32_t a, uint32_t v) {
	uint8_t* p = img + (a - BASE);
	p[0] = (uint8_t) (v >> 24); p[1] = (uint8_t) (v >> 16); p[2] = (uint8_t) (v >> 8); p[3] = (uint8_t) v;
}

static int gen(uint64_t seed, int cases, const char* path) {
	rngState = seed * 0x9e3779b97f4a7c15u + 1;
	unsigned const maxInsns = 12;
	uint32_t const codeSize = (uint32_t) cases * 4 * (200 + maxInsns) + 0x1000;
	uint32_t const data = BASE + ((codeSize + 0xfff) & ~0xfffu);
	imgSize = data - BASE + (uint32_t) cases * STRIDE;
	img = calloc(imgSize, 1);
	uint32_t pc = BASE + 0x100;
#define EMIT(v) (put32(pc, (v)), pc += 4)
	for (int c = 0; c < cases; c++) {
		uint32_t const blk = data + (uint32_t) c * STRIDE;
		// the case's data
		for (int i = 0; i < 32; i++) {
			put32(blk + 4 * i, genGpr());
			uint64_t const f = genFpr();
			put32(blk + 0x80 + 8 * i, (uint32_t) (f >> 32));
			put32(blk + 0x84 + 8 * i, (uint32_t) f);
		}
		put32(blk + 0x180, (uint32_t) rnd());
		put32(blk + 0x184, (uint32_t) rnd() & 0xe0000000);
		put32(blk + 0x188, (uint32_t) rnd());
		put32(blk + 0x18c, rn(4) ? rn(3) : (uint32_t) rnd());
		uint32_t fpscr = rn(4);
		if (rn(2)) {
			fpscr |= (uint32_t) rnd() & 0x9ff80700;   // FX and the sticky bits
		}
		put32(blk + 0x194, fpscr);
		for (int i = 0; i < 0x100; i += 4) {
			put32(blk + OUT + i, (uint32_t) rnd());
		}
		// load the registers
		EMIT(DF(15, 31, 0, blk >> 16));
		EMIT(DF(24, 31, 31, blk & 0xffff));
		EMIT(DF(50, 0, 31, 0x190));
		EMIT(XF(63, 0, 0, 0, 711, 0) | 0xffu << 17);                  // mtfsf 0xff, f0
		for (int i = 0; i < 32; i++) {
			EMIT(DF(50, i, 31, 0x80 + 8 * i));
		}
		EMIT(DF(32, 0, 31, 0x180));
		EMIT(XF(31, 0, 0, 0, 144, 0) | 0xffu << 12);                  // mtcrf 0xff, r0
		EMIT(DF(32, 0, 31, 0x184));
		EMIT(XF(31, 0, 0, 0, 467, 0) | SPRF(1));
		EMIT(DF(32, 0, 31, 0x188));
		EMIT(XF(31, 0, 0, 0, 467, 0) | SPRF(8));
		EMIT(DF(32, 0, 31, 0x18c));
		EMIT(XF(31, 0, 0, 0, 467, 0) | SPRF(9));
		for (int i = 0; i < 31; i++) {
			EMIT(DF(32, i, 31, 4 * i));
		}
		// the instructions under test
		unsigned const n = 1 + rn(maxInsns);
		put32(blk + 0x1a0, pc);
		put32(blk + 0x1a4, n);
		for (unsigned i = 0; i < n; i++) {
			bool branch;
			uint32_t v = genInsn(&branch);
			if (branch && i == n - 1) {
				v = DF(24, 0, 0, 0);   // nop
			}
			EMIT(v);
		}
		// store them
		for (int i = 0; i < 31; i++) {
			EMIT(DF(36, i, 31, 0x500 + 4 * i));
		}
		for (int i = 0; i < 32; i++) {
			EMIT(DF(54, i, 31, 0x580 + 8 * i));
		}
		EMIT(XF(31, 0, 0, 0, 19, 0));
		EMIT(DF(36, 0, 31, 0x680));
		EMIT(XF(31, 0, 0, 0, 339, 0) | SPRF(1));
		EMIT(DF(36, 0, 31, 0x684));
		EMIT(XF(31, 0, 0, 0, 339, 0) | SPRF(8));
		EMIT(DF(36, 0, 31, 0x688));
		EMIT(XF(31, 0, 0, 0, 339, 0) | SPRF(9));
		EMIT(DF(36, 0, 31, 0x68c));
		EMIT(XF(63, 0, 0, 0, 583, 0));
		EMIT(DF(54, 0, 31, 0x690));
		EMIT(DF(14, 0, 0, 4));            // li r0, 4 (write)
		EMIT(DF(14, 3, 0, 1));            // li r3, 1
		EMIT(DF(14, 4, 31, OUT));         // addi r4, r31, OUT
		EMIT(DF(14, 5, 0, OUTSIZE));      // li r5, OUTSIZE
		EMIT(17u << 26 | 2);              // sc
	}
	EMIT(DF(14, 0, 0, 1));                // li r0, 1 (exit)
	EMIT(DF(14, 3, 0, 0));
	EMIT(17u << 26 | 2);
	if (pc > data) {
		fprintf(stderr, "code too big\n");
		return 1;
	}
	// the ELF headers
	uint8_t* h = img;
	memcpy(h, "\x7f" "ELF\x01\x02\x01", 7);
	h[16] = 0; h[17] = 2;          // ET_EXEC
	h[18] = 0; h[19] = 20;         // EM_PPC
	put32(BASE + 20, 1);
	put32(BASE + 24, BASE + 0x100);   // entry
	put32(BASE + 28, 52);             // phoff
	put32(BASE + 36, 0);
	h[40] = 0; h[41] = 52;            // ehsize
	h[42] = 0; h[43] = 32;            // phentsize
	h[44] = 0; h[45] = 1;             // phnum
	h[46] = 0; h[47] = 40;            // shentsize (qemu checks it, though there are none)
	put32(BASE + 52, 1);              // PT_LOAD
	put32(BASE + 56, 0);
	put32(BASE + 60, BASE);
	put32(BASE + 64, BASE);
	put32(BASE + 68, imgSize);
	put32(BASE + 72, imgSize);
	put32(BASE + 76, 7);              // RWX
	put32(BASE + 80, 0x10000);
	FILE* f = fopen(path, "wb");
	if (!f || fwrite(img, 1, imgSize, f) != imgSize) {
		fprintf(stderr, "can't write %s\n", path);
		return 1;
	}
	fclose(f);
	return 0;
}

// ---- Running it here, and comparing

static uint8_t* readAll(const char* path, long* size) {
	FILE* f = fopen(path, "rb");
	if (!f) {
		return NULL;
	}
	fseek(f, 0, SEEK_END);
	*size = ftell(f);
	fseek(f, 0, SEEK_SET);
	uint8_t* p = malloc((size_t) *size + 1);
	if (fread(p, 1, (size_t) *size, f) != (size_t) *size) {
		*size = 0;
	}
	fclose(f);
	return p;
}

static uint32_t be32(const uint8_t* p) {
	return (uint32_t) p[0] << 24 | (uint32_t) p[1] << 16 | (uint32_t) p[2] << 8 | p[3];
}

static void wr32n(uint8_t* p, uint32_t v) {
	p[0] = (uint8_t) (v >> 24); p[1] = (uint8_t) (v >> 16); p[2] = (uint8_t) (v >> 8); p[3] = (uint8_t) v;
}

static uint64_t be64(const uint8_t* p) {
	return (uint64_t) be32(p) << 32 | be32(p + 4);
}

// Compares one case's output (ours, qemu's); prints what differs. Returns whether they're the same.
static bool compareCase(int c, uint32_t blk, const uint8_t* a, const uint8_t* b, uint32_t fpscrMask) {
	bool same = true;
	char buf[4096];
	int len = 0;
#define NOTE(...) (len += snprintf(buf + len, sizeof(buf) - (size_t) len, __VA_ARGS__), same = false)
	for (int i = 0; i < 0x100; i++) {
		if (a[i] != b[i]) {
			NOTE("  scratch +%02x: %02x qemu %02x\n", i, a[i], b[i]);
			break;
		}
	}
	for (int i = 0; i < 31; i++) {
		uint32_t const x = be32(a + 0x100 + 4 * i), y = be32(b + 0x100 + 4 * i);
		if (x != y) {
			NOTE("  r%d: %08x qemu %08x (was %08x)\n", i, x, y, rd32(blk + 4 * i));
		}
	}
	for (int i = 0; i < 32; i++) {
		uint64_t const x = be64(a + 0x180 + 8 * i), y = be64(b + 0x180 + 8 * i);
		if (x != y) {
			NOTE("  f%d: %016llx qemu %016llx (was %016llx)\n", i, (unsigned long long) x, (unsigned long long) y,
			     (unsigned long long) rd64(blk + 0x80 + 8 * i));
		}
	}
	static const char* const names[] = { "cr", "xer", "lr", "ctr" };
	for (int i = 0; i < 4; i++) {
		uint32_t const x = be32(a + 0x280 + 4 * i), y = be32(b + 0x280 + 4 * i);
		if (x != y) {
			NOTE("  %s: %08x qemu %08x (was %08x)\n", names[i], x, y, rd32(blk + 0x180 + 4 * i));
		}
	}
	uint32_t const fx = be32(a + 0x294) & fpscrMask, fy = be32(b + 0x294) & fpscrMask;
	// an overflow sets FI (the PEM's table 3-14), which qemu doesn't
	// and a multiply-add's VXSNAN with VXIMZ (the PEM's 3.3.6 allows both; qemu sets VXIMZ alone)
	if (fx != fy && !((fx ^ fy) == PPC_FI && (fx & PPC_FI) && (fx & PPC_OX)) &&
	    !((fx ^ fy) == PPC_VXSNAN && (fx & PPC_VXSNAN) && (fx & fy & PPC_VXIMZ))) {
		NOTE("  fpscr: %08x qemu %08x (was %08x)\n", fx, fy, rd32(blk + 0x194));
	}
	if (!same) {
		printf("case %d:", c);
		uint32_t const code = rd32(blk + 0x1a0), n = rd32(blk + 0x1a4);
		for (uint32_t i = 0; i < n; i++) {
			printf(" %08x", rd32(code + 4 * i));
		}
		printf("\n%s", buf);
	}
	return same;
}

static int cmp(const char* elfPath, const char* qemuPath) {
	long elfSize, qSize;
	uint8_t* elf = readAll(elfPath, &elfSize);
	uint8_t* q = readAll(qemuPath, &qSize);
	if (!elf || !q) {
		fprintf(stderr, "can't read %s or %s\n", elfPath, qemuPath);
		return 2;
	}
	mem = calloc(MEMSIZE, 1);
	memcpy(mem, elf, (size_t) elfSize);
	ppcPower(PPC_PVR_603E, 4);
	ppc.msr = PPC_MSR_FP | PPC_MSR_PR | PPC_MSR_ME;
	ppc.pc = be32(elf + 24);
	int cases = 0, differ = 0, skipped = 0;
	long qpos = 0;
	uint8_t out[OUTSIZE];
	for (;;) {
		ppcRun(1);
		if (ppc.pc >= 0x2000) {
			continue;
		}
		if (ppc.pc != PPC_EXC_SC) {
			printf("case %d: exception %04x at %08x (op %08x)\n", cases, ppc.pc, ppc.srr0, rd32(ppc.srr0));
			differ++;
			ppc_setMsr(ppc.srr1);
			ppc.pc = ppc.srr0 + 4;
			continue;
		}
		ppc_setMsr(ppc.srr1);
		ppc.pc = ppc.srr0;
		if (ppc.gpr[0] == 1) {
			break;
		}
		uint32_t const addr = ppc.gpr[4];
		for (int i = 0; i < OUTSIZE; i++) {
			out[i] = (uint8_t) rd8(addr + (uint32_t) i);
		}
		if (qpos + OUTSIZE > qSize) {
			printf("qemu's output ends at case %d\n", cases);
			return 1;
		}
		// the high words the PEM leaves undefined: mffs's (in f0 here, from the end) and fctiw's
		memcpy(out + 0x290, q + qpos + 0x290, 4);
		uint32_t const blk = addr - OUT;
		uint32_t const code = rd32(blk + 0x1a0), n = rd32(blk + 0x1a4);
		bool skip = undefinedResult || badAccess;
		// mffs's results hold FR, which qemu doesn't keep: a case that goes on to compute with one (or store
		// it) can't be compared
		uint32_t fromMffs = 0;
		for (uint32_t i = 0; i < n; i++) {
			uint32_t const op = rd32(code + 4 * i), primary = op >> 26, xo = op >> 1 & 0x3ff;
			uint32_t const t = op >> 21 & 31, a = op >> 16 & 31, b = op >> 11 & 31, c = op >> 6 & 31;
			if (primary == 63 && xo == 583) {
				fromMffs |= 1u << t;
			} else if (primary == 59 || primary == 63) {
				if (fromMffs >> a & 1 || fromMffs >> b & 1 || fromMffs >> c & 1) {
					skip = true;
				}
				fromMffs &= ~(1u << t);
			} else if ((primary >= 52 && primary <= 55) ||
			           (primary == 31 && (xo == 663 || xo == 695 || xo == 727 || xo == 759 || xo == 983))) {
				skip |= fromMffs >> t & 1;
			} else if (primary >= 48 && primary <= 51) {
				fromMffs &= ~(1u << t);
			}
		}
		uint32_t fpscrMask = ~(uint32_t) PPC_FR;
		uint32_t crMask = ~0u;
		for (uint32_t i = 0; i < n; i++) {
			uint32_t const op = rd32(code + 4 * i);
			unsigned const xo = op >> 1 & 0x3ff;
			if (op >> 26 == 63 && (xo == 14 || xo == 15)) {   // fctiw: FPRF undefined
				fpscrMask &= ~(uint32_t) PPC_FPRF;
			} else if (op >> 26 == 63 && (xo == 0 || xo == 32)) {   // fcmpu, fcmpo: qemu clears FI and sets
				fpscrMask &= ~(uint32_t) (PPC_FI | 0x10000u);   // FPRF's C bit at VXSNAN or VXVC
			}
		}
		uint8_t qn[OUTSIZE];
		memcpy(qn, q + qpos, OUTSIZE);
		for (uint32_t i = 0; i < n; i++) {
			uint32_t const op = rd32(code + 4 * i);
			unsigned const xo = op >> 1 & 0x3ff;
			if (op >> 26 == 31 && xo == 339 && (op >> 16 & 31) == 1) {   // mfxer: XER's reserved bits
				unsigned const r = op >> 21 & 31;
				wr32n(out + 0x100 + 4 * r, be32(out + 0x100 + 4 * r) & 0xe000007fu);
				wr32n(qn + 0x100 + 4 * r, be32(qn + 0x100 + 4 * r) & 0xe000007fu);
			}
			if (op >> 26 != 63) {
				continue;
			}
			if (xo == 583) {       // mffs: the FPSCR's bits left out, in the register
				unsigned const f = op >> 21 & 31;
				wr32n(out + 0x184 + 8 * f, be32(out + 0x184 + 8 * f) & fpscrMask);
				wr32n(qn + 0x184 + 8 * f, be32(qn + 0x184 + 8 * f) & fpscrMask);
			} else if (xo == 64) {        // mcrfs: the FPSCR's bits left out, in the CR
				uint32_t const f = fpscrMask >> (28 - 4 * (op >> 18 & 7)) & 15;
				crMask &= ~((~f & 15u) << (28 - 4 * (op >> 23 & 7)));
				// (and a case that goes on to read the CR can't be compared)
				for (uint32_t j = i + 1; j < n && f != 15; j++) {
					uint32_t const o = rd32(code + 4 * j);
					if (o >> 26 == 16 || o >> 26 == 19 || (o >> 26 == 31 && (o >> 1 & 0x3ff) == 19)) {
						skip = true;
					}
				}
			}
		}
		// left out of both: the CR's bits mcrfs copied from them, XER's reserved bits
		wr32n(out + 0x280, be32(out + 0x280) & crMask);
		wr32n(qn + 0x280, be32(qn + 0x280) & crMask);
		wr32n(out + 0x284, be32(out + 0x284) & 0xe000007fu);
		wr32n(qn + 0x284, be32(qn + 0x284) & 0xe000007fu);
		if (skip) {
			skipped++;
		} else if (!compareCase(cases, blk, out, qn, fpscrMask)) {
			differ++;
		}
		qpos += OUTSIZE;
		cases++;
		undefinedResult = badAccess = false;
	}
	printf("%d cases, %d differ, %d skipped (undefined or uncomparable results)\n", cases, differ, skipped);
	return differ != 0;
}

#ifdef ARQMDL_PPC_JIT
// ---- ppcfuzz jit OUT.elf: the same program run by the exact CPU and by the recompiler, every case's
// output and the CPU's counts at each system call compared. The program's memory is given to the
// recompiler as its "ROM" (loads compiled, stores through the exact CPU), and a run stops at each
// exception, as cmp's loop does.

static struct Jit* fuzzJit;

static void stopAtVector(void) {
	if (ppc.pc < 0x2000) {
		ppc.icount = 0;
	}
}

static void fuzzFpExecute(uint32_t op) {
	ppc.op = op;
	if (op >> 26 == 59) {
		ppc_fpOp59();
	} else {
		ppc_fpOp63();
	}
}

static bool fuzzStep(void) {
	if (setjmp(ppc_jmp)) {
		ppc.insn++;
		ppc.cycles++;
		ppc.icount--;
		stopAtVector();
		return true;
	}
	ppcStep();
	stopAtVector();
	return false;
}

static bool fuzzAccess(int kind, uint32_t ea, uint64_t* value) {
	if (setjmp(ppc_jmp)) {
		ppc.insn++;
		ppc.cycles++;
		ppc.icount--;
		stopAtVector();
		return true;
	}
	switch (kind) {
	case MEM_LOAD32: *value = ppc_read32(ea); break;
	case MEM_LOAD16: *value = ppc_read16(ea); break;
	case MEM_LOADS16: *value = (uint32_t) (int32_t) (int16_t) ppc_read16(ea); break;
	case MEM_LOAD8: *value = ppc_read8(ea); break;
	case MEM_LOAD64: *value = ppc_read64(ea); break;
	case MEM_STORE32: ppc_write32(ea, (uint32_t) *value); break;
	case MEM_STORE16: ppc_write16(ea, (uint32_t) *value); break;
	case MEM_STORE64: ppc_write64(ea, *value); break;
	default: ppc_write8(ea, (uint32_t) *value); break;
	}
	return false;
}

static void fuzzPhysAccess(int kind, uint32_t pa, uint64_t* value) {
	switch (kind) {
	case MEM_LOAD32: *value = PPC_READ32(pa); break;
	case MEM_LOAD16: *value = PPC_READ16(pa); break;
	case MEM_LOADS16: *value = (uint32_t) (int32_t) (int16_t) PPC_READ16(pa); break;
	case MEM_LOAD8: *value = PPC_READ8(pa); break;
	case MEM_LOAD64: *value = PPC_READ64(pa); break;
	case MEM_STORE32: PPC_WRITE32(pa, (uint32_t) *value); break;
	case MEM_STORE16: PPC_WRITE16(pa, (uint16_t) *value); break;
	case MEM_STORE64: PPC_WRITE64(pa, *value); break;
	default: PPC_WRITE8(pa, (uint8_t) *value); break;
	}
}

struct CaseResult {
	uint8_t out[OUTSIZE];
	uint64_t cycles;
	uint32_t insn, crInsn, pc, skip;
};

// Runs the loaded program to its end; returns the number of cases, their results in *results.
static int runProgram(const uint8_t* elf, long elfSize, bool useJit, struct CaseResult** results) {
	memset(mem, 0, MEMSIZE);
	memcpy(mem, elf, (size_t) elfSize);
	ppcPower(PPC_PVR_603E, 4);
	ppc.msr = PPC_MSR_FP | PPC_MSR_PR | PPC_MSR_ME;
	ppc.pc = be32(elf + 24);
	undefinedResult = badAccess = false;
	if (useJit) {
		static uint8_t noRam[4];
		fuzzJit = jitInit(&(struct PpcBoard) {
			.cpu = &ppc, .ram = noRam, .ramSize = sizeof(noRam), .rom = mem, .romBase = BASE,
			.step = fuzzStep, .fpExecute = fuzzFpExecute, .access = fuzzAccess, .physAccess = fuzzPhysAccess, .frame = &(uint64_t) { 0 },
			.fpFast = &ppc_fpFast,
		});
		if (!fuzzJit) {
			return -1;
		}
	}
	int cases = 0, cap = 0;
	*results = NULL;
	for (int guard = 0; guard < 100000000; guard++) {
		if (useJit) {
			ppc.icount = 1000;
			jitRunLoop(fuzzJit);
		} else {
			ppcRun(1);
		}
		if (ppc.pc >= 0x2000) {
			continue;
		}
		if (ppc.pc != PPC_EXC_SC) {
			ppc_setMsr(ppc.srr1);
			ppc.pc = ppc.srr0 + 4;
			continue;
		}
		ppc_setMsr(ppc.srr1);
		ppc.pc = ppc.srr0;
		if (ppc.gpr[0] == 1) {
			break;
		}
		if (cases == cap) {
			cap = cap ? cap * 2 : 1024;
			*results = realloc(*results, (size_t) cap * sizeof(**results));
		}
		struct CaseResult* r = &(*results)[cases++];
		for (int i = 0; i < OUTSIZE; i++) {
			r->out[i] = (uint8_t) rd8(ppc.gpr[4] + (uint32_t) i);
		}
		r->cycles = ppc.cycles;
		r->insn = ppc.insn;
		r->crInsn = ppc.crInsn;
		r->pc = ppc.pc;
		r->skip = undefinedResult || badAccess;
		undefinedResult = badAccess = false;
	}
	if (useJit) {
		jitDeinit(fuzzJit);
		fuzzJit = NULL;
	}
	return cases;
}

static int jitCompare(const char* elfPath) {
	long elfSize;
	uint8_t* elf = readAll(elfPath, &elfSize);
	if (!elf) {
		fprintf(stderr, "can't read %s\n", elfPath);
		return 2;
	}
	// The whole address space from BASE up, so that compiled loads past the program read zeros.
	mem = mmap(NULL, 0x100000000ull - BASE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
	if (mem == MAP_FAILED) {
		return 2;
	}
	// PPCFUZZ_FPFAST=1: both with the boards' fast floating point (ppcfpu.inc's ppc_fpFast), which the
	// recompiler then compiles with the host's
	ppc_fpFast = getenv("PPCFUZZ_FPFAST") && !strcmp(getenv("PPCFUZZ_FPFAST"), "1");
	struct CaseResult *a, *b;
	int const n = runProgram(elf, elfSize, false, &a);
	int const m = runProgram(elf, elfSize, true, &b);
	if (m < 0) {
		fprintf(stderr, "no recompiler\n");
		return 2;
	}
	int differ = 0, skipped = 0;
	for (int c = 0; c < n && c < m; c++) {
		if (a[c].skip) {
			skipped++;
			continue;
		}
		bool const same = !memcmp(a[c].out, b[c].out, OUTSIZE) && a[c].cycles == b[c].cycles &&
			a[c].insn == b[c].insn && a[c].crInsn == b[c].crInsn && a[c].pc == b[c].pc;
		if (!same) {
			if (differ < 20) {
				printf("case %d: cycles %llu/%llu insn %u/%u crInsn %u/%u pc %08x/%08x", c,
					(unsigned long long) a[c].cycles, (unsigned long long) b[c].cycles, a[c].insn, b[c].insn,
					a[c].crInsn, b[c].crInsn, a[c].pc, b[c].pc);
				for (int i = 0; i < OUTSIZE; i++) {
					if (a[c].out[i] != b[c].out[i]) {
						printf(" out+%03x %02x/%02x", i, a[c].out[i], b[c].out[i]);
						break;
					}
				}
				printf("\n");
			}
			differ++;
		}
	}
	if (n != m) {
		printf("case counts differ: %d exact, %d recompiled\n", n, m);
		differ++;
	}
	printf("%d cases, %d differ, %d skipped (bad accesses or undefined results)\n", n, differ, skipped);
	return differ != 0;
}
#endif

int main(int argc, char** argv) {
	if (argc == 5 && !strcmp(argv[1], "gen")) {
		return gen(strtoull(argv[2], NULL, 0), atoi(argv[3]), argv[4]);
	}
	if (argc == 4 && !strcmp(argv[1], "cmp")) {
		return cmp(argv[2], argv[3]);
	}
#ifdef ARQMDL_PPC_JIT
	if (argc == 3 && !strcmp(argv[1], "jit")) {
		return jitCompare(argv[2]);
	}
#endif
	fprintf(stderr, "usage: ppcfuzz gen SEED CASES OUT.elf | ppcfuzz cmp OUT.elf OUT.qemu\n");
	return 2;
}
