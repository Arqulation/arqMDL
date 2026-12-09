/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQMDL_I960_JIT_COMPILE_H
#define ARQMDL_I960_JIT_COMPILE_H

// The parts of compiling a block that don't depend on the host CPU, as arqGBA's jit-compile.h: what
// instructions cost and where the checks of the time go, after which instructions the condition code is
// read, and which loops wait on memory. Each backend includes this after its struct Compiler, which has
// the fields these use (jit, block, insts, count, kind, careful, idleLoads, idleLoadCount, liveAfter,
// checkpoint).
//
// The exact CPU runs an instruction whenever its cycles aren't used up when the instruction starts
// (i960Run: while icount > 0), and counts the instruction's cycles all at once, before its memory access.
// So the instructions a check covers run whole if the cycles of all but the last of them are left; the
// last one's own don't count. (arqGBA's checks cover every cycle up to an event, which no instruction may
// cross; nothing on Model 2's board happens inside a run of the i960.)

// The condition code (AC's bits 0-2), the one flag an i960 instruction reads or sets.
enum {
	F_CC = 1,
	F_ALL = 1,
};

// Whether code can store into the instructions after a store.
static bool ramCode(const struct Compiler* c) {
	return c->jit->board.code[c->kind - 1].ram;
}

// The four REG compares, which only set the condition code.
static bool isCompare(int op) {
	return op >= REG_CMPO && op <= REG_CONCMPI;
}

// Whether this is the last instruction a block can hold.
static bool isTerminator(const struct Inst* in) {
	return instEndsBlock(in);
}

// Whether a check follows it: its cycles aren't known when compiling (the exact CPU counts them), or it
// calls out to C, which can make compiled code leave (a store into compiled code, a stall).
static bool isDynamic(struct Compiler* c, const struct Inst* in) {
	(void) c;
	if (in->poly) {
		return true;
	}
	switch (in->kind) {
	case I_MEM:
		return in->op != MEM_LDA;
	case I_EXECUTE:
		return true;
	default:
		return isTerminator(in) || jitStepOnly(in);
	}
}

// Returns the cycles of an instruction that a check before it has to cover.
static int checkedCost(struct Compiler* c, const struct Inst* in, int index) {
	(void) c;
	(void) index;
	// The exact CPU counts those it runs itself.
	if (jitStepOnly(in) || in->kind == I_EXECUTE) {
		return 0;
	}
	return in->cost;
}

// The condition code an instruction reads.
static uint8_t flagReads(const struct Inst* in) {
	return in->ccRead ? F_CC : 0;
}

// Whether it is sure to set the condition code: not concmpo and concmpi, which leave it when it already
// says less, nor an instruction the exact CPU runs.
static uint8_t flagWrites(const struct Inst* in) {
	switch (in->kind) {
	case I_ALU:
		return in->op == REG_CMPO || in->op == REG_CMPI ? F_CC : 0;
	case I_COBR:
		return F_CC;
	default:
		return 0;
	}
}

// Returns the kind of memory routine a load or store of one word or less needs.
static int memKind(const struct Inst* in) {
	if (!in->load) {
		return in->size == 4 ? MEM_STORE32 : in->size == 2 ? MEM_STORE16 : MEM_STORE8;
	}
	if (in->size == 4) {
		return MEM_LOAD32;
	}
	if (in->size == 2) {
		return in->signExtend ? MEM_LOADS16 : MEM_LOAD16;
	}
	return in->signExtend ? MEM_LOADS8 : MEM_LOAD8;
}

// Returns the shared routine for a kind of access.
static uint8_t* memRoutine(const struct Compiler* c, int kind) {
	return c->jit->memRoutines[kind];
}

// Returns what a check before instruction index covers: the cycles of the instructions before the last
// one it covers, which is the next dynamic instruction (a check follows it) or the block's last.
static int ahead(struct Compiler* c, int index) {
	int cycles = 0;
	for (int j = index; j < c->count - 1; ++j) {
		const struct Inst* in = &c->insts[j];
		if (isDynamic(c, in)) {
			break;
		}
		cycles += checkedCost(c, in, j);
	}
	return cycles;
}

