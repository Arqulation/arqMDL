/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "decode.h"

#include <string.h>

// The decoder follows ppc.inc's ppc_execute, ppc_op31 and ppc_op19 case by case: what it doesn't
// mark as compiled, the exact CPU runs.

static void execute(struct Inst* in) {
	in->kind = I_EXECUTE;
	in->cost = 0;
}

static void alu(struct Inst* in, int op, int cost, bool rc) {
	in->kind = I_ALU;
	in->op = (uint8_t) op;
	in->cost = (uint8_t) cost;
	in->rc = rc;
	in->crWrite = rc;
}

static void mem(struct Inst* in, int size, bool load, bool signExtend, bool update, bool indexed) {
	in->kind = I_MEM;
	in->size = (uint8_t) size;
	in->load = load;
	in->signExtend = signExtend;
	in->update = update;
	in->indexed = indexed;
	in->cost = 1;
}

// size 4 with single for lfs and stfs, 8 for lfd and stfd, 4 alone for stfiwx.
static void fmem(struct Inst* in, int size, bool single, bool load, bool update, bool indexed) {
	in->kind = I_FMEM;
	in->size = (uint8_t) size;
	in->single = single;
	in->load = load;
	in->update = update;
	in->indexed = indexed;
	in->cost = 1;
}

// The PEM's MASK(mb, me), as ppc.inc's ppc_mask.
static uint32_t maskOf(unsigned mb, unsigned me) {
	uint32_t const m = (0xffffffffu >> mb) ^ (me == 31 ? 0 : 0xffffffffu >> (me + 1));
	return mb <= me ? m : ~m;
}

