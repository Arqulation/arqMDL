#!/usr/bin/env python3
# Copyright (c) 2026 Magnominus
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Makes src/sets.inc, arqMDL's table of the sets it knows, from MAME's ROM lists.

    tools/mksets.py MAME_SOURCE > src/sets.inc

MAME_SOURCE is a MAME source tree (0.289, the version the table was made from): the drivers in
src/mame/sega are read for each set's ROM_START block, its GAME line and its machine configuration.

The table holds no names. A set is known by the CRC-32 of its name (the name of its zip, without .zip,
in lower case), and its parent by the CRC-32 of the parent's name, so that a clone's zip can find its
parent's in the same folder. Each ROM is kept as MAME lists it, but with the CRC-32 of its file's name
(lower case) in place of the name: its CRC, size and where it goes, as steps for src/sets.c to follow
(make a region, load a file into it, load the same file again elsewhere). A file is found in a zip by
its CRC, and by its name's CRC when the CRC differs (a bad dump, or a fix MAME made since).

It stops on any ROM macro it doesn't know, so a driver that uses a new one is seen at once.
"""

import os
import re
import sys
import zlib

# The drivers read, with the board each one's sets run on.
DRIVERS = [
	("src/mame/sega/model1.cpp", "MDL_MODEL1"),
]

# Header files whose #define'd region names the drivers use.
HEADERS = ["src/mame/shared/segam1audio.h"]


def fail(message):
	sys.exit("mksets: " + message)


def strip_comments(text):
	# Comments go, strings stay (a ROM's name never holds // or /*).
	out = []
	i = 0
	n = len(text)
	while i < n:
		if text.startswith("//", i):
			j = text.find("\n", i)
			i = n if j < 0 else j
		elif text.startswith("/*", i):
			j = text.find("*/", i + 2)
			i = n if j < 0 else j + 2
			out.append(" ")
		elif text[i] == '"':
			j = i + 1
			while j < n and text[j] != '"':
				j += 2 if text[j] == "\\" else 1
			out.append(text[i:j + 1])
			i = j + 1
		else:
			out.append(text[i])
			i += 1
	return "".join(out)


def split_args(text):
	# The arguments of a macro call, split at commas outside parentheses and strings.
	args, depth, cur, quoted = [], 0, [], False
	for c in text:
		if c == '"':
			quoted = not quoted
		if not quoted:
			if c == "(":
				depth += 1
			elif c == ")":
				depth -= 1
			elif c == "," and depth == 0:
				args.append("".join(cur).strip())
				cur = []
				continue
		cur.append(c)
	if "".join(cur).strip():
		args.append("".join(cur).strip())
	return args


def calls(text):
	# Each NAME( ... ) at the top level of text, with its arguments, in order; and each bare NAME
	# (a macro standing for several calls).
	pos = 0
	pattern = re.compile(r"\b([A-Z_][A-Z0-9_]*)\b\s*(\()?")
	while True:
		m = pattern.search(text, pos)
		if not m:
			return
		name = m.group(1)
		if m.group(2):
			depth, j = 1, m.end()
			while depth:
				if j >= len(text):
					fail("unbalanced parentheses after " + name)
				if text[j] == "(":
					depth += 1
				elif text[j] == ")":
					depth -= 1
				j += 1
			yield name, split_args(text[m.end():j - 1])
			pos = j
		else:
			yield name, None
			pos = m.end()


def number(text, defines):
	text = text.strip()
	if text in defines:
		return number(defines[text], defines)
	try:
		return int(eval(text, {"__builtins__": {}}, {}))
	except Exception:
		fail("can't read the number " + repr(text))


def string(text, defines):
	text = text.strip()
	if text in defines:
		return string(defines[text], defines)
	if not (text.startswith('"') and text.endswith('"')):
		fail("can't read the string " + repr(text))
	return text[1:-1]


def read_defines(paths):
	defines = {}
	for path in paths:
		text = strip_comments(open(path, encoding="latin-1").read()).replace("\\\n", " ")
		for m in re.finditer(r"^[ \t]*#[ \t]*define[ \t]+([A-Za-z_][A-Za-z0-9_]*)[ \t]+(.*)$", text, re.M):
			defines[m.group(1)] = m.group(2).strip()
	return defines


# ROM_LOAD and its kin: how a file is spread over its region. A group of `group` bytes is copied, then
# `skip` bytes are passed over, until the file is spent; `swap` reverses each group's bytes.
LOADS = {
	"ROM_LOAD": (1, 0, False),
	"ROM_LOAD16_BYTE": (1, 1, False),
	"ROM_LOAD16_WORD": (2, 0, False),
	"ROM_LOAD16_WORD_SWAP": (2, 0, True),
	"ROM_LOAD32_BYTE": (1, 3, False),
	"ROM_LOAD32_WORD": (2, 2, False),
	"ROM_LOAD32_WORD_SWAP": (2, 2, True),
	"ROM_LOAD32_DWORD": (4, 0, False),
	"ROM_LOAD64_WORD": (2, 6, False),
	"ROM_LOAD64_WORD_SWAP": (2, 6, True),
}


def hashes(text):
	# CRC(...) SHA1(...) and the dump's flags, from a ROM_LOAD's last argument.
	crc = re.search(r"CRC\(\s*([0-9a-fA-F]+)\s*\)", text)
	return (int(crc.group(1), 16) if crc else None, "NO_DUMP" in text, "BAD_DUMP" in text)


class Driver:
	def __init__(self, root, path, board, defines):
		self.path = path
		self.board = board
		text = open(os.path.join(root, path), encoding="latin-1").read()
		self.text = strip_comments(text)
		joined = self.text.replace("\\\n", " ")
		self.defines = dict(defines)
		self.macros = {}
		for m in re.finditer(r"^[ \t]*#[ \t]*define[ \t]+([A-Za-z_][A-Za-z0-9_]*)[ \t]+(.*)$", joined, re.M):
			self.defines[m.group(1)] = m.group(2).strip()
			if "ROM_" in m.group(2):
				self.macros[m.group(1)] = m.group(2)
		self.roms = {}
		for m in re.finditer(r"ROM_START\(\s*(\w+)\s*\)(.*?)ROM_END", self.text, re.S):
			self.roms[m.group(1)] = m.group(2)
		self.configs = {}
		for m in re.finditer(r"void\s+(\w+)::(\w+)\(\s*machine_config\s*&\s*config\s*\)\s*\{", self.text):
			depth, j = 1, m.end()
			while depth:
				depth += {"{": 1, "}": -1}.get(self.text[j], 0)
				j += 1
			self.configs[m.group(2)] = self.text[m.end():j - 1]
		self.games = []
		for m in re.finditer(r"^GAMEL?\s*\((.*)\)\s*$", self.text, re.M):
			a = split_args(m.group(1))
			self.games.append({"name": a[1], "parent": a[2], "machine": a[3], "flags": a[10]})

	def config_text(self, name, seen=None):
		# A machine configuration with the configurations it starts from.
		seen = seen or set()
		if name in seen or name not in self.configs:
			return ""
		seen.add(name)
		body = self.configs[name]
		for m in re.finditer(r"^\s*(\w+)\(\s*config\s*\)\s*;", body, re.M):
			body += self.config_text(m.group(1), seen)
		return body

	def features(self, machine):
		body = self.config_text(machine)
		f = []
		if "M1COMM(" in body:
			f.append("MDL_LINK")
		if "DSBZ80(" in body:
			f.append("MDL_DSB")
		if "SEGA_MODEL1IO2(" in body:
			f.append("MDL_IO2")
		if "I386SX(" in body:
			f.append("MDL_TRACKER")
		return f

	def steps(self, game, regions):
		# The set's ROM_START block as load steps.
		body = self.roms.get(game)
		if body is None:
			fail(game + " has no ROM_START block")
		out = []
		last = None
		region = None

		def walk(text):
			nonlocal last, region
			for name, args in calls(text):
				if args is None:
					if name in self.macros:
						walk(self.macros[name])
					continue
				if name in ("ROM_REGION", "ROM_REGION16_LE", "ROM_REGION16_BE", "ROM_REGION32_LE", "ROM_REGION32_BE", "ROM_REGION64_LE", "ROM_REGION64_BE"):
					size = number(args[0], self.defines)
					tag = string(args[1], self.defines)
					flags = args[2] if len(args) > 2 else "0"
					fill = 0xff if "ROMREGION_ERASEFF" in flags else 0
					if tag not in regions:
						regions.append(tag)
					region = tag
					out.append(("MDL_STEP_REGION", regions.index(tag), None, 0, 0, size, 0, 0, fill))
					last = None
				elif name in LOADS:
					group, skip, swap = LOADS[name]
					crc, nodump, bad = hashes(args[3])
					if region is None:
						fail(game + ": a ROM before any region")
					flags = (["MDL_ROM_SWAP"] if swap else []) + (["MDL_ROM_NODUMP"] if nodump else []) + (["MDL_ROM_BADDUMP"] if bad else [])
					last = (string(args[0], self.defines), crc or 0, number(args[2], self.defines), group, skip, flags)
					out.append(("MDL_STEP_LOAD", regions.index(region), last[0], last[1], number(args[1], self.defines), last[2], group, skip, flags))
				elif name == "ROM_RELOAD":
					if last is None:
						fail(game + ": ROM_RELOAD with no ROM before it")
					out.append(("MDL_STEP_LOAD", regions.index(region), last[0], last[1], number(args[0], self.defines), number(args[1], self.defines), last[3], last[4], last[5] + ["MDL_ROM_RELOAD"]))
				elif name in ("ROM_START", "ROM_END"):
					pass
				else:
					fail("%s: %s isn't known to mksets.py" % (game, name))

		walk(body)
		return out


def main():
	if len(sys.argv) != 2:
		sys.exit(__doc__)
	root = sys.argv[1]
	defines = read_defines([os.path.join(root, h) for h in HEADERS])
	regions = []
	sets = []
	steps = []
	for path, board in DRIVERS:
		d = Driver(root, path, board, defines)
		for g in d.games:
			first = len(steps)
			steps += d.steps(g["name"], regions)
			sets.append({
				"hash": zlib.crc32(g["name"].lower().encode()),
				"parent": 0 if g["parent"] == "0" else zlib.crc32(g["parent"].lower().encode()),
				"board": board,
				"features": d.features(g["machine"]) + (["MDL_NOT_WORKING"] if "MACHINE_NOT_WORKING" in g["flags"] else []),
				"first": first,
				"count": len(steps) - first,
			})
	hashes_seen = {}
	for s in sets:
		if s["hash"] in hashes_seen:
			fail("two sets' names have the same CRC-32")
		hashes_seen[s["hash"]] = True

	w = sys.stdout.write
	w("// Made by tools/mksets.py from MAME 0.289's ROM lists (%s); don't edit it by hand.\n" % ", ".join(p for p, _ in DRIVERS))
	w("// Sets and files are known by the CRC-32 of their names, not by the names.\n\n")
	w("enum MdlRegion {\n")
	for i, r in enumerate(regions):
		w("\tMDL_REGION_%s,  // \"%s\"\n" % (re.sub(r"[^A-Z0-9]", "_", r.upper()), r))
	w("\tMDL_REGIONS\n};\n\n")
	w("static const char* const mdlRegionTags[MDL_REGIONS] = {\n")
	for r in regions:
		w("\t\"%s\",\n" % r)
	w("};\n\n")
	w("static const struct MdlStep mdlSteps[] = {\n")
	for s in steps:
		op, region, name, crc, offset, length, group, skip, extra = s
		if op == "MDL_STEP_REGION":
			w("\t{ %s, %d, 0, 0, 0, 0x%x, 0, 0, 0x%02x },\n" % (op, region, length, extra))
		else:
			flags = " | ".join(extra) if extra else "0"
			w("\t{ %s, %d, 0x%08x, 0x%08x, 0x%x, 0x%x, %d, %d, %s },\n" % (op, region, zlib.crc32(name.lower().encode()), crc, offset, length, group, skip, flags))
	w("};\n\n")
	w("static const struct MdlSet mdlSets[] = {\n")
	for s in sets:
		features = " | ".join(s["features"]) if s["features"] else "0"
		w("\t{ 0x%08x, 0x%08x, %s, %s, %d, %d },\n" % (s["hash"], s["parent"], s["board"], features, s["first"], s["count"]))
	w("};\n")


main()
