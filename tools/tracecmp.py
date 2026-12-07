#!/usr/bin/env python3
# Copyright (c) 2026 Magnominus
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Compares a trace from MAME (tools/mametrace.lua) with one from `mdlrun -t` or `mdlrun -tio`,
# instruction by instruction, and shows where they first part:
#
#   tracecmp.py mame.tr ours.tr [-a]
#
# Each "T" line is the V60's PC, PSW, R0 to R31 and clocks so far before an instruction; each "Z" line
# the I/O board's Z80's PC, AF, BC, DE, HL, IX, IY, SP and clocks so far. The PC, the V60's PSW and the
# clocks must agree from the first line (the clocks where both traces have them). A register is only compared once both traces have held the
# same value in it (so what each processor held at reset, which the program then sets, doesn't count).
# -a aligns the traces first, by skipping lines of ours until one matches MAME's first line in full:
# for traces started at a frame other than 0, where the two count frames from different points.

import sys

V60 = (["PC", "PSW"] + ["R%d" % r for r in range(29)] + ["AP", "FP", "SP", "clock"], (0, 1, 34))
Z80 = (["PC", "AF", "BC", "DE", "HL", "IX", "IY", "SP", "clock"], (0, 8))


def mame_lines(path):
	# The T or Z lines, each with MAME's disassembly of the instruction from the line after it.
	with open(path, errors="replace") as f:
		pending = None
		for line in f:
			if line.startswith("T ") or line.startswith("Z "):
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
			if line.startswith("T ") or line.startswith("Z "):
				yield line.split()[1:]


def main():
	args = [a for a in sys.argv[1:] if not a.startswith("-")]
	align = "-a" in sys.argv[1:]
	if len(args) != 2:
		sys.exit("usage: tracecmp.py mame.tr ours.tr [-a]")
	mame = mame_lines(args[0])
	ours = our_lines(args[1])
	history = []
	with open(args[0], errors="replace") as f:
		NAMES, strict = Z80 if any(f.readline().startswith("Z ") for _ in range(4)) else V60
	agreed = [False] * len(NAMES)
	n = 0
	for m, text in mame:
		o = next(ours, None)
		if align and n == 0:
			while o is not None and o != m:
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
