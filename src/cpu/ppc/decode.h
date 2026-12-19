/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQMDL_PPC_DECODE_H
#define ARQMDL_PPC_DECODE_H

#include <stdbool.h>
#include <stdint.h>

// (The i960's decoder, in the same program, has these names too.)
#define decodeInst ppcDecodeInst
#define instEndsBlock ppcInstEndsBlock

// What a PowerPC instruction is after decoding, for the recompiler (laid out as arqGBA's decode.h).
// The exact CPU (ppc.inc) decodes for itself as it runs; this decoder follows it instruction by
// instruction, and gives any instruction whose every case it doesn't reproduce to the exact CPU
// (I_EXECUTE).
enum InstKind {
	// Integer work on registers and immediates: enum AluOp.
	I_ALU,
	// cmp, cmpl, cmpi, cmpli: a CR field from a comparison.
	I_CMP,
	// The CR's logical instructions (crand and the rest) and mcrf.
	I_CR,
	// mfspr and mtspr of LR, CTR and XER; mfcr; mtcrf.
	I_SPR,
	// Integer loads and stores of a byte, halfword or word.
	I_MEM,
	// b, ba, bl, bla.
	I_B,
	// bc and its forms.
	I_BC,
	// bclr and bcctr: a branch to LR or CTR.
	I_BCLR,
	I_BCCTR,
	// Floating-point loads and stores (lfs, lfd, stfs, stfd, their u and x forms, stfiwx), which
	// leave to the exact CPU where MSR[FP] is clear, the address is misaligned (or a double's is
	// not on 8 bytes), or stfs's value would denormalize.
	I_FMEM,
	// fmr, fneg, fabs and fnabs without Rc.
	I_FMOVE,
	// Floating-point arithmetic without Rc (the add, subtract, multiply, divide and multiply-add
	// forms, fres, frsqrte, fsel, frsp, fctiw and fctiwz): the exact CPU's own operation, called
	// through the board's fpExecute where MSR[FP] is set and FE0 and FE1 clear, so that it raises
	// nothing; else the exact CPU runs it.
	I_FARITH,
	// Instructions that do nothing here but take a cycle: sync, eieio and the cache hints.
	I_NOP,
	// isync: the fetch is translated afresh.
	I_ISYNC,
	// Everything else, run by the exact CPU as an instruction of its own within compiled code: the
	// MSR, segment, BAT and TLB instructions, the SPRs other than LR, CTR and XER, mftb, sc, rfi,
	// traps, divides, the overflow-setting (OE) forms, loads and stores of several registers,
	// lwarx and stwcx., dcbz, icbi, floating-point arithmetic with Rc, compares and FPSCR
	// instructions, and illegal instructions.
	I_EXECUTE,
};

enum AluOp {
	ALU_ADDI, ALU_ADDIS, ALU_ORI, ALU_ORIS, ALU_XORI, ALU_XORIS, ALU_ANDI, ALU_ANDIS,
	ALU_MULLI, ALU_SUBFIC, ALU_ADDIC,
	ALU_ADD, ALU_SUBF, ALU_NEG, ALU_ADDC, ALU_ADDE, ALU_SUBFC, ALU_SUBFE, ALU_ADDZE, ALU_SUBFZE,
	ALU_ADDME, ALU_SUBFME, ALU_MULLW, ALU_MULHW, ALU_MULHWU,
	ALU_AND, ALU_ANDC, ALU_OR, ALU_ORC, ALU_XOR, ALU_NOR, ALU_NAND, ALU_EQV,
	ALU_SLW, ALU_SRW, ALU_SRAW, ALU_SRAWI, ALU_CNTLZW, ALU_EXTSB, ALU_EXTSH,
	ALU_RLWINM, ALU_RLWIMI, ALU_RLWNM,
};

enum FmoveOp { FMOVE_FMR, FMOVE_FNEG, FMOVE_FABS, FMOVE_FNABS };
enum SprOp { SPR_MFLR, SPR_MFCTR, SPR_MFXER, SPR_MTLR, SPR_MTCTR, SPR_MTXER, SPR_MFCR, SPR_MTCRF };

// One decoded instruction. Each kind uses the fields in its group and leaves the rest alone.
struct Inst {
	uint32_t address;
	uint32_t opcode;
	// enum InstKind
	uint8_t kind;
	// The cycles the exact CPU counts for it when that is the same each time it runs. A branch or CR
	// instruction's depends on whether the instruction before it wrote the CR (fold), which the
	// compiler works out from the instruction before, or at run time for a block's first.
	uint8_t cost;
	bool fold;
	// I_BC: the cycle a taken-or-not branch to itself costs at least (the exact CPU's "target == pc").
	bool selfTarget;
	// ALU: enum AluOp; SPR: enum SprOp; FMOVE: enum FmoveOp; CR: the CR instruction's extended opcode over 32 (0: mcrf).
	uint8_t op;
	// Register fields: rD (or rS), rA, rB; for the CR instructions crbD, crbA, crbB.
	uint8_t rd;
	uint8_t ra;
	uint8_t rb;
	// rlw*: MB and ME (as a mask), SH in rb.
	uint32_t mask;
	uint32_t imm;
	// Sets CR0 (Rc, or andi. and addic.), and (cmp) the field it sets.
	bool rc;
	uint8_t crf;
	bool signedCmp;
	bool immCmp;
	// Whether it reads or writes the CR (for fold), and XER[CA].
	bool crWrite;
	// MEM: bytes moved, a load or not, sign-extended (lha), rA updated (u forms), indexed (x forms).
	uint8_t size;
	bool load;
	bool signExtend;
	bool update;
	bool indexed;
	// FMEM: a single's conversion (lfs, stfs; not stfiwx). MEM: byte-reversed (lwbrx and the rest).
	bool single;
	bool reverse;
	// Branches: BO and BI, the target of a direct one, and LK (LR set to the next address).
	uint8_t bo;
	uint8_t bi;
	uint32_t target;
	bool link;
	// mtcrf: the fields' mask.
	uint32_t crm;
};

void decodeInst(struct Inst*, uint32_t address, uint32_t opcode);
bool instEndsBlock(const struct Inst*);

#endif