// What a careful copy's check before an instruction covers: nothing but the instruction's start.
static int ownCost(struct Compiler* c, int index) {
	(void) c;
	(void) index;
	return 0;
}

// Whether events inside an instruction can run once it is done (arqGBA's careful copies put events off
// to the end of the instruction they fall in). Nothing happens inside a run of Model 2's i960, so there
// is never one to put off.
static bool deferrable(const struct Compiler* c, int index) {
	(void) c;
	(void) index;
	return false;
}

// Whether a deferral is taken up straight after the instruction, in the copy.
static bool fallsThrough(const struct Compiler* c, int index) {
	return index + 1 < c->count && !isTerminator(&c->insts[index]);
}

// What any of a rewritten word's forms read.
static uint8_t polyReads(const struct Inst* in) {
	uint8_t reads = 0;
	for (int i = 0; i < in->poly->count; ++i) {
		reads |= flagReads(&in->poly->forms[i]);
	}
	return reads;
}

// The condition code every form of a rewritten instruction sets.
static uint8_t polyWrites(const struct Inst* in) {
	uint8_t writes = F_ALL;
	for (int i = 0; i < in->poly->count; ++i) {
		writes &= flagWrites(&in->poly->forms[i]);
	}
	return writes;
}

// A pass over the block before emitting: works out after which instructions the condition code is read
// before it is set again, so a compare whose result nothing reads isn't stored, and where the state has
// to be complete.
static void analyze(struct Compiler* c) {
	// A careful copy can hand any instruction to the exact CPU, which sees the condition code.
	for (int i = 0; i < c->count; ++i) {
		c->checkpoint[i] = c->careful || i == 0 || isDynamic(c, &c->insts[i - 1]);
	}
	uint8_t live = F_ALL;
	for (int i = c->count - 1; i >= 0; --i) {
		c->liveAfter[i] = live;
		const struct Inst* in = &c->insts[i];
		uint8_t reads = flagReads(in);
		uint8_t writes = flagWrites(in);
		if (in->poly) {
			reads = polyReads(in);
			writes = polyWrites(in);
		}
		live = reads | (live & ~writes);
		if (c->checkpoint[i]) {
			live = F_ALL;
		}
	}
}

// Whether there is a lone branch at address back to start, in ROM, which doesn't change.
static bool branchesBack(struct Compiler* c, uint32_t address, uint32_t start) {
	int const kind = codeKindOf(c->jit, address);
	if (kind == CODE_NONE || c->jit->board.code[kind - 1].ram || (address & 3)) {
		return false;
	}
	uint32_t opcode;
	memcpy(&opcode, jitCodePointer(c->jit, address), 4);
	struct Inst in;
	decodeInst(&in, address, opcode, 0);
	return in.kind == I_B && !in.link && in.mask == 8 && in.target == start;
}

// An operand known when compiling: a literal, or a register whose value the loop has set.
static bool knownOperand(uint8_t reg, bool lit, uint32_t known, const uint32_t* value, uint32_t* out) {
	if (lit) {
		*out = reg;
		return true;
	}
	if (!((known >> reg) & 1)) {
		return false;
	}
	*out = value[reg];
	return true;
}

// Whether a fixed address is memory, which nothing but the i960 changes while it runs: the board's
// registers are left out, since reading one can do something or give the time.
static bool idleMemory(struct Compiler* c, uint32_t address) {
	return c->jit->board.readPage[address >> BOARD_PAGE_SHIFT] != NULL;
}