static void decode31(struct Inst* in) {
	uint32_t const op = in->opcode;
	unsigned const xo = op >> 1 & 0x3ff;
	bool const rc = op & 1;
	// The XO-form arithmetic with OE set goes to the exact CPU.
	switch (xo) {
	case 8: alu(in, ALU_SUBFC, 1, rc); return;
	case 10: alu(in, ALU_ADDC, 1, rc); return;
	case 40: alu(in, ALU_SUBF, 1, rc); return;
	case 104: alu(in, ALU_NEG, 1, rc); return;
	case 136: alu(in, ALU_SUBFE, 1, rc); return;
	case 138: alu(in, ALU_ADDE, 1, rc); return;
	case 200: alu(in, ALU_SUBFZE, 1, rc); return;
	case 202: alu(in, ALU_ADDZE, 1, rc); return;
	case 232: alu(in, ALU_SUBFME, 1, rc); return;
	case 234: alu(in, ALU_ADDME, 1, rc); return;
	case 266: alu(in, ALU_ADD, 1, rc); return;
	case 11: alu(in, ALU_MULHWU, 2, rc); return;
	case 75: alu(in, ALU_MULHW, 2, rc); return;
	case 235: alu(in, ALU_MULLW, 2, rc); return;

	case 0:
	case 32:
		in->kind = I_CMP;
		in->cost = 1;
		in->crf = in->rd >> 2;
		in->signedCmp = xo == 0;
		in->crWrite = true;
		return;

	case 24: alu(in, ALU_SLW, 1, rc); return;
	case 536: alu(in, ALU_SRW, 1, rc); return;
	case 792: execute(in); return;
	case 824: alu(in, ALU_SRAWI, 1, rc); return;
	case 26: alu(in, ALU_CNTLZW, 1, rc); return;
	case 28: alu(in, ALU_AND, 1, rc); return;
	case 60: alu(in, ALU_ANDC, 1, rc); return;
	case 124: alu(in, ALU_NOR, 1, rc); return;
	case 284: alu(in, ALU_EQV, 1, rc); return;
	case 316: alu(in, ALU_XOR, 1, rc); return;
	case 412: alu(in, ALU_ORC, 1, rc); return;
	case 444: alu(in, ALU_OR, 1, rc); return;
	case 476: alu(in, ALU_NAND, 1, rc); return;
	case 922: alu(in, ALU_EXTSH, 1, rc); return;
	case 954: alu(in, ALU_EXTSB, 1, rc); return;

	case 23: mem(in, 4, true, false, false, true); return;    // lwzx
	case 55: mem(in, 4, true, false, true, true); return;     // lwzux
	case 87: mem(in, 1, true, false, false, true); return;    // lbzx
	case 119: mem(in, 1, true, false, true, true); return;    // lbzux
	case 279: mem(in, 2, true, false, false, true); return;   // lhzx
	case 311: mem(in, 2, true, false, true, true); return;    // lhzux
	case 343: mem(in, 2, true, true, false, true); return;    // lhax
	case 375: mem(in, 2, true, true, true, true); return;     // lhaux
	case 151: mem(in, 4, false, false, false, true); return;  // stwx
	case 183: mem(in, 4, false, false, true, true); return;   // stwux
	case 215: mem(in, 1, false, false, false, true); return;  // stbx
	case 247: mem(in, 1, false, false, true, true); return;   // stbux
	case 407: mem(in, 2, false, false, false, true); return;  // sthx
	case 439: mem(in, 2, false, false, true, true); return;   // sthux

	case 534: mem(in, 4, true, false, false, true); in->reverse = true; return;   // lwbrx
	case 790: mem(in, 2, true, false, false, true); in->reverse = true; return;   // lhbrx
	case 662: mem(in, 4, false, false, false, true); in->reverse = true; return;  // stwbrx
	case 918: mem(in, 2, false, false, false, true); in->reverse = true; return;  // sthbrx
	case 535: fmem(in, 4, true, true, false, true); return;   // lfsx
	case 567: fmem(in, 4, true, true, true, true); return;    // lfsux
	case 599: fmem(in, 8, false, true, false, true); return;  // lfdx
	case 631: fmem(in, 8, false, true, true, true); return;   // lfdux
	case 663: fmem(in, 4, true, false, false, true); return;  // stfsx
	case 695: fmem(in, 4, true, false, true, true); return;   // stfsux
	case 727: fmem(in, 8, false, false, false, true); return; // stfdx
	case 759: fmem(in, 8, false, false, true, true); return;  // stfdux
	case 983: fmem(in, 4, false, false, false, true); return; // stfiwx

	case 54: case 86: case 246: case 278:                     // dcbst, dcbf, dcbtst, dcbt
	case 598: case 854:                                       // sync, eieio
		in->kind = I_NOP;
		in->cost = 1;
		return;

	case 19:
		in->kind = I_SPR;
		in->op = SPR_MFCR;
		in->cost = 1;
		return;
	case 144:
		in->kind = I_SPR;
		in->op = SPR_MTCRF;
		in->cost = 1;
		in->crWrite = true;
		in->crm = 0;
		for (int i = 0; i < 8; i++) {
			if ((op >> 12 & 0xff) & (0x80 >> i)) {
				in->crm |= 0xf0000000u >> (4 * i);
			}
		}
		return;
	case 339:
	case 467: {
		unsigned const spr = in->ra | in->rb << 5;
		bool const mf = xo == 339;
		if (spr == 1 || spr == 8 || spr == 9) {
			in->kind = I_SPR;
			in->cost = 1;
			in->op = (uint8_t) (spr == 8 ? (mf ? SPR_MFLR : SPR_MTLR)
				: spr == 9 ? (mf ? SPR_MFCTR : SPR_MTCTR) : (mf ? SPR_MFXER : SPR_MTXER));
			return;
		}
		if (mf && spr == 22) {
			in->kind = I_TIME;
			in->cost = 100;
			in->op = 2;
			return;
		}
		if (sprOffset(spr) >= 0 && (mf || (spr != 978 && spr != 979))) {
			in->kind = I_SPR;
			in->cost = 1;
			in->op = mf ? SPR_MFSPR : SPR_MTSPR;
			in->imm = spr;
			return;
		}
		execute(in);
		return;
	}
	case 371: {                                               // mftb
		unsigned const tbr = in->ra | in->rb << 5;
		if (tbr == 268 || tbr == 269) {
			in->kind = I_TIME;
			in->cost = 100;
			in->op = tbr == 269;
			return;
		}
		execute(in);
		return;
	}
	case 83:                                                  // mfmsr
		in->kind = I_SPR;
		in->cost = 1;
		in->op = SPR_MFMSR;
		return;
	case 4:                                                   // tw
		in->kind = I_TRAP;
		in->cost = 2;
		return;
	}
	execute(in);
}

