/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQMDL_PPC_DECODE_H
#define ARQMDL_PPC_DECODE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ppc.h"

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
	// mfspr and mtspr of LR, CTR and XER; mfcr; mtcrf; and, where MSR[PR] is clear (else the exact
	// CPU runs them, and takes the privilege exception), mfmsr and mfspr and mtspr of DSISR, DAR,
	// SRR0, SRR1, SPRG0 to 3 and the TLB-miss registers (DMISS to RPA; imm: the SPR).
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
	// forms, fres, frsqrte, fsel, frsp, fctiw and fctiwz), the compares (fcmpu, fcmpo), mcrfs, and
	// the FPSCR's moves without Rc (mffs, mtfsb0, mtfsb1, mtfsfi, mtfsf): the exact CPU's own
	// operation, called through the board's fpExecute where MSR[FP] is set and FE0 and FE1 clear, so
	// that it raises nothing; else the exact CPU runs it.
	I_FARITH,
	// mftb (TBL, TBU) and mfspr of DEC (op: 0 TBL, 1 TBU, 2 DEC), worked out from the cycles where
	// they run: an instruction compiled code starts comes before the decrementer's next underflow
	// (the run's end) and with no interrupt waiting, which is when the exact CPU's run loop does no
	// more than this for them. DEC's is the exact CPU's where MSR[PR] is set (it's privileged).
	I_TIME,
	// lmw and stmw (load: lmw; imm: the displacement): word loads or stores of rD to r31 from rA (or 0)
	// plus imm, through compiled code's accesses; the exact CPU's where the address is misaligned or
	// MSR[LE] is set (the alignment exception).
	I_MULTI,
	// tw and twi: where the trap's condition doesn't hold, nothing but its cycles; else the exact CPU
	// runs it (and takes the trap). imm: twi's immediate.
	I_TRAP,
	// Instructions that do nothing here but take a cycle: sync, eieio and the cache hints.
	I_NOP,
	// isync: the fetch is translated afresh.
	I_ISYNC,
	// Everything else, run by the exact CPU as an instruction of its own within compiled code: the
	// MSR's changes, segment, BAT and TLB instructions, the SPRs not above, mftb, sc, rfi,
	// divides, the overflow-setting (OE) forms, string loads and stores, lwarx and stwcx., dcbz,
	// icbi, floating-point instructions with Rc, and illegal instructions.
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
enum SprOp {
	SPR_MFLR, SPR_MFCTR, SPR_MFXER, SPR_MTLR, SPR_MTCTR, SPR_MTXER, SPR_MFCR, SPR_MTCRF,
	SPR_MFMSR, SPR_MFSPR, SPR_MTSPR,
};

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

// Where in struct PPC the SPRs compiled code moves itself (SPR_MFSPR, SPR_MTSPR) are, or -1. (mtspr of
// HASH1 and HASH2, which are read-only, isn't one of them: decodeInst leaves it to the exact CPU.)
static inline int sprOffset(unsigned spr) {
	switch (spr) {
	case 976: return (int) offsetof(struct PPC, dmiss);
	case 977: return (int) offsetof(struct PPC, dcmp);
	case 978: return (int) offsetof(struct PPC, hash1);
	case 979: return (int) offsetof(struct PPC, hash2);
	case 980: return (int) offsetof(struct PPC, imiss);
	case 981: return (int) offsetof(struct PPC, icmp);
	case 982: return (int) offsetof(struct PPC, rpa);
	case 18: return (int) offsetof(struct PPC, dsisr);
	case 19: return (int) offsetof(struct PPC, dar);
	case 26: return (int) offsetof(struct PPC, srr0);
	case 27: return (int) offsetof(struct PPC, srr1);
	case 272: case 273: case 274: case 275: return (int) offsetof(struct PPC, sprg) + 4 * (int) (spr - 272);
	}
	return -1;
}

void decodeInst(struct Inst*, uint32_t address, uint32_t opcode);
bool instEndsBlock(const struct Inst*);

#endif
