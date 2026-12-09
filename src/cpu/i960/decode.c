/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "decode.h"

#include <string.h>

// i960 instructions decoded into struct Inst (decode.h) for the recompiler. Each case here is the exact
// CPU's (i960.inc, MAME's) in what it reads, writes and counts; an instruction or a field it doesn't
// follow is left to the exact CPU (I_EXECUTE), so compiled code only ever does what the exact CPU does.

static uint32_t sext(uint32_t value, int bits) {
	uint32_t const sign = 1u << (bits - 1);
	value &= (sign << 1) - 1;
	return (value ^ sign) - sign;
}

static uint32_t bit(int reg) {
	return 1u << reg;
}

// What the exact CPU runs itself: it may read or write any register and the condition code.
static void execute(struct Inst* in) {
	in->kind = I_EXECUTE;
	in->cost = 0;
	in->regReads = ~0u;
	in->regWrites = ~0u;
	in->ccRead = true;
	in->ccWrite = true;
}

// The REG format's two sources (i960_get_1_ri, i960_get_2_ri) and its destination.
static void regOperands(struct Inst* in, uint32_t opcode) {
	in->src1 = opcode & 0x1f;
	in->lit1 = (opcode & 0x800) != 0;
	in->src2 = (opcode >> 14) & 0x1f;
	in->lit2 = (opcode & 0x1000) != 0;
	in->dst = (opcode >> 19) & 0x1f;
	if (!in->lit1) {
		in->regReads |= bit(in->src1);
	}
	if (!in->lit2) {
		in->regReads |= bit(in->src2);
	}
}

static void decodeReg(struct Inst* in, uint32_t opcode) {
	unsigned const op = (opcode >> 24) << 4 | ((opcode >> 7) & 0xf);
	bool const litDst = (opcode & 0x2000) != 0;
	in->op = (uint16_t) op;
	switch (op) {
	case REG_NOTBIT:
	case REG_SETBIT:
	case REG_CLRBIT:
	case REG_NAND:
	case REG_ALTERBIT:
		in->cost = 2;
		break;
	case REG_AND:
	case REG_ANDNOT:
	case REG_NOTAND:
	case REG_XOR:
	case REG_OR:
	case REG_NOR:
	case REG_XNOR:
	case REG_NOT:
	case REG_ORNOT:
	case REG_NOTOR:
	case REG_ADDO:
	case REG_ADDI:
	case REG_SUBO:
	case REG_SUBI:
	case REG_SHRO:
	case REG_SHRDI:
	case REG_SHRI:
	case REG_SHLO:
	case REG_ROTATE:
	case REG_SHLI:
	case REG_CMPO:
	case REG_CMPI:
	case REG_CONCMPO:
	case REG_CONCMPI:
		in->cost = 1;
		break;
	case 0x5cc:
	case 0x5dc:
	case 0x5ec:
	case 0x5fc: {
		// mov, movl, movt, movq
		int const n = (int) (op >> 4) - 0x5c + 1;
		bool const lit = (opcode & 0x800) != 0;
		uint32_t const src = opcode & 0x1f;
		uint32_t const dst = (opcode >> 19) & (n == 1 ? 0x1f : n == 2 ? 0x1e : 0x1c);
		if (n == 1 && litDst) {
			execute(in);  // MAME stops the machine
			return;
		}
		if (!lit && ((src != dst && src < dst + (uint32_t) n && dst < src + (uint32_t) n) || src + (uint32_t) n > 0x20)) {
			execute(in);  // registers that overlap, or past g15: MAME's undefined copies, as the exact CPU makes them
			return;
		}
		in->kind = I_MOV;
		in->cost = (uint8_t) (n == 1 ? 2 : n);
		in->regs = (uint8_t) n;
		in->dst = (uint8_t) dst;
		in->src1 = (uint8_t) src;
		in->lit1 = lit;
		for (int i = 0; i < n; i++) {
			in->regWrites |= bit((int) dst + i);
			if (!lit) {
				in->regReads |= bit((int) src + i);
			}
		}
		return;
	}
	default:
		execute(in);
		return;
	}
	in->kind = I_ALU;
	regOperands(in, opcode);
	bool const compare = op == REG_CMPO || op == REG_CMPI || op == REG_CONCMPO || op == REG_CONCMPI;
	if (compare) {
		in->ccWrite = true;
		in->ccRead = op == REG_CONCMPO || op == REG_CONCMPI;
		return;
	}
	if (litDst) {
		execute(in);  // a literal destination: MAME stops the machine
		return;
	}
	in->regWrites = bit(in->dst);
	in->ccRead = op == REG_ALTERBIT;
}