static void decode19(struct Inst* in) {
	unsigned const xo = in->opcode >> 1 & 0x3ff;
	switch (xo) {
	case 0:                                                   // mcrf
	case 33: case 129: case 193: case 225: case 257: case 289: case 417: case 449:
		in->kind = I_CR;
		in->op = (uint8_t) (xo >> 5);
		in->fold = true;
		in->crWrite = true;
		return;
	case 16:
	case 528:
		in->kind = xo == 16 ? I_BCLR : I_BCCTR;
		in->cost = 1;
		in->bo = in->rd;
		in->bi = in->ra;
		in->link = in->opcode & 1;
		return;
	case 150:
		in->kind = I_ISYNC;
		in->cost = 1;
		return;
	}
	execute(in);
}

void decodeInst(struct Inst* in, uint32_t address, uint32_t opcode) {
	memset(in, 0, sizeof(*in));
	in->address = address;
	in->opcode = opcode;
	in->rd = opcode >> 21 & 31;
	in->ra = opcode >> 16 & 31;
	in->rb = opcode >> 11 & 31;
	uint32_t const simm = (uint32_t) (int32_t) (int16_t) opcode;
	uint32_t const uimm = opcode & 0xffff;
	switch (opcode >> 26) {
	case 3:                                                   // twi
		in->kind = I_TRAP;
		in->cost = 2;
		in->imm = simm;
		return;
	case 7: alu(in, ALU_MULLI, 2, false); in->imm = simm; return;
	case 8: alu(in, ALU_SUBFIC, 1, false); in->imm = simm; return;
	case 10:
	case 11:
		in->kind = I_CMP;
		in->cost = 1;
		in->crf = in->rd >> 2;
		in->signedCmp = opcode >> 26 == 11;
		in->immCmp = true;
		in->imm = in->signedCmp ? simm : uimm;
		in->crWrite = true;
		return;
	case 12: alu(in, ALU_ADDIC, 1, false); in->imm = simm; return;
	case 13: alu(in, ALU_ADDIC, 1, true); in->imm = simm; return;
	case 14: alu(in, ALU_ADDI, 1, false); in->imm = simm; return;
	case 15: alu(in, ALU_ADDIS, 1, false); in->imm = opcode << 16; return;
	case 16:
		in->kind = I_BC;
		in->bo = in->rd;
		in->bi = in->ra;
		in->link = opcode & 1;
		in->target = (uint32_t) (int32_t) (int16_t) (opcode & 0xfffc) + (opcode & 2 ? 0 : address);
		in->fold = !(in->bo & 16);
		in->cost = in->fold ? 0 : 1;
		in->selfTarget = in->target == address;
		return;
	case 18:
		in->kind = I_B;
		in->link = opcode & 1;
		in->target = ((uint32_t) ((int32_t) (opcode << 6) >> 6) & ~3u) + (opcode & 2 ? 0 : address);
		in->cost = in->target == address ? 1 : 0;
		return;
	case 19: decode19(in); return;
	case 20:
	case 21:
	case 23:
		alu(in, opcode >> 26 == 20 ? ALU_RLWIMI : opcode >> 26 == 21 ? ALU_RLWINM : ALU_RLWNM, 1, opcode & 1);
		in->mask = maskOf(opcode >> 6 & 31, opcode >> 1 & 31);
		return;
	case 24: alu(in, ALU_ORI, 1, false); in->imm = uimm; return;
	case 25: alu(in, ALU_ORIS, 1, false); in->imm = uimm << 16; return;
	case 26: alu(in, ALU_XORI, 1, false); in->imm = uimm; return;
	case 27: alu(in, ALU_XORIS, 1, false); in->imm = uimm << 16; return;
	case 28: alu(in, ALU_ANDI, 1, true); in->imm = uimm; return;
	case 29: alu(in, ALU_ANDIS, 1, true); in->imm = uimm << 16; return;
	case 31: decode31(in); return;
	case 32: mem(in, 4, true, false, false, false); break;
	case 33: mem(in, 4, true, false, true, false); break;
	case 34: mem(in, 1, true, false, false, false); break;
	case 35: mem(in, 1, true, false, true, false); break;
	case 36: mem(in, 4, false, false, false, false); break;
	case 37: mem(in, 4, false, false, true, false); break;
	case 38: mem(in, 1, false, false, false, false); break;
	case 39: mem(in, 1, false, false, true, false); break;
	case 40: mem(in, 2, true, false, false, false); break;
	case 41: mem(in, 2, true, false, true, false); break;
	case 42: mem(in, 2, true, true, false, false); break;
	case 43: mem(in, 2, true, true, true, false); break;
	case 44: mem(in, 2, false, false, false, false); break;
	case 45: mem(in, 2, false, false, true, false); break;
	case 46:                                                  // lmw
	case 47:                                                  // stmw
		in->kind = I_MULTI;
		in->load = opcode >> 26 == 46;
		in->cost = (uint8_t) (32 - in->rd);
		in->imm = simm;
		return;
	case 48: fmem(in, 4, true, true, false, false); break;    // lfs
	case 49: fmem(in, 4, true, true, true, false); break;     // lfsu
	case 50: fmem(in, 8, false, true, false, false); break;   // lfd
	case 51: fmem(in, 8, false, true, true, false); break;    // lfdu
	case 52: fmem(in, 4, true, false, false, false); break;   // stfs
	case 53: fmem(in, 4, true, false, true, false); break;    // stfsu
	case 54: fmem(in, 8, false, false, false, false); break;  // stfd
	case 55: fmem(in, 8, false, false, true, false); break;   // stfdu
	case 59:
		switch (opcode & 0x3f) {
		case 18 << 1: case 20 << 1: case 21 << 1: case 24 << 1: case 25 << 1:
		case 28 << 1: case 29 << 1: case 30 << 1: case 31 << 1:
			in->kind = I_FARITH;
			in->cost = 1;
			return;
		}
		execute(in);
		return;
	case 63:
		switch (opcode & 0x3f) {
		case 18 << 1: case 20 << 1: case 21 << 1: case 23 << 1: case 25 << 1: case 26 << 1:
		case 28 << 1: case 29 << 1: case 30 << 1: case 31 << 1:
			in->kind = I_FARITH;
			in->cost = 1;
			return;
		}
		switch (opcode & 0x7ff) {
		case 12 << 1: case 14 << 1: case 15 << 1:
		case 583 << 1: case 38 << 1: case 70 << 1: case 134 << 1: case 711 << 1:   // the FPSCR's moves
			in->kind = I_FARITH;
			in->cost = 1;
			return;
		case 0 << 1: case 32 << 1: case 64 << 1:            // fcmpu, fcmpo, mcrfs
			in->kind = I_FARITH;
			in->cost = 1;
			in->crWrite = true;
			return;
		}
		switch (opcode & 0x7ff) {
		case 40 << 1: in->op = FMOVE_FNEG; break;
		case 72 << 1: in->op = FMOVE_FMR; break;
		case 136 << 1: in->op = FMOVE_FNABS; break;
		case 264 << 1: in->op = FMOVE_FABS; break;
		default: execute(in); return;
		}
		in->kind = I_FMOVE;
		in->cost = 1;
		return;
	default: execute(in); return;
	}
	in->imm = simm;
}

// A block ends after a branch, isync (the next fetch is translated afresh), and an exception the
// exact CPU always takes (sc) or a return from one (rfi).
bool instEndsBlock(const struct Inst* in) {
	switch (in->kind) {
	case I_B:
	case I_BC:
	case I_BCLR:
	case I_BCCTR:
	case I_ISYNC:
		return true;
	case I_EXECUTE: {
		uint32_t const op = in->opcode;
		return op >> 26 == 17 || (op >> 26 == 19 && (op >> 1 & 0x3ff) == 50);
	}
	}
	return false;
}
