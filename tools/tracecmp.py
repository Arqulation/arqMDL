#!/usr/bin/env python3
# Copyright (c) 2026 Magnominus
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Compares a trace from MAME (tools/mametrace.lua) with one from `mdlrun -t`, `-tio`, `-ttgp` or `-tsnd`,
# instruction by instruction, and shows where they first part:
#
#   tracecmp.py mame.tr ours.tr [-a] [-l] [-o]
#
# Each "T" line is the V60's PC, PSW, R0 to R31 and clocks so far before an instruction; each "Z" line
# the I/O board's Z80's PC, AF, BC, DE, HL, IX, IY, SP and clocks so far; each "G" line the TGP's PC, ST,
# A, B, D, P, B0, B1, X0, X1, I0, I1, C0, C1, R and cycles so far; each "S" line the sound board's 68000's
# PC, SR, D0 to D7, A0 to A7 and clocks so far; each "I" line Model 2's i960's IP, AC, PC (its process
# controls), its 32 registers and cycles so far. The PC, the V60's PSW, the 68000's SR and the clocks
# must agree from the first line (the clocks where both traces have them). A register is only compared
# once both traces have held the same value in it (so what each processor held at reset, which the
# program then sets, doesn't count). -a aligns the traces first, by skipping the lines of one until one
# matches the other's first line in full: for traces started at a frame other than 0, which MAME starts
# a few instructions from where mdlrun does. -l compares the work without the timing: the clocks aren't compared, and
# a line the same as the one before (an instruction run again, as one that read an empty FIFO is) is
# passed over in each trace; for when what feeds the processor came at other times in the two. -o leaves
# the V60's OV flag out of the PSW: MAME's MUL sets it for every negative product, the port as NEC's
# manual has it (docs/OPEN-QUESTIONS.md), and a program that never tests it runs the same.

import sys

V60 = (["PC", "PSW"] + ["R%d" % r for r in range(29)] + ["AP", "FP", "SP", "clock"], (0, 1, 34))
Z80 = (["PC", "AF", "BC", "DE", "HL", "IX", "IY", "SP", "clock"], (0, 8))
TGP = (["PC", "ST", "A", "B", "D", "P", "B0", "B1", "X0", "X1", "I0", "I1", "C0", "C1", "R", "clock"], (0, 15))
M68K = (["PC", "SR"] + ["D%d" % r for r in range(8)] + ["A%d" % r for r in range(8)] + ["clock"], (0, 1, 18))
I960 = (["IP", "AC", "PC", "PFP", "SP", "RIP"] + ["R%d" % r for r in range(3, 16)] + ["G%d" % r for r in range(15)] + ["FP", "clock"],
	(0, 1, 2, 35))
KINDS = ("T ", "Z ", "G ", "S ", "I ")


def mame_lines(path):
	# The T, Z or G lines, each with MAME's disassembly of the instruction from the line after it.
	with open(path, errors="replace") as f:
		pending = None
		for line in f:
			if line.startswith(KINDS):
				if pending:
					yield pending
				pending = (line.split()[1:], "")
			elif pending and not line.startswith("("):
				yield (pending[0], line.strip())
				pending = None
		if pending:
			yield pending


def our_lines(path):
	with open(path) as f:
		for line in f:
			if line.startswith(KINDS):
				yield line.split()[1:]


def without_ov(lines, ours):
	# The V60's PSW without OV (bit 2).
	for line in lines:
		m = list(line if ours else line[0])
		m[1] = "%08X" % (int(m[1], 16) & ~4)
		yield m if ours else (m, line[1])


def loose(lines, ours):
	# Without the clocks, and each run of the same line as one.
	last = None
	for line in lines:
		m = line if ours else line[0]
		m = m[:-1]
		if m != last:
			last = m
			yield m if ours else (m, line[1])


def main():
	args = [a for a in sys.argv[1:] if not a.startswith("-")]
	align = "-a" in sys.argv[1:]
	timeless = "-l" in sys.argv[1:]
	no_ov = "-o" in sys.argv[1:]
	if len(args) != 2:
		sys.exit("usage: tracecmp.py mame.tr ours.tr [-a] [-l] [-o]")
	history = []
	with open(args[0], errors="replace") as f:
		first = [f.readline() for _ in range(4)]
	NAMES, strict = V60
	if any(line.startswith("Z ") for line in first):
		NAMES, strict = Z80
	elif any(line.startswith("G ") for line in first):
		NAMES, strict = TGP
	elif any(line.startswith("S ") for line in first):
		NAMES, strict = M68K
	elif any(line.startswith("I ") for line in first):
		NAMES, strict = I960
	def lines(ours):
		got = our_lines(args[1]) if ours else mame_lines(args[0])
		if no_ov and NAMES is V60[0]:
			got = without_ov(got, ours)
		if timeless:
			got = loose(got, ours)
		return got

	if timeless:
		strict = tuple(i for i in strict if i != len(NAMES) - 1)
	mame = lines(False)
	ours = lines(True)
	if align:
		# Ours skipped to MAME's first line or, failing that, MAME's to ours.
		m0 = next(lines(False), (None, ""))[0]
		o0 = next(lines(True), None)
		skip = next((i for i, o in enumerate(lines(True)) if o == m0), None)
		if skip is not None:
			for _ in range(skip):
				next(ours)
		else:
			skip = next((i for i, (m, _) in enumerate(lines(False)) if m == o0), None)
			for _ in range(skip or 0):
				next(mame)
	agreed = [False] * len(NAMES)
	n = 0
	for m, text in mame:
		o = next(ours, None)
		if o is None:
			print("ours ends after %d instructions; they agree to there" % n)
			return 0
		diff = []
		for i, (a, b) in enumerate(zip(m, o)):
			if a == b:
				agreed[i] = True
			elif i in strict or agreed[i]:
				diff.append(i)
		if diff:
			print("they part at instruction %d:" % n)
			for h_m, h_text in history[-12:]:
				print("   %s %s  %s" % (h_m[0], h_m[1], h_text))
			print(" > %s  %s" % (m[0], text))
			for i in diff:
				print("   %-4s MAME %s, ours %s" % (NAMES[i], m[i], o[i]))
			return 1
		history.append((m, text))
		if len(history) > 64:
			del history[:32]
		n += 1
	print("MAME's trace ends after %d instructions; they agree to there" % n)
	return 0


sys.exit(main())