static void decodeCobr(struct Inst* in, uint32_t opcode) {
	unsigned const op = opcode >> 24;
	if (op <= 0x27) {
		// test<cc>
		in->kind = I_TEST;
		in->cost = 1;
		in->mask = (uint8_t) (op & 7);
		in->dst = (opcode >> 19) & 0x1f;
		in->regWrites = bit(in->dst);
		in->ccRead = true;
		return;
	}
	if (op < 0x30 || op == 0x38 || op == 0x3f) {
		execute(in);
		return;
	}
	in->kind = I_COBR;
	in->cost = 4;
	in->src1 = (opcode >> 19) & 0x1f;
	in->lit1 = (opcode & 0x2000) != 0;
	in->src2 = (opcode >> 14) & 0x1f;
	if (!in->lit1) {
		in->regReads |= bit(in->src1);
	}
	in->regReads |= bit(in->src2);
	in->ccWrite = true;
	// The exact CPU's IP (address + 4) plus i960_get_disp_s; the compares' branch (i960_bxx_s) then drops
	// the low two bits, bbc's and bbs's don't.
	uint32_t const target = in->address + sext(opcode, 13);
	if (op == 0x30 || op == 0x37) {
		in->bitSet = op == 0x37;
		in->target = target;
		in->mask = 2;
	} else {
		in->signedCmp = op >= 0x38;
		in->mask = (uint8_t) (op & 7);
		in->target = target & ~3u;
	}
}

static void decodeCtrl(struct Inst* in, uint32_t opcode) {
	unsigned const op = opcode >> 24;
	// The exact CPU's IP (address + 4) plus i960_get_disp.
	uint32_t const target = in->address + sext(opcode, 24);
	switch (op) {
	case 0x08:  // b
		in->kind = I_B;
		in->cost = 1;
		in->mask = 8;
		in->target = target;
		return;
	case 0x0b:  // bal
		in->kind = I_B;
		in->cost = 5;
		in->mask = 8;
		in->target = target;
		in->link = true;
		in->dst = 0x1e;
		in->regWrites = bit(0x1e);
		return;
	case 0x10:  // bno
		in->kind = I_B;
		in->cost = 1;
		in->mask = 0;
		in->target = target;
		in->ccRead = true;
		return;
	case 0x11:
	case 0x12:
	case 0x13:
	case 0x14:
	case 0x15:
	case 0x16:
	case 0x17:  // bg, be, bge, bl, bne, ble, bo: i960_bxx drops the low two bits
		in->kind = I_B;
		in->cost = 1;
		in->mask = (uint8_t) (op & 7);
		in->target = target & ~3u;
		in->ccRead = true;
		return;
	default:
		execute(in);  // call, ret, the faults
		return;
	}
}

