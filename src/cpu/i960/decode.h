/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQMDL_I960_DECODE_H
#define ARQMDL_I960_DECODE_H

#include <stdbool.h>
#include <stdint.h>

// What an i960 instruction is after decoding, for the recompiler (laid out as arqGBA's decode.h). The
// exact CPU (i960.inc) decodes for itself as it runs; this decoder follows it instruction by instruction,
// and gives any instruction whose every case it doesn't reproduce to the exact CPU (I_EXECUTE).
enum InstKind {
	// REG format work on registers and 5-bit literals: enum RegOp.
	I_ALU,
	// mov, movl, movt, movq: count registers from src1 to dst.
	I_MOV,
	// test<cc>: dst = whether the condition code matches.
	I_TEST,
	// COBR format: cmpob<cc>, cmpib<cc>, bbc and bbs: compare (or test a bit), set the condition code,
	// branch.
	I_COBR,
	// CTRL format branches: b, bal and b<cc>.
	I_B,
	// Loads, stores and lda (MEM format).
	I_MEM,
	// bx and balx: a branch to the effective address.
	I_BX,
	// Everything else, run by the exact CPU as an instruction of its own within compiled code: call,
	// callx, calls, ret (the register cache and the frames in memory), the multiplies and divides, the
	// floating point, modac, modpc, modtc, flushreg, synmov, mark, the faults, and any instruction with
	// a field this decoder doesn't follow (a literal destination, a reserved mode).
	I_EXECUTE,
};

// The REG format operations compiled: the exact CPU's (opcode >> 24) << 4 | (opcode >> 7) & 0xf.
enum RegOp {
	REG_NOTBIT = 0x580,
	REG_AND = 0x581,
	REG_ANDNOT = 0x582,
	REG_SETBIT = 0x583,
	REG_NOTAND = 0x584,
	REG_XOR = 0x586,
	REG_OR = 0x587,
	REG_NOR = 0x588,
	REG_XNOR = 0x589,
	REG_NOT = 0x58a,
	REG_ORNOT = 0x58b,
	REG_CLRBIT = 0x58c,
	REG_NOTOR = 0x58d,
	REG_NAND = 0x58e,
	REG_ALTERBIT = 0x58f,
	REG_ADDO = 0x590,
	REG_ADDI = 0x591,
	REG_SUBO = 0x592,
	REG_SUBI = 0x593,
	REG_SHRO = 0x598,
	REG_SHRDI = 0x59a,
	REG_SHRI = 0x59b,
	REG_SHLO = 0x59c,
	REG_ROTATE = 0x59d,
	REG_SHLI = 0x59e,
	REG_CMPO = 0x5a0,
	REG_CMPI = 0x5a1,
	REG_CONCMPO = 0x5a2,
	REG_CONCMPI = 0x5a3,
};

// The memory operations compiled, by the exact CPU's opcode >> 24.
enum MemOp {
	MEM_LDOB = 0x80,
	MEM_STOB = 0x82,
	MEM_BX = 0x84,
	MEM_BALX = 0x85,
	MEM_LDOS = 0x88,
	MEM_STOS = 0x8a,
	MEM_LDA = 0x8c,
	MEM_LD = 0x90,
	MEM_ST = 0x92,
	MEM_LDL = 0x98,
	MEM_STL = 0x9a,
	MEM_LDT = 0xa0,
	MEM_STT = 0xa2,
	MEM_LDQ = 0xb0,
	MEM_STQ = 0xb2,
	MEM_LDIB = 0xc0,
	MEM_STIB = 0xc2,
	MEM_LDIS = 0xc8,
	MEM_STIS = 0xca,
};

// How a MEM format instruction makes its address (the exact CPU's i960_get_ea).
enum AddrMode {
	// MEMA: the offset alone, or abase plus the offset (disp holds the offset).
	ADDR_OFFSET,
	ADDR_ABASE_OFFSET,
	// MEMB 0x4: abase.
	ADDR_ABASE,
	// MEMB 0x5: the next instruction's address plus the displacement word (folded into disp, as a
	// constant).
	ADDR_IP_DISP,
	// MEMB 0x7: abase plus index scaled.
	ADDR_ABASE_INDEX,
	// MEMB 0xc to 0xf: the displacement word, plus abase, index scaled, or both.
	ADDR_DISP,
	ADDR_ABASE_DISP,
	ADDR_INDEX_DISP,
	ADDR_ABASE_INDEX_DISP,
};

struct Poly;

// One decoded instruction. Each kind uses the fields in its group and leaves the rest alone.
struct Inst {
	uint32_t address;
	uint32_t opcode;
	// The displacement word of a MEMB instruction that has one, and the instruction's length in words
	// (1 or 2).
	uint32_t word2;
	uint8_t words;
	// enum InstKind
	uint8_t kind;
	// The cycles the exact CPU counts for it (its icount -= n), when that is the same each time it runs;
	// I_EXECUTE instructions whose count depends on what they do (call, ret) leave it 0 and count their
	// own as they run.
	uint8_t cost;
	// REG: enum RegOp; MEM: enum MemOp.
	uint16_t op;
	// The registers it names: the destination (or a store's source, or the first of several), and the
	// two sources. A literal source has lit set and its value in the register field's place.
	uint8_t dst;
	uint8_t src1;
	uint8_t src2;
	bool lit1;
	bool lit2;
	// test, COBR and b<cc>: the condition code bits that pass (the exact CPU's mask, AC & mask), or 0 for
	// the "no" forms, which pass when the condition code is 0. COBR compares signed (cmpib) or not.
	uint8_t mask;
	bool signedCmp;
	// bbs: the branch is taken when the bit is set (bbc: clear).
	bool bitSet;
	// Direct branches: the address taken, and whether the next instruction's address is kept (bal: g14).
	uint32_t target;
	bool link;
	// MEM: the address mode (enum AddrMode), its registers, the scale (a shift), the constant part
	// (offset or displacement), the bytes moved, a load or not, and how many registers (ldl and the rest).
	uint8_t mode;
	uint8_t abase;
	uint8_t index;
	uint8_t scale;
	uint32_t disp;
	uint8_t size;
	uint8_t regs;
	bool load;
	bool signExtend;
	// The registers it reads and writes (bit n for r[n]), and whether it reads or writes the condition
	// code (AC's bits 0-2), for the recompiler's liveness.
	uint32_t regReads;
	uint32_t regWrites;
	bool ccRead;
	bool ccWrite;
	// The forms the game has written to this word, picked from when it runs; NULL for a word that stays
	// the same.
	const struct Poly* poly;
	// The second word is read from memory as it runs, since the game rewrites it.
	bool patchable;
};

// Decodes the instruction at address: its word, and the one after it (for MEMB's displacement).
void decodeInst(struct Inst*, uint32_t address, uint32_t opcode, uint32_t next);
bool instEndsBlock(const struct Inst*);

#endif
