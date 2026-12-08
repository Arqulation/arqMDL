-- Copyright (c) 2026 Magnominus
-- SPDX-License-Identifier: GPL-2.0-or-later
--
-- MAME's side of the V60 lockstep test (tools/v60fuzz.c makes the tests and runs them on arqMDL's V60):
-- on a running Model 1 board, one test a frame, each loaded into RAMB as v60fuzz.c lays it out, with the
-- V60's registers set as v60fuzz.c sets them, traced in tools/mametrace.lua's format (an "N index" line
-- before each test's; MAME's disassembly of each instruction is on the line after it) until it reaches
-- END, and the bytes it wrote recorded:
--
--   ARQ_FUZZ_DIR=dir [ARQ_FUZZ_FIRST=index ARQ_FUZZ_COUNT=count ARQ_FUZZ_FRAME=frame] \
--     mame <set> -debug -debugger none -autoboot_script tools/v60fuzz.lua -autoboot_delay 0 \
--     -video none -sound none -nothrottle ...
--
-- reads dir/tests.bin and writes dir/mame.tr and dir/mame.end (a line a test: its index, then address=byte
-- for each byte it wrote, by address). The tests start at frame ARQ_FUZZ_FRAME (40 by default, once the
-- set has started), the first of them run once untraced first (the V60 was in the set's own code).

local dir = os.getenv("ARQ_FUZZ_DIR")
local first = tonumber(os.getenv("ARQ_FUZZ_FIRST") or "0")
local count = tonumber(os.getenv("ARQ_FUZZ_COUNT") or "1000000000")
local startFrame = tonumber(os.getenv("ARQ_FUZZ_FRAME") or "40")

local RAM_BASE, RAM_SIZE = 0x500000, 0x40000
local CODE, CODE_BYTES, END, STOP, SBR_TABLE = 0x520000, 64, 0x520100, 0x520180, 0x521000
local TEST_BYTES = 32 * 4 + 6 * 4 + CODE_BYTES

local machine = manager.machine
local debugger = machine.debugger
local cpu = machine.devices[":maincpu"]
local space = cpu.spaces["program"]

local tests = io.open(dir .. "/tests.bin", "rb"):read("a")

-- Where ours stopped each test that read outside the RAM: MAME is stopped before that instruction (a
-- breakpoint there for the test), so that it doesn't run it on what it read.
local escapes = {}
for line in io.lines(dir .. "/ours.end") do
	local i, stop, pc = line:match("^(%d+) (%a+) %d+ %x+ (%x+)")
	if stop == "read" then
		escapes[tonumber(i)] = tonumber(pc, 16)
	end
end
local testCount = #tests // TEST_BYTES
local last = math.min(testCount, first + count) - 1
-- Added to (tools/v60fuzz.py starts MAME again past a test it stopped at).
local ends = io.open(dir .. "/mame.end", "a")
local trace = io.open(dir .. "/mame.tr", "a")
local testTrace = dir .. "/mame-test.tr"  -- one test's, copied into mame.tr after it

-- The RAM as every test starts it, but for the code: v60fuzz.c's makeImage.
local image = {}
local function ramAddress(r)
	return RAM_BASE + r % (RAM_SIZE - 0x100)
end
do
	local x = 0x2545f491
	for a = 0, RAM_SIZE - 4, 4 do
		x = x ~ ((x << 13) & 0xffffffff)
		x = x ~ (x >> 17)
		x = x ~ ((x << 5) & 0xffffffff)
		local v = x
		if (v & 0xf) < 4 then
			v = ramAddress(v >> 8)
		end
		image[a] = v & 0xff
		image[a + 1] = (v >> 8) & 0xff
		image[a + 2] = (v >> 16) & 0xff
		image[a + 3] = (v >> 24) & 0xff
	end
	for a = CODE - RAM_BASE, END - RAM_BASE - 1 do
		image[a] = 0xcd  -- NOP
	end
	-- BR to the next, which branches to itself
	image[END - RAM_BASE], image[END - RAM_BASE + 1], image[END - RAM_BASE + 2], image[END - RAM_BASE + 3] = 0x6a, 0x02, 0x6a, 0x00
	for a = STOP - RAM_BASE, STOP - RAM_BASE + 0x3f do
		image[a] = 0xcd  -- NOPs, then a branch to itself
	end
	image[STOP - RAM_BASE + 0x40], image[STOP - RAM_BASE + 0x41] = 0x6a, 0x00
	for v = 0, 255 do
		local a = SBR_TABLE - RAM_BASE + 4 * v
		image[a], image[a + 1], image[a + 2], image[a + 3] = END & 0xff, (END >> 8) & 0xff, (END >> 16) & 0xff, 0
	end
end

-- The bytes the V60 writes in the RAM, by address (only while a test runs).
local written = {}
local recording = false
arqFuzzTap = space:install_write_tap(RAM_BASE, RAM_BASE + RAM_SIZE - 1, "v60fuzz", function(offset, data, mask)
	if recording then
		if mask & 0x00ff ~= 0 then
			written[offset] = data & 0xff
		end
		if mask & 0xff00 ~= 0 then
			written[offset + 1] = (data >> 8) & 0xff
		end
	end
end)

local function u32(i, at)
	return string.unpack("<I4", tests, i * TEST_BYTES + at + 1)
end

local function setState(name, value)
	cpu.state[name].value = value
end

-- Loads test i: puts back what the last test wrote, writes the code, sets the registers as v60fuzz.c's
-- setUp does (the PSW first: writing it switches stacks).
local function load(i)
	recording = false
	for a, _ in pairs(written) do
		space:write_u8(a, image[a - RAM_BASE])
	end
	written = {}
	for b = 0, CODE_BYTES - 1 do
		space:write_u8(CODE + b, tests:byte(i * TEST_BYTES + 32 * 4 + 6 * 4 + b + 1))
	end
	setState("PSW", u32(i, 32 * 4))
	for r = 0, 28 do
		setState("R" .. r, u32(i, 4 * r))
	end
	setState("AP", u32(i, 4 * 29))
	setState("FP", u32(i, 4 * 30))
	setState("SP", u32(i, 4 * 31))
	setState("ISP", u32(i, 32 * 4 + 4))
	for l = 0, 3 do
		setState("L" .. l .. "SP", u32(i, 32 * 4 + 8 + 4 * l))
	end
	setState("SBR", SBR_TABLE)
	setState("TR", 0)
	setState("SYCW", 0x70)
	setState("TKCW", 0xe000)
	setState("PIR", 0x6000)
	setState("PSW2", 0xf002)
	for n = 0, 3 do
		setState("ATBR" .. n, 0)
		setState("ATLR" .. n, 0)
	end
	setState("TRMODE", 0)
	for n = 0, 1 do
		setState("ADTR" .. n, 0)
		setState("ADTMR" .. n, 0)
	end
	setState("PC", CODE)
	recording = true
end

local format = "T %08X %08X"
local args = "pc,psw"
for r = 0, 28 do
	format = format .. " %08X"
	args = args .. ",r" .. r
end
format = format .. " %08X %08X %08X %d\\n"
args = args .. ",ap,fp,sp,totalcycles"

-- END stops the trace: a breakpoint there turns it off and goes on (the V60 then loops just past END,
-- untraced, until the next frame).
local function setEnd()
	debugger:command(string.format("bpset %x,1,{trace off,maincpu;g}", END))
end
setEnd()

-- Sends the V60 to STOP, written there again first: a test can have written over it.
local toStop = {"trace off,maincpu"}
for a = STOP, STOP + 0x3c, 4 do
	toStop[#toStop + 1] = string.format("d@%x=cdcdcdcd", a)
end
toStop[#toStop + 1] = string.format("w@%x=6a", STOP + 0x40)
toStop[#toStop + 1] = string.format("pc=%x", STOP)
toStop[#toStop + 1] = "g"
toStop = "{" .. table.concat(toStop, ";") .. "}"

local escapeBreakpoint = false

local function clearEscape()
	if escapeBreakpoint then
		-- All of them, and END's again (MAME numbers breakpoints with its watchpoints and registerpoints).
		debugger:command("bpclear")
		setEnd()
		escapeBreakpoint = false
	end
end

-- Where ours read outside the RAM in test i, MAME is stopped before the instruction runs.
local function setEscape(i)
	clearEscape()
	local pc = escapes[i]
	if pc and (pc & 0xffffff) >= RAM_BASE and (pc & 0xffffff) < RAM_BASE + RAM_SIZE then
		-- At the PC as it is: the debugger compares the V60's whole 32 bits (the top byte isn't on the bus).
		debugger:command(string.format("bpset %x,1,%s", pc, toStop))
		escapeBreakpoint = true
	end
end

local function finish(i)
	debugger:command("trace off,maincpu")
	clearEscape()
	local f = io.open(testTrace, "r")
	trace:write("N ", i, "\n")
	local n = 0
	if f then
		-- A test that doesn't reach END in MAME is traced to the frame's end: its first 2000 lines (1000 instructions) are enough.
		for l in f:lines() do
			trace:write(l, "\n")
			n = n + 1
			if n == 2000 then
				break
			end
		end
		f:close()
		os.remove(testTrace)
	end
	if n == 0 then
		-- The V60 ran nothing: an earlier test, once ours had stopped it, went on in MAME to a read that
		-- halts the V60 (the TGP's empty FIFO). tools/v60fuzz.py starts MAME again at this test.
		local retry = io.open(dir .. "/mame.retry", "w")
		retry:write(i, "\n")
		retry:close()
		return false
	end
	local addresses = {}
	for a, _ in pairs(written) do
		addresses[#addresses + 1] = a
	end
	table.sort(addresses)
	local line = {tostring(i)}
	for _, a in ipairs(addresses) do
		line[#line + 1] = string.format("%06X=%02X", a, written[a])
	end
	ends:write(table.concat(line, " "), "\n")
	-- Both kept up to date, so that what MAME has done is there if it stops at an instruction it hasn't.
	ends:flush()
	trace:flush()
	return true
end

local frame = 0
local current = nil
local exiting = false
arqFuzzFrames = emu.add_machine_frame_notifier(function()
	frame = frame + 1
	if frame < startFrame then
		return
	end
	if frame == startFrame then
		-- The tests read and run only the RAM: when the V60 leaves it (a test that ours stopped there, or
		-- one gone different), it is sent to STOP before the board acts on what it does, as END does.
		local stop = toStop
		debugger:command(string.format("rpset ((pc & ffffff) < %x) || ((pc & ffffff) >= %x),%s", RAM_BASE,
				RAM_BASE + RAM_SIZE, stop))
		debugger:command(string.format("wpset 0,%x,rw,1,%s", RAM_BASE, stop))
		debugger:command(string.format("wpset %x,%x,rw,1,%s", RAM_BASE + RAM_SIZE, 0x1000000 - RAM_BASE - RAM_SIZE, stop))
		debugger:command(string.format("wpset 0:io,1000000,rw,1,%s", stop))
		for a = 0, RAM_SIZE - 4, 4 do
			space:write_u32(RAM_BASE + a, image[a] | image[a + 1] << 8 | image[a + 2] << 16 | image[a + 3] << 24)
		end
		load(first)  -- once untraced
		setEscape(first)
		return
	end
	if exiting then
		return
	end
	if current then
		if not finish(current) then
			exiting = true
			machine:exit()
			return
		end
		current = current + 1
	else
		current = first
	end
	if current > last then
		exiting = true
		ends:close()
		trace:close()
		if os.getenv("ARQ_FUZZ_DEBUG") then
			for _, l in ipairs(debugger.consolelog) do
				print(l)
			end
		end
		machine:exit()
		return
	end
	load(current)
	setEscape(current)
	debugger:command("trace " .. testTrace .. ",maincpu,noloop,{tracelog \"" .. format .. "\"," .. args .. "}")
end)
debugger:command("go")