// Finds a loop waiting on memory: it goes from the block's start round to it again, through the last
// instruction to the start or to a lone branch back there. It stores nothing, loads only from memory at
// fixed addresses (constant, or through a register it never changes), and each register and the
// condition code it reads are either set first that time round or never set. Each time round then goes
// like the one before, until the run ends. Returns where the way back leaves the block, or 0.
static uint32_t idleExit(struct Compiler* c) {
	const struct Inst* last = &c->insts[c->count - 1];
	uint32_t start = c->insts[0].address;
	if (c->careful || c->block->polymorphic || c->block->patchable || ramCode(c) || last->link) {
		return 0;
	}
	if (last->kind != I_B && last->kind != I_COBR) {
		return 0;
	}
	uint32_t exit;
	bool const always = last->kind == I_B && last->mask == 8;
	if (last->target == start || branchesBack(c, last->target, start)) {
		exit = last->target;
	} else if (!always && branchesBack(c, last->address + 4, start)) {
		exit = last->address + 4;
	} else {
		return 0;
	}
	uint32_t written = 0;
	uint8_t flagsWritten = 0;
	for (int i = 0; i < c->count; ++i) {
		const struct Inst* in = &c->insts[i];
		if (i < c->count - 1) {
			written |= in->regWrites;
		}
		if (in->ccWrite) {
			flagsWritten = F_ALL;
		}
	}
	uint32_t set = 0;
	uint32_t known = 0;
	uint32_t value[32];
	uint8_t flagsSet = 0;
	for (int i = 0; i < c->count; ++i) {
		const struct Inst* in = &c->insts[i];
		if (flagReads(in) & flagsWritten & ~flagsSet) {
			return 0;
		}
		if (in->regReads & written & ~set) {
			return 0;
		}
		if (i == c->count - 1) {
			break;
		}
		bool isKnown = false;
		uint32_t result = 0;
		uint32_t a;
		uint32_t b;
		switch (in->kind) {
		case I_ALU:
			if (isCompare(in->op)) {
				break;
			}
			if (knownOperand(in->src1, in->lit1, known, value, &a) && knownOperand(in->src2, in->lit2, known, value, &b)) {
				switch (in->op) {
				case REG_ADDO:
				case REG_ADDI:
					result = b + a;
					isKnown = true;
					break;
				case REG_SUBO:
				case REG_SUBI:
					result = b - a;
					isKnown = true;
					break;
				case REG_OR:
					result = b | a;
					isKnown = true;
					break;
				case REG_AND:
					result = b & a;
					isKnown = true;
					break;
				default:
					break;
				}
			}
			break;
		case I_MOV:
			if (in->regs == 1 && knownOperand(in->src1, in->lit1, known, value, &a)) {
				result = a;
				isKnown = true;
			}
			break;
		case I_TEST:
			break;
		case I_MEM:
			if (in->op == MEM_LDA) {
				if (in->mode == ADDR_OFFSET || in->mode == ADDR_DISP || in->mode == ADDR_IP_DISP) {
					result = in->disp;
					isKnown = true;
				}
				break;
			}
			if (!in->load || in->regs != 1) {
				return 0;
			}
			switch (in->mode) {
			case ADDR_OFFSET:
			case ADDR_DISP:
			case ADDR_IP_DISP:
				if (!idleMemory(c, in->disp)) {
					return 0;
				}
				break;
			case ADDR_ABASE_OFFSET:
			case ADDR_ABASE:
			case ADDR_ABASE_DISP: {
				int32_t const offset = in->mode == ADDR_ABASE ? 0 : (int32_t) in->disp;
				if ((known >> in->abase) & 1) {
					if (!idleMemory(c, value[in->abase] + (uint32_t) offset)) {
						return 0;
					}
				} else if (!((written >> in->abase) & 1) && c->idleLoadCount < 4) {
					c->idleLoads[c->idleLoadCount].base = in->abase;
					c->idleLoads[c->idleLoadCount++].offset = offset;
				} else {
					return 0;
				}
				break;
			}
			default:
				return 0;
			}
			break;
		default:
			return 0;
		}
		set |= in->regWrites;
		known &= ~in->regWrites;
		if (isKnown) {
			known |= in->regWrites;
			for (int r = 0; r < 32; ++r) {
				if ((in->regWrites >> r) & 1) {
					value[r] = result;
				}
			}
		}
		flagsSet |= flagWrites(in);
	}
	return exit;
}

#endif
