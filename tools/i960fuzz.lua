-- Copyright (c) 2026 Magnominus
-- SPDX-License-Identifier: GPL-2.0-or-later
--
-- MAME's side of the i960 lockstep test (tools/i960fuzz.c makes the tests and runs them on arqMDL's
-- i960), as tools/v60fuzz.lua is the V60's: on a running Model 2 board, its interrupts turned off, one
-- test a frame, each loaded into the work RAM as i960fuzz.c lays it out, with the i960's registers set
-- as i960fuzz.c sets them, traced (an "N index" line before each test's; MAME's disassembly of each
-- instruction is on the line after it) until it reaches END, and the bytes it wrote recorded:
--
--   ARQ_FUZZ_DIR=dir [ARQ_FUZZ_FIRST=index ARQ_FUZZ_COUNT=count ARQ_FUZZ_FRAME=frame] \
--     mame <set> -debug -debugger none -autoboot_script tools/i960fuzz.lua -autoboot_delay 0 \
--     -video none -sound none -nothrottle ...
--
-- reads dir/tests.bin and writes dir/mame.tr and dir/mame.end (a line a test: its index, then address=byte
-- for each byte it wrote, by address). The tests start at frame ARQ_FUZZ_FRAME (40 by default, once the
-- set has started), a frame after the i960 is sent to END's code (it was in the set's own code, with
-- registers kept on the chip that END's flushreg puts away).

local dir = os.getenv("ARQ_FUZZ_DIR")
local first = tonumber(os.getenv("ARQ_FUZZ_FIRST") or "0")
local count = tonumber(os.getenv("ARQ_FUZZ_COUNT") or "1000000000")
local startFrame = tonumber(os.getenv("ARQ_FUZZ_FRAME") or "40")

local RAM_BASE, RAM_SIZE = 0x5c0000, 0x40000
local CODE, CODE_WORDS, END, STOP = 0x5e0000, 16, 0x5e0100, 0x5e0180
local SAT_AT, PRCB_AT, INT_TABLE, SYS_PROCS, INT_STACK = 0x5e1000, 0x5e1100, 0x5e1200, 0x5e1800, 0x5fc000
local TEST_BYTES = 32 * 4 + 2 * 4 + CODE_WORDS * 4
-- Model 2's interrupt controller: the enables and the requests (a write acknowledges those it clears).
local IRQ_REQUEST, IRQ_ENABLE = 0x00e80000, 0x00e80004

local machine = manager.machine
local debugger = machine.debugger
local cpu = machine.devices[":maincpu"]
local space = cpu.spaces["program"]
local pip = cpu.state["pip"]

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
-- Added to (tools/i960fuzz.py starts MAME again past a test it stopped at).
local ends = io.open(dir .. "/mame.end", "a")
local trace = io.open(dir .. "/mame.tr", "a")
local testTrace = dir .. "/mame-test.tr"  -- one test's, copied into mame.tr after it

-- The RAM as every test starts it, but for the code: i960fuzz.c's makeImage, a word at a time.
local image = {}
local function ramAddress(r)
	return RAM_BASE + r % (RAM_SIZE - 0x100)
end
local function put(a, v)
	image[a - RAM_BASE] = v & 0xffffffff
end
local function branch(from, to)
	return 0x08000000 | ((to - from) & 0xfffffc)
