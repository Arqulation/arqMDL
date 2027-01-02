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

Each set's controls are MAME's input ports as the set's I/O board reads them: what each bit of its
digital ports and each of its analog inputs is (a coin, a start, a button and whose, a stick's axis, a
pedal), with MAME's name for it and an analog input's range, its default and whether MAME reverses it.
"""

import os
import re
import sys
import zlib

# The drivers read, with the board each one's sets run on and the MAME classes (a pattern) of the sets
# taken from it.
DRIVERS = [
	("src/mame/sega/model1.cpp", "MDL_MODEL1", r"\w+"),
	("src/mame/sega/model2.cpp", "MDL_MODEL2O", r"model2o(_\w+)?_state"),
	("src/mame/sega/model2.cpp", "MDL_MODEL2A", r"model2a(_\w+)?_state"),
	("src/mame/sega/model2.cpp", "MDL_MODEL2B", r"model2b(_\w+)?_state"),
	("src/mame/sega/model2.cpp", "MDL_MODEL2C", r"model2c(_\w+)?_state"),
	# Model 3's steps, told apart by the machine configuration's reset (Driver.board_of)
	("src/mame/sega/model3.cpp", "MDL_MODEL3", r"model3_state"),
	# Namco's System 21, the later board with five signal processors
	("src/mame/namco/namcos21_c67.cpp", "MDL_NAMCO21", r"namcos21_c67_state"),
]

# Model 3's steps, by the MACHINE_RESET override its configuration names.
MODEL3_STEPS = {"model3_10": "MDL_MODEL3_10", "model3_15": "MDL_MODEL3_15", "model3_20": "MDL_MODEL3_20",
	"model3_21": "MDL_MODEL3_21"}

# Header files whose #define'd region names the drivers use.
HEADERS = ["src/mame/shared/segam1audio.h"]

# The boards a set's board carries that have ROMs of their own, which MAME keeps in a zip named after the
# board (not the set) and finds there or in the set's zips: the device type in a machine configuration,
# its source, its zip's name, the tag the set's configuration gives it, and the board each one is for.
DEVICES = [
	("SEGA_MODEL1IO", "src/mame/sega/model1io.cpp", "model1io", "ioboard"),
	("SEGA_MODEL1IO2", "src/mame/sega/model1io2.cpp", "model1io2", "ioboard"),
]

# The same for the chips with a ROM inside that every set of a board has: the source, the name of its
# ROM_START block, its zip's name and the tag its regions get here.
BOARD_DEVICES = {
	"MDL_NAMCO21": [
		("src/mame/namco/namco68.cpp", "namcoc68", "namcoc68", "c68"),
		("src/mame/namco/namco_dsp.cpp", "c67", "namcoc67", "c67"),
	],
}

# The regions left out: the contents of logic chips, which nothing reads.
UNREAD = ("plds",)

# The analog inputs that rest where they're left (the others rest at their default), and those that
# rest at the bottom of their range (pedals).
ANALOG = ("IPT_PADDLE", "IPT_PADDLE_V", "IPT_AD_STICK_X", "IPT_AD_STICK_Y", "IPT_AD_STICK_Z", "IPT_PEDAL", "IPT_PEDAL2",
	"IPT_PEDAL3", "IPT_DIAL", "IPT_DIAL_V", "IPT_TRACKBALL_X", "IPT_TRACKBALL_Y", "IPT_POSITIONAL", "IPT_POSITIONAL_V",
	"IPT_LIGHTGUN_X", "IPT_LIGHTGUN_Y")
PEDALS = ("IPT_PEDAL", "IPT_PEDAL2", "IPT_PEDAL3")

# The controls src/sets.h knows (MdlControlKind), by MAME's input types. A coin, a start and a service
# coin have their number in the type; the others take theirs (a button's) from it and their player from
# PORT_PLAYER. Other types are left out, as are unused bits.
CONTROLS = [
	(r"IPT_COIN(\d)", "MDL_CTL_COIN"),
	(r"IPT_START(\d)", "MDL_CTL_START"),
	(r"PORT_SERVICE_NO_TOGGLE|PORT_SERVICE|IPT_SERVICE", "MDL_CTL_TEST"),
	(r"IPT_SERVICE(\d)", "MDL_CTL_SERVICE"),
	(r"IPT_BUTTON(\d+)", "MDL_CTL_BUTTON"),
	(r"IPT_JOYSTICK_UP", "MDL_CTL_UP"),
	(r"IPT_JOYSTICK_DOWN", "MDL_CTL_DOWN"),
	(r"IPT_JOYSTICK_LEFT", "MDL_CTL_LEFT"),
	(r"IPT_JOYSTICK_RIGHT", "MDL_CTL_RIGHT"),
	# Twin sticks: the left one as a joystick, the right one as a second
	(r"IPT_JOYSTICKLEFT_UP", "MDL_CTL_UP"),
	(r"IPT_JOYSTICKLEFT_DOWN", "MDL_CTL_DOWN"),
	(r"IPT_JOYSTICKLEFT_LEFT", "MDL_CTL_LEFT"),
	(r"IPT_JOYSTICKLEFT_RIGHT", "MDL_CTL_RIGHT"),
	(r"IPT_JOYSTICKRIGHT_UP", "MDL_CTL_UP2"),
	(r"IPT_JOYSTICKRIGHT_DOWN", "MDL_CTL_DOWN2"),
	(r"IPT_JOYSTICKRIGHT_LEFT", "MDL_CTL_LEFT2"),
	(r"IPT_JOYSTICKRIGHT_RIGHT", "MDL_CTL_RIGHT2"),
	(r"IPT_AD_STICK_X", "MDL_CTL_STICK_X"),
	(r"IPT_AD_STICK_Y", "MDL_CTL_STICK_Y"),
	(r"IPT_AD_STICK_Z", "MDL_CTL_PADDLE_V"),  # a throttle lever
	(r"IPT_PADDLE", "MDL_CTL_PADDLE"),
	(r"IPT_PADDLE_V", "MDL_CTL_PADDLE_V"),
	(r"IPT_PEDAL", "MDL_CTL_PEDAL"),
	(r"IPT_PEDAL2", "MDL_CTL_PEDAL2"),
	(r"IPT_PEDAL3", "MDL_CTL_PEDAL3"),
	(r"IPT_LIGHTGUN_X", "MDL_CTL_GUN_X"),
	(r"IPT_LIGHTGUN_Y", "MDL_CTL_GUN_Y"),
]
ANALOG_CONTROLS = ("MDL_CTL_STICK_X", "MDL_CTL_STICK_Y", "MDL_CTL_PADDLE", "MDL_CTL_PADDLE_V", "MDL_CTL_PEDAL", "MDL_CTL_PEDAL2", "MDL_CTL_PEDAL3",
	"MDL_CTL_GUN_X", "MDL_CTL_GUN_Y")
# The light guns' ports, in the order of MAME's m_lightgun_ports (Model 2's, and the second I/O board's).
GUNS = ("P1_Y", "P1_X", "P2_Y", "P2_X")
# IPT_CUSTOM: bits a set's driver works out. Model 2's gearbox (MAME's <set>_gearbox_r, from its gear
# buttons) is read as IPT_GEARBOX (ports()), the others are left out.
IGNORED = ("IPT_UNUSED", "IPT_UNKNOWN", "IPT_CUSTOM", "PORT_DIPNAME", "PORT_DIPUNUSED_DIPLOC", "PORT_DIPUNUSED", "PORT_SERVICE_DIPLOC")
# Fields put over MAME's ports where MAME's are wrong, by the CRC-32 of the INPUT_PORTS block's name
# (the table holds no names), as (port, field). One family's rod cabinets: MAME leaves AN2 unused,
# so it reads 0xff, the line at full tension, and has the reel (AN3) a pedal resting at 0, which the
# game takes for winding backwards ("Winding opposite!"). The pot ranges the game's program starts
# with (low, centre, high: the slack pot's 0x06, 0x75, 0xe4 and the reel's 0x00, 0x80, 0xff) give
# the tension resting at 0x06 and rising to 0xe4, and the reel resting at its centre, wound forward
# to 0xff.
PORT_FIXES = {
	0x34604b30: [
		("AN2", [0xff, 0x06, "IPT_PEDAL2", 0x06, 0xe4, False, 1, "Line Tension"]),
		("AN3", [0xff, 0x80, "IPT_PEDAL", 0x80, 0xff, False, 1, "Reel"]),
	],
}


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
		self.inputs = {}
		for m in re.finditer(r"INPUT_PORTS_START\(\s*(\w+)\s*\)(.*?)INPUT_PORTS_END", self.text, re.S):
			self.inputs[m.group(1)] = m.group(2)
		self.games = []
		for m in re.finditer(r"^GAMEL?\s*\((.*)\)\s*$", self.text, re.M):
			a = split_args(m.group(1))
			self.games.append({"name": a[1], "parent": a[2], "machine": a[3], "input": a[4], "class": a[5], "init": a[6],
				"flags": a[10]})
		self.inits = {}
		for m in re.finditer(r"void\s+\w+::(init_\w+)\(\s*\)\s*\{", self.text):
			depth, j = 1, m.end()
			while depth:
				depth += {"{": 1, "}": -1}.get(self.text[j], 0)
				j += 1
			self.inits[m.group(1)] = self.text[m.end():j - 1]

	def init_text(self, name, seen=None):
		# A set's init function with the init functions it calls.
		seen = seen or set()
		if name in seen or name not in self.inits:
			return ""
		seen.add(name)
		body = self.inits[name]
		for m in re.finditer(r"\b(init_\w+)\(\s*\)\s*;", body):
			body += self.init_text(m.group(1), seen)
		return body

	def board_of(self, game):
		if self.board != "MDL_MODEL3":
			return self.board
		m = re.search(r"MCFG_MACHINE_RESET_OVERRIDE\(\s*model3_state\s*,\s*(\w+)\s*\)", self.config_text(game["machine"]))
		if not m or m.group(1) not in MODEL3_STEPS:
			fail(game["name"] + ": no Model 3 step")
		return MODEL3_STEPS[m.group(1)]

	def model3_features(self, game):
		# What a Model 3 set's init function adds to its board: where its 53C810 is (on Step 1.x), a
		# Step 2.x board with the first Real3D's PCI ID, and a second ROM bank at 0xc3000000. MAME's
		# patches to the program ROMs aren't taken, nor its MPC106 on some Step 1.x boards: every
		# Step 1.x board has the MPC105, as Supermodel has it (docs/OPEN-QUESTIONS.md).
		body = self.init_text(game["init"])
		f = []
		for m in re.finditer(r"install_readwrite_handler\(\s*(0x[0-9a-fA-F]+)\s*,[^;]*scsi_r", body):
			f.append({0xc0000000: "MDL_M3_SCSI_C0", 0xc1000000: "MDL_M3_SCSI_C1", 0xf9000000: "MDL_M3_SCSI_F9"}[int(m.group(1), 16)])
		if "m_step20_with_old_real3d = true" in body:
			f.append("MDL_M3_OLD_REAL3D")
		if "daytona2_rombank_w" in body:
			f.append("MDL_M3_ROM_BANK2")
		return f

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
		if "DSB2(" in body:
			f.append("MDL_DSB2")
		if "SEGA_MODEL1IO2(" in body:
			f.append("MDL_IO2")
		if "I386SX(" in body:
			f.append("MDL_TRACKER")
		if "SEGA315_5838_COMP(" in body:
			f.append("MDL_COMP5838")
		if "model2o_maxx_mem" in body:
			f.append("MDL_BOOT_PIC")
		if "m_key_matrix" in body:
			f.append("MDL_FOUR_PLAYERS")
		if "lightgun_mux_r" in body:
			f.append("MDL_SERIAL_GUNS")
		if "rchase2_drive_board_r" in body:
			f.append("MDL_DRIVE_ECHO")
		if re.search(r"drive_write_callback\(\)\.set\(\s*FUNC\(\s*\w+::r360_w\s*\)\s*\)", body):
			f.append("MDL_R360")
		return f

	def game_ports(self, name):
		# A set's ports: its INPUT_PORTS block's, with PORT_FIXES put over them.
		ports = self.ports(name)
		for tag, field in PORT_FIXES.get(zlib.crc32(name.encode()), []):
			ports[tag] = [f for f in ports.get(tag, []) if not f[0] & field[0]] + [list(field)]
		return ports

	def ports(self, name, ports=None, seen=None):
		# An INPUT_PORTS block's ports, each a list of its fields (mask, default, type, minimum, maximum,
		# reversed, player, name), with the blocks it includes and the changes it makes to them.
		ports = {} if ports is None else ports
		seen = seen or set()
		if name in seen or name not in self.inputs:
			fail("no INPUT_PORTS block " + name)
		seen.add(name)
		port = None
		for call, args in calls(self.inputs[name]):
			if args is None:
				if call == "PORT_REVERSE" and port:
					port[-1][5] = True
				continue
			if call == "PORT_INCLUDE":
				self.ports(args[0], ports, seen)
				port = None
			elif call == "PORT_START":
				port = ports[string(args[0], self.defines)] = []
			elif call == "PORT_MODIFY":
				port = ports.setdefault(string(args[0], self.defines), [])
			elif call in ("PORT_BIT", "PORT_DIPNAME", "PORT_DIPUNUSED_DIPLOC", "PORT_DIPUNUSED", "PORT_SERVICE_NO_TOGGLE", "PORT_SERVICE",
					"PORT_SERVICE_DIPLOC"):
				if port is None:
					fail(name + ": " + call + " outside a port")
				mask = number(args[0], self.defines)
				default = {"IP_ACTIVE_LOW": 0xffffffff, "IP_ACTIVE_HIGH": 0}.get(args[1].strip())
				if default is None:
					default = number(args[1], self.defines)
				kind = args[2].strip() if call == "PORT_BIT" else call
				# A field put over others replaces them where they meet.
				port[:] = [f for f in port if not f[0] & mask]
				port.append([mask, default & mask, kind, None, None, False, 1, None])
			elif call == "PORT_PLAYER" and port:
				port[-1][6] = number(args[0], self.defines)
			elif call == "PORT_NAME" and port:
				port[-1][7] = string(args[0], self.defines)
			elif call == "PORT_CUSTOM_MEMBER" and port:
				if "_gearbox_r" in args[0]:
					port[-1][2] = "IPT_GEARBOX"
				# One set's start buttons, read through the switch that also picks which two of its four
				# players' ports are read: with the first two picked (all two pads give), START1 and START2.
				start = re.search(r"start_in_r<\s*(\d+)\s*>", args[0])
				if start:
					port[-1][2] = "IPT_START%d" % (int(start.group(1)) + 1)
			elif call == "PORT_MINMAX" and port:
				port[-1][3] = number(args[0], self.defines)
				port[-1][4] = number(args[1], self.defines)
		return ports

	@staticmethod
	def stick_rest(kind, v, low, high):
		# MAME scales a stick whose default is an end of its range over the whole range (its "single
		# scale"), so that it rests in the middle of it, not at its default.
		if kind not in PEDALS and v in (low, high):
			return (low + high + 1) // 2
		return v

	def resting(self, ports, tag):
		# What a port reads with nothing pressed or moved, as MAME reads it.
		if tag not in ports:
			fail("no port " + tag)
		value = 0
		for mask, default, kind, low, high, reverse, _, _ in ports[tag]:
			shift = (mask & -mask).bit_length() - 1
			if kind in ANALOG:
				full = mask >> shift
				low = 0 if low is None else low
				high = full if high is None else high
				v = low if kind in PEDALS else self.stick_rest(kind, default >> shift, low, high)
				# MAME reverses an axis about its default: one that rests at an end of its range (a
				# pedal) rests at the other end, and one that rests between them (a stick) stays put.
				if reverse and (kind in PEDALS or v in (low, high)):
					v = low + high - v
				value |= (v << shift) & mask
			else:
				value |= default
		return value & 0xff

	def wiring(self, body):
		# What the I/O board's inputs are given, as (analog, input, how, the port's tag or the constant):
		# the Model 1 I/O board's in_callback<0 to 2> and an_callback<0 to 7>, or on 2A-CRX and later
		# the 315-5649's ports B, C and D (port B through MAME's in0_r, which reads IN0) and its eight
		# analog inputs. One set's ports C and D read two of its four players' ports, picked by a bit of
		# port F (MAME's m_player_in, "IN_P1" on): with the first two picked, IN_P1 and IN_P2. The
		# configuration nearer the set comes first in body, and is the one that counts.
		found = []
		for m in re.finditer(r"ioboard\.(in|an)_callback<\s*(\d+)\s*>\(\)\.(set_ioport|set_constant|set)\(\s*([^)]*?)\s*\)", body):
			found.append((m.start(), m.group(1) == "an", int(m.group(2)), m.group(3), m.group(4)))
		for m in re.finditer(r"\b(?:io\.|m_io->)(?:in_p([bcd])_callback|an_port_callback<\s*(\d+)\s*>)\(\)\.(set_ioport|set_constant|set)\(\s*(.*?)\s*\)\s*;", body):
			how, arg = m.group(3), m.group(4)
			if how == "set":
				player = re.search(r"m_player_in\[(.*?)\]->read", arg)
				if "in0_r" in arg or "model3_state::input_r" in arg:
					how, arg = "set_ioport", '"IN0"'
				elif player:
					index = eval(re.sub(r"m_key_matrix", "0", player.group(1)), {"__builtins__": {}})
					how, arg = "set_ioport", '"IN_P%d"' % (index + 1)
			if m.group(1):
				found.append((m.start(), False, "bcd".index(m.group(1)), how, arg))
			else:
				found.append((m.start(), True, int(m.group(2)), how, arg))
		# System 21's C68: its ports B, C and H as the three digital ones (the DIP switches, its fourth, are
		# the board's), and its eight analog inputs.
		for m in re.finditer(r"m_c68->(?:in_p([bch])_callback|an(\d)_in_cb)\(\)\.(set_ioport)\(\s*(.*?)\s*\)\s*;", body):
			if m.group(1):
				found.append((m.start(), False, "bch".index(m.group(1)), m.group(3), m.group(4)))
			else:
				found.append((m.start(), True, int(m.group(2)), m.group(3), m.group(4)))
		seen = set()
		out = []
		for _, analog, i, how, arg in sorted(found):
			if (analog, i) not in seen:
				seen.add((analog, i))
				out.append((analog, i, how, arg))
		return out

	def controls_of(self, game):
		# The controls the set's I/O board reads, as (kind, player, number, input, bit, the bit's value when
		# pressed, low, high, default, reversed, name): a digital one is a bit of one of the three digital
		# ports, an analog one one of the eight analog inputs, with its range and default. A pedal or a
		# paddle without a name of its own is named after its port ("Brake"). An input given a constant
		# or a function of the driver's has no controls (and hides one the configuration it includes
		# gives); an R360 cabinet's controller reports the throttle (MAME's r360_w reads THROTTLE), as
		# the input MDL_INPUT_THROTTLE (8).
		body = self.config_text(game["machine"])
		ports = self.game_ports(game["input"])
		wired = [("an" if analog else "in", i, string(arg, self.defines))
			for analog, i, how, arg in self.wiring(body) if how == "set_ioport"]
		if "MDL_R360" in self.features(game["machine"]):
			wired.append(("an", 8, "THROTTLE"))
		# Light guns: the second I/O board's FPGA (its set_lightgun_*_tag), or 2A-CRX's 315-5649 serial
		# channel 2 (MAME's lightgun_mux_r, which reads m_lightgun_ports).
		for m in re.finditer(r"ioboard\.set_lightgun_(p[12][xy])_tag\(\s*([^)]*?)\s*\)", body):
			wired.append(("gun", GUNS.index(m.group(1).upper().replace("X", "_X").replace("Y", "_Y")), string(m.group(2), self.defines)))
		if "lightgun_mux_r" in body:
			wired += [("gun", n, tag) for n, tag in enumerate(GUNS)]
		controls = []
		for direction, i, tag in wired:
			analog = direction != "in"
			for mask, default, kind, low, high, reverse, player, name in ports[tag]:
				if kind in IGNORED:
					continue
				if self.board == "MDL_NAMCO21" and kind.startswith("IPT_SERVICE"):
					# 1 is the service coin's and 2 the test switch; one set's 3 and 4 are its makers' own, for testing
					kind = {"IPT_SERVICE1": kind, "IPT_SERVICE2": "IPT_SERVICE"}.get(kind)
					if kind is None:
						continue
					name = None
				shift = (mask & -mask).bit_length() - 1
				if kind == "IPT_GEARBOX":
					# Gear up and down for MAME's five gear buttons, on the port's bits the gear goes in.
					controls.append(("MDL_CTL_GEAR_DOWN", 1, 0, i, shift, 0, 0, 0, 0, False, "Gear Down"))
					controls.append(("MDL_CTL_GEAR_UP", 1, 0, i, shift, 0, 0, 0, 0, False, "Gear Up"))
					continue
				for pattern, ctl in CONTROLS:
					c = re.fullmatch(pattern, kind)
					if c:
						break
				else:
					fail("%s: no control for %s" % (game["name"], kind))
				number_ = int(c.group(1)) if c.groups() else 0
				if ctl in ("MDL_CTL_COIN", "MDL_CTL_START", "MDL_CTL_SERVICE"):
					player = number_
				if analog and kind not in ANALOG:
					fail("%s: %s on a %s input" % (game["name"], kind, direction))
				if (direction == "gun") != (kind in ("IPT_LIGHTGUN_X", "IPT_LIGHTGUN_Y")):
					fail("%s: %s on a %s input" % (game["name"], kind, direction))
				at = i
				if not analog and kind in ANALOG:
					# A pedal that is a whole digital port (one set's hand brake).
					if mask != 0xff:
						fail("%s: %s on part of a digital port" % (game["name"], kind))
					analog, at = True, 16 + i
				if name:
					# The public text names no games: one set's view buttons are named after its game,
					# and are called "View" with their number here.
					for g in self.games:
						name = re.sub(r"(?<![a-z])%s(\d*)(?![a-z])" % re.escape(g["name"]),
							lambda v: "View" + (" " + v.group(1) if v.group(1) else ""), name, flags=re.I)
				if analog:
					full = mask >> shift
					if not name and ctl in ("MDL_CTL_PADDLE", "MDL_CTL_PEDAL", "MDL_CTL_PEDAL2", "MDL_CTL_PEDAL3"):
						name = tag.capitalize()
					controls.append((ctl, player, number_, at, 0, 0, 0 if low is None else low, full if high is None else high,
						self.stick_rest(kind, default >> shift, 0 if low is None else low, full if high is None else high),
						reverse, name))
				else:
					for b in range(8):
						if mask >> b & 1:
							controls.append((ctl, player, number_, i, b, 0 if default >> b & 1 else 1, 0, 0, 0, False, name))
		return sorted(controls, key=lambda c: (c[0] in ANALOG_CONTROLS, c[3], c[4]))

	def inputs_of(self, game):
		# The I/O board's digital inputs (three) and analog ones (eight) at rest: what each of its
		# callbacks gives in the set's configuration (0xff where one isn't connected, as MAME's are).
		body = self.config_text(game["machine"])
		ports = self.game_ports(game["input"])
		digital, analog = [None] * 3, [None] * 8
		for is_analog, i, how, arg in self.wiring(body):
			table = analog if is_analog else digital
			if how == "set_constant":
				table[i] = number(arg, self.defines) & 0xff
			elif how == "set_ioport":
				table[i] = self.resting(ports, string(arg, self.defines))
		return [0xff if v is None else v for v in digital], [0xff if v is None else v for v in analog]

	def device(self, game):
		# The board with ROMs of its own that the set has (its I/O board), and the BIOS it starts.
		body = self.config_text(game["machine"])
		found = None
		for kind, path, zipname, tag in DEVICES:
			at = body.find(kind + "(")
			if at >= 0 and (found is None or at < found[0]):
				found = (at, kind, path, zipname, tag)
		if found is None:
			return None
		_, kind, path, zipname, tag = found
		bios = re.search(re.escape(tag) + r"\.set_default_bios_tag\(\s*\"(\w+)\"\s*\)", body)
		return path, zipname, tag, bios.group(1) if bios else None

	def steps(self, game, regions):
		# The set's ROM_START block as load steps.
		body = self.roms.get(game)
		if body is None:
			fail(game + " has no ROM_START block")
		out = []
		last = None
		region = None
		bios = {}

		def walk(text):
			nonlocal last, region, bios
			unread = False
			for name, args in calls(text):
				if args is None:
					if name in self.macros:
						walk(self.macros[name])
					continue
				if name.startswith("ROM_REGION"):
					unread = string(args[1], self.defines) in UNREAD
				if unread:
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
				elif name == "ROM_COPY":
					# A part of a region copied into the region being made.
					source = string(args[0], self.defines)
					if region is None or source not in regions:
						fail(game + ": ROM_COPY from a region not made yet")
					out.append(("MDL_STEP_COPY", regions.index(region), regions.index(source), number(args[1], self.defines),
						number(args[2], self.defines), number(args[3], self.defines), 0, 0, []))
				elif name == "ROM_LOAD_VROM":
					# Model 3's video ROMs: a word, then 14 bytes passed over (its ROM_GROUPWORD | ROM_SKIP(14))
					crc, nodump, bad = hashes(args[3])
					flags = (["MDL_ROM_NODUMP"] if nodump else []) + (["MDL_ROM_BADDUMP"] if bad else [])
					last = (string(args[0], self.defines), crc or 0, number(args[2], self.defines), 2, 14, flags)
					out.append(("MDL_STEP_LOAD", regions.index(region), last[0], last[1], number(args[1], self.defines), last[2], 2, 14, flags))
				elif name == "ROM_FILL":
					# Only zeros into a region made of zeros: nothing to do
					if number(args[2], self.defines) != 0 or out[-1][0] != "MDL_STEP_REGION" or out[-1][8] != 0:
						fail(game + ": a ROM_FILL mksets.py doesn't read")
				elif name == "ROM_DEFAULT_BIOS":
					bios["default"] = string(args[0], self.defines)
				elif name == "ROM_SYSTEM_BIOS":
					bios[number(args[0], self.defines)] = string(args[1], self.defines)
				elif name == "ROMX_LOAD":
					# Only the default BIOS's files (a drive board's ROM, in Model 2's sets).
					m = re.search(r"ROM_BIOS\(\s*(\d+)\s*\)", args[4])
					if m and bios.get(int(m.group(1))) != bios.get("default", bios.get(0)):
						continue
					group, skip, swap = 1, 0, False
					if "ROM_GROUPWORD" in args[4] or "ROM_SKIP" in args[4] or "ROM_REVERSE" in args[4]:
						fail(game + ": a ROMX_LOAD with flags mksets.py doesn't read")
					crc, nodump, bad = hashes(args[3])
					flags = (["MDL_ROM_NODUMP"] if nodump else []) + (["MDL_ROM_BADDUMP"] if bad else [])
					last = (string(args[0], self.defines), crc or 0, number(args[2], self.defines), group, skip, flags)
					out.append(("MDL_STEP_LOAD", regions.index(region), last[0], last[1], number(args[1], self.defines), last[2], group, skip, flags))
				elif name == "ROM_PARAMETER":
					# The 315-5881's key (the only one Model 2's sets give).
					if string(args[0], self.defines) != ":315_5881:key":
						fail(game + ": a ROM_PARAMETER mksets.py doesn't read")
					out.append(("MDL_STEP_KEY", 0, None, int(string(args[1], self.defines), 16), 0, 0, 0, 0, []))
				elif name in ("ROM_START", "ROM_END"):
					pass
				else:
					fail("%s: %s isn't known to mksets.py" % (game, name))

		walk(body)
		return out


def device_steps(root, path, zipname, tag, bios, regions, devices, block=None):
	# The steps that load a board's own ROMs: where to look (its zip), then its regions, with only the
	# files of the BIOS the set starts (or the board's default).
	text = strip_comments(open(os.path.join(root, path), encoding="latin-1").read())
	m = re.search(r"ROM_START\(\s*" + re.escape(block or zipname) + r"\s*\)(.*?)ROM_END", text, re.S)
	if not m:
		fail(path + " has no ROM_START block for " + zipname)
	if zipname not in devices:
		devices.append(zipname)
	out = [("MDL_STEP_ZIP", devices.index(zipname), zipname, 0, 0, 0, 0, 0, None)]
	names = {}
	default = None
	region = None
	loads = []
	for name, args in calls(m.group(1)):
		if args is None:
			continue
		if name in ("ROM_REGION", "ROM_REGION16_BE"):
			region = tag + ":" + string(args[1], {})
			if region not in regions:
				regions.append(region)
			fill = 0xff if "ROMREGION_ERASEFF" in (args[2] if len(args) > 2 else "") else 0
			out.append(("MDL_STEP_REGION", regions.index(region), None, 0, 0, number(args[0], {}), 0, 0, fill))
		elif name == "ROM_DEFAULT_BIOS":
			default = string(args[0], {})
		elif name == "ROM_SYSTEM_BIOS":
			names[string(args[1], {})] = number(args[0], {})
		elif name == "ROMX_LOAD":
			which = re.search(r"ROM_BIOS\(\s*(\d+)\s*\)", args[4] if len(args) > 4 else "")
			crc, nodump, bad = hashes(args[3])
			flags = (["MDL_ROM_NODUMP"] if nodump else []) + (["MDL_ROM_BADDUMP"] if bad else [])
			load = ("MDL_STEP_LOAD", regions.index(region), string(args[0], {}), crc or 0, number(args[1], {}), number(args[2], {}), 1, 0, flags)
			loads.append((int(which.group(1)) if which else None, len(out)))
			out.append(load)
		elif name in ("ROM_LOAD",):
			crc, nodump, bad = hashes(args[3])
			out.append(("MDL_STEP_LOAD", regions.index(region), string(args[0], {}), crc or 0, number(args[1], {}), number(args[2], {}), 1, 0, []))
		else:
			fail("%s: %s isn't known to mksets.py" % (zipname, name))
	bios = bios or default
	if block:
		return out
	if bios not in names:
		fail("%s has no BIOS %s" % (zipname, bios))
	drop = {at for which, at in loads if which is not None and which != names[bios]}
	return [step for i, step in enumerate(out) if i not in drop]


# The regions of boards that belong to the cabinet rather than the game's revision.
CABINET_REGIONS = ("drivebd", "ffcpu")


def main():
	if len(sys.argv) != 2:
		sys.exit(__doc__)
	root = sys.argv[1]
	defines = read_defines([os.path.join(root, h) for h in HEADERS])
	regions = []
	devices = []
	sets = []
	steps = []
	controls = []
	cabinet = {}  # (set, region tag): its steps for that region, for the set's clones
	for path, board, classes in DRIVERS:
		d = Driver(root, path, board, defines)
		for g in d.games:
			if not re.fullmatch(classes, g["class"]):
				continue
			first = len(steps)
			steps += d.steps(g["name"], regions)
			# A cabinet's own boards (the drive or force-feedback board) belong to the cabinet, not the
			# game's revision: a clone MAME lists without them takes its parent's (the parent's zip holds
			# the files).
			own = {step[1] for step in steps[first:] if step[0] in ("MDL_STEP_REGION", "MDL_STEP_LOAD")}
			for tag in CABINET_REGIONS:
				if tag in regions and regions.index(tag) not in own:
					steps += cabinet.get((g["parent"], tag), [])
			for tag in CABINET_REGIONS:
				if tag in regions:
					mine = [step for step in steps[first:] if step[0] in ("MDL_STEP_REGION", "MDL_STEP_LOAD") and
						step[1] == regions.index(tag)]
					if mine:
						cabinet[(g["name"], tag)] = mine
			device = d.device(g)
			if device:
				steps += device_steps(root, device[0], device[1], device[2], device[3], regions, devices)
			for path_, block, zipname, tag in BOARD_DEVICES.get(d.board, []):
				steps += device_steps(root, path_, zipname, tag, None, regions, devices, block)
			digital, analog = d.inputs_of(g)
			own = d.controls_of(g)
			sets.append({
				"firstControl": len(controls),
				"controls": len(own),
				"hash": zlib.crc32(g["name"].lower().encode()),
				"parent": 0 if g["parent"] == "0" else zlib.crc32(g["parent"].lower().encode()),
				"board": d.board_of(g),
				"features": d.features(g["machine"]) + d.model3_features(g) +
					(["MDL_NOT_WORKING"] if "MACHINE_NOT_WORKING" in g["flags"] else []),
				"first": first,
				"count": len(steps) - first,
				"digital": digital,
				"analog": analog,
			})
			controls += own
	hashes_seen = {}
	for s in sets:
		if s["hash"] in hashes_seen:
			fail("two sets' names have the same CRC-32")
		hashes_seen[s["hash"]] = True

	w = sys.stdout.write
	w("// Made by tools/mksets.py from MAME 0.289's ROM lists (%s); don't edit it by hand.\n" % ", ".join(dict.fromkeys(p for p, _, _ in DRIVERS)))
	w("// Sets and files are known by the CRC-32 of their names, not by the names.\n\n")
	w("enum MdlRegion {\n")
	for i, r in enumerate(regions):
		w("\tMDL_REGION_%s,  // \"%s\"\n" % (re.sub(r"[^A-Z0-9]", "_", r.upper()), r))
	w("\tMDL_REGIONS\n};\n\n")
	w("static const char* const mdlRegionTags[MDL_REGIONS] = {\n")
	for r in regions:
		w("\t\"%s\",\n" % r)
	w("};\n\n")
	w("// The zips of the boards with ROMs of their own (MAME's device ROM sets), which hold no game's files.\n")
	w("enum { MDL_DEVICES = %d };\n\n" % len(devices))
	w("static const char* const mdlDeviceZips[MDL_DEVICES] = {\n")
	for z in devices:
		w("\t\"%s\",\n" % z)
	w("};\n\n")
	w("static const struct MdlStep mdlSteps[] = {\n")
	for s in steps:
		op, region, name, crc, offset, length, group, skip, extra = s
		if op == "MDL_STEP_ZIP":
			w("\t{ %s, %d, 0x%08x, 0, 0, 0, 0, 0, 0 },\n" % (op, region, zlib.crc32(name.lower().encode())))
		elif op == "MDL_STEP_COPY":
			w("\t{ %s, %d, %d, 0x%x, 0x%x, 0x%x, 0, 0, 0 },\n" % (op, region, name, crc, offset, length))
		elif op == "MDL_STEP_KEY":
			w("\t{ %s, 0, 0, 0x%08x, 0, 0, 0, 0, 0 },\n" % (op, crc))
		elif op == "MDL_STEP_REGION":
			w("\t{ %s, %d, 0, 0, 0, 0x%x, 0, 0, 0x%02x },\n" % (op, region, length, extra))
		else:
			flags = " | ".join(extra) if extra else "0"
			w("\t{ %s, %d, 0x%08x, 0x%08x, 0x%x, 0x%x, %d, %d, %s },\n" % (op, region, zlib.crc32(name.lower().encode()), crc, offset, length, group, skip, flags))
	w("};\n\n")
	w("static const struct MdlControl mdlControls[] = {\n")
	for kind, player, number_, i, bit, on, low, high, default, reverse, name in controls:
		w("\t{ %s, %d, %d, %d, %d, %d, 0x%02x, 0x%02x, 0x%02x, %s, %s },\n" % (kind, player, number_, i, bit, on, low, high, default,
			"true" if reverse else "false", '"%s"' % name.replace("\\", "\\\\").replace('"', '\\"') if name else "NULL"))
	w("};\n\n")
	w("static const struct MdlSet mdlSets[] = {\n")
	for s in sets:
		features = " | ".join(s["features"]) if s["features"] else "0"
		w("\t{ 0x%08x, 0x%08x, %s, %s, %d, %d, { %s }, { %s }, %d, %d },\n" % (s["hash"], s["parent"], s["board"], features, s["first"],
			s["count"], ", ".join("0x%02x" % v for v in s["digital"]), ", ".join("0x%02x" % v for v in s["analog"]), s["firstControl"],
			s["controls"]))
	w("};\n")


main()