static void decodeMem(struct Inst* in, uint32_t opcode, uint32_t next) {
	unsigned const op = opcode >> 24;
	static const struct {
		uint8_t cost, size, regs;
		bool load, signExtend;
	} ops[256] = {
		[MEM_LDOB] = {4, 1, 1, true, false},
		[MEM_STOB] = {2, 1, 1, false, false},
		[MEM_BX] = {3, 0, 0, false, false},
		[MEM_BALX] = {5, 0, 0, false, false},
		[MEM_LDOS] = {4, 2, 1, true, false},
		[MEM_STOS] = {2, 2, 1, false, false},
		[MEM_LDA] = {1, 0, 0, false, false},
		[MEM_LD] = {4, 4, 1, true, false},
		[MEM_ST] = {2, 4, 1, false, false},
		[MEM_LDL] = {5, 4, 2, true, false},
		[MEM_STL] = {3, 4, 2, false, false},
		[MEM_LDT] = {6, 4, 3, true, false},
		[MEM_STT] = {4, 4, 3, false, false},
		[MEM_LDQ] = {7, 4, 4, true, false},
		[MEM_STQ] = {5, 4, 4, false, false},
		[MEM_LDIB] = {4, 1, 1, true, true},
		[MEM_STIB] = {2, 1, 1, false, false},
		[MEM_LDIS] = {4, 2, 1, true, true},
		[MEM_STIS] = {2, 2, 1, false, false},
	};
	// A MEMB instruction with a displacement takes two words, whatever it does (callx among them).
	unsigned const membMode = (opcode >> 10) & 0xf;
	if ((opcode & 0x1000) && (membMode == 0x5 || membMode >= 0xc)) {
		in->words = 2;
		in->word2 = next;
	}
	if (!ops[op].cost) {
		execute(in);  // callx, and what MAME's doesn't have
		return;
	}
	in->abase = (opcode >> 14) & 0x1f;
	in->index = opcode & 0x1f;
	in->scale = (opcode >> 7) & 7;
	if (!(opcode & 0x1000)) {
		in->disp = opcode & 0x1fff;
		in->mode = (opcode & 0x2000) ? ADDR_ABASE_OFFSET : ADDR_OFFSET;
	} else {
		switch ((opcode >> 10) & 0xf) {
		case 0x4:
			in->mode = ADDR_ABASE;
			break;
		case 0x5:
			in->mode = ADDR_IP_DISP;
			in->disp = next + in->address + 8;
			break;
		case 0x7:
			in->mode = ADDR_ABASE_INDEX;
			break;
		case 0xc:
			in->mode = ADDR_DISP;
			break;
		case 0xd:
			in->mode = ADDR_ABASE_DISP;
			break;
		case 0xe:
			in->mode = ADDR_INDEX_DISP;
			break;
		case 0xf:
			in->mode = ADDR_ABASE_INDEX_DISP;
			break;
		default:
			execute(in);  // MAME stops the machine
			return;
		}
		if (in->words == 2 && in->mode != ADDR_IP_DISP) {
			in->disp = next;
		}
	}
	if (in->mode == ADDR_ABASE_OFFSET || in->mode == ADDR_ABASE || in->mode == ADDR_ABASE_INDEX || in->mode == ADDR_ABASE_DISP || in->mode == ADDR_ABASE_INDEX_DISP) {
		in->regReads |= bit(in->abase);
	}
	if (in->mode == ADDR_ABASE_INDEX || in->mode == ADDR_INDEX_DISP || in->mode == ADDR_ABASE_INDEX_DISP) {
		in->regReads |= bit(in->index);
	}
	in->op = (uint16_t) op;
	in->cost = ops[op].cost;
	in->size = ops[op].size;
	in->regs = ops[op].regs;
	in->load = ops[op].load;
	in->signExtend = ops[op].signExtend;
	in->dst = (uint8_t) ((opcode >> 19) & (in->regs == 2 ? 0x1e : in->regs > 2 ? 0x1c : 0x1f));
	if (op == MEM_BX) {
		in->kind = I_BX;
		return;
	}
	if (op == MEM_BALX) {
		in->kind = I_BX;
		in->link = true;
		in->regWrites = bit(in->dst);
		return;
	}
	in->kind = I_MEM;
	if (op == MEM_LDA) {
		in->regWrites = bit(in->dst);
		return;
	}
	for (int i = 0; i < in->regs; i++) {
		if (in->load) {
			in->regWrites |= bit(in->dst + i);
		} else {
			in->regReads |= bit(in->dst + i);
		}
	}
}

void decodeInst(struct Inst* in, uint32_t address, uint32_t opcode, uint32_t next) {
	memset(in, 0, sizeof(*in));
	in->address = address;
	in->opcode = opcode;
	in->words = 1;
	unsigned const op = opcode >> 24;
	if (op < 0x20) {
		decodeCtrl(in, opcode);
	} else if (op < 0x40) {
		decodeCobr(in, opcode);
	} else if (op < 0x80) {
		decodeReg(in, opcode);
	} else {
		decodeMem(in, opcode, next);
	}
}

bool instEndsBlock(const struct Inst* in) {
	switch (in->kind) {
	case I_B:
	case I_COBR:
	case I_BX:
		return true;
	case I_EXECUTE: {
		// call, ret and callx always go elsewhere; calls (0x660) too.
		unsigned const op = in->opcode >> 24;
		return op == 0x09 || op == 0x0a || op == 0x86 || (op == 0x66 && ((in->opcode >> 7) & 0xf) == 0);
	}
	default:
		return false;
	}
}