end
do
	local x = 0x2545f491
	for a = 0, RAM_SIZE - 4, 4 do
		x = x ~ ((x << 13) & 0xffffffff)
		x = x ~ (x >> 17)
		x = x ~ ((x << 5) & 0xffffffff)
		local v = x
		if (v & 0xf) < 4 then
			v = ramAddress(v >> 8) & ~3
		end
		image[a] = v
	end
	for a = CODE + 4 * CODE_WORDS, END - 4, 4 do
		put(a, branch(a, END))
	end
	local settle = {0x66000680, 0x67002a00, 0x67082a00, 0x67102a00, 0x67182a00, 0x08000000}
	put(END, branch(END, END + 4))
	for i, w in ipairs(settle) do
		put(END + 4 * i, w)
		put(STOP + 4 * (i - 1), w)
	end
	put(SAT_AT + 152, SYS_PROCS)
	put(PRCB_AT + 20, INT_TABLE)
	put(PRCB_AT + 24, INT_STACK)
	for a = 0, 32, 4 do
		put(INT_TABLE + a, 0)
	end
	for v = 0, 247 do
		put(INT_TABLE + 36 + 4 * v, END)
	end
	for p = 0, 31 do
		put(SYS_PROCS + 48 + 4 * p, (p & 1) == 1 and CODE + 4 * ((p // 2) % CODE_WORDS) or END)
	end
end

local function imageByte(a)
	local o = a - RAM_BASE
	return (image[o & ~3] >> (8 * (o & 3))) & 0xff
end

-- The bytes the i960 writes in the RAM, by address: all of them (put back before the next test), and
-- those of the test's own instructions (not END's or STOP's), while a test runs.
local dirty = {}
local written = {}
local recording = false
local function settling(a)
	return (a >= END and a < END + 0x40) or (a >= STOP and a < STOP + 0x40)
end
arqFuzzTap = space:install_write_tap(RAM_BASE, RAM_BASE + RAM_SIZE - 1, "i960fuzz", function(offset, data, mask)
	local test = recording and not settling(pip.value)
	local base = offset & ~3
	for b = 0, 3 do
		if mask & (0xff << (8 * b)) ~= 0 then
			dirty[base + b] = true
			if test then
				written[base + b] = (data >> (8 * b)) & 0xff
			end
		end
	end
end)

local function u32(i, at)
	return string.unpack("<I4", tests, i * TEST_BYTES + at + 1)
end

local function setState(name, value)
	cpu.state[name].value = value
end

local regNames = {"pfp", "sp", "rip"}
for r = 3, 15 do
	regNames[#regNames + 1] = "r" .. r
end
for g = 0, 14 do
	regNames[#regNames + 1] = "g" .. g
end
regNames[#regNames + 1] = "fp"

-- Loads test i: puts back what the last test wrote, writes the code, sets the registers as i960fuzz.c's
-- setUp does.
local function load(i)
	recording = false
	for a, _ in pairs(dirty) do
		space:write_u8(a, imageByte(a))
	end
	dirty = {}
	written = {}
	for w = 0, CODE_WORDS - 1 do
		space:write_u32(CODE + 4 * w, u32(i, 32 * 4 + 8 + 4 * w))
	end
	for r = 1, 32 do
		setState(regNames[r], u32(i, 4 * (r - 1)))
	end
	setState("ac", u32(i, 32 * 4))
	setState("pc", u32(i, 32 * 4 + 4))
	setState("sat", SAT_AT)
	setState("prcb", PRCB_AT)
	setState("ip", CODE)
	recording = true
end

local format = "T %08X %08X %08X"
local args = "ip,ac,pc"
for r = 1, 32 do
	format = format .. " %08X"
	args = args .. "," .. regNames[r]
end
format = format .. " %d\\n"
args = args .. ",totalcycles"

-- END stops the trace: a breakpoint there turns it off and goes on (the i960 then runs END's settling
-- code, untraced, and loops at its end until the next frame).
local function setEnd()
	debugger:command(string.format("bpset %x,1,{trace off,maincpu;g}", END))
end
setEnd()

-- Sends the i960 to STOP, written there again first: a test can have written over it.
local toStop = {"trace off,maincpu"}
for i = 0, 5 do
	toStop[#toStop + 1] = string.format("d@%x=%x", STOP + 4 * i, image[STOP - RAM_BASE + 4 * i])
end
toStop[#toStop + 1] = string.format("ip=%x", STOP)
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
	local at = escapes[i]
	if at and at >= RAM_BASE and at < RAM_BASE + RAM_SIZE then
		debugger:command(string.format("bpset %x,1,%s", at, toStop))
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
		-- A test that doesn't reach END in MAME is traced to the frame's end: its first 2000 lines (1000
		-- instructions) are enough.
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
		-- The i960 ran nothing: an earlier test, once ours had stopped it, went on in MAME to an access
		-- that stalls the i960 (a FIFO). tools/i960fuzz.py starts MAME again at this test.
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
		-- The board's interrupts off, and any it has requested acknowledged: the tests run at priority 31,
		-- where one would only wait in the interrupt table, which is the test's.
		space:write_u32(IRQ_ENABLE, 0)
		space:write_u32(IRQ_REQUEST, 0)
		-- The tests read and run only the RAM: when the i960 leaves it (a test that ours stopped there, or
		-- one gone different), it is sent to STOP before the board acts on what it does, as END does.
		debugger:command(string.format("rpset (ip < %x) || (ip >= %x),%s", RAM_BASE, RAM_BASE + RAM_SIZE, toStop))
		debugger:command(string.format("wpset 0,%x,rw,1,%s", RAM_BASE, toStop))
		debugger:command(string.format("wpset %x,%x,rw,1,%s", RAM_BASE + RAM_SIZE, 0x100000000 - RAM_BASE - RAM_SIZE, toStop))
		for a = 0, RAM_SIZE - 4, 4 do
			space:write_u32(RAM_BASE + a, image[a])
		end
		-- No test run untraced first: one could go anywhere from the set's registers and stop MAME.
		setState("ip", END)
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
