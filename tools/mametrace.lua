-- Copyright (c) 2026 Magnominus
-- SPDX-License-Identifier: GPL-2.0-or-later
--
-- Has MAME write a trace of a Model 1 board's V60 in the format `mdlrun -t` writes, one line per
-- instruction (and MAME's disassembly of it on the next line): "T", the PC and PSW, R0 to R31 and the
-- V60's clocks since power-on, for tools/tracecmp.py to compare:
--
--   ARQ_TRACE=file ARQ_TRACE_START=frame ARQ_TRACE_FRAMES=count \
--     mame <set> -debug -debugger none -autoboot_script tools/mametrace.lua -autoboot_delay 0 \
--     -video none -sound none -nothrottle ...
--
-- The trace starts at the start of frame ARQ_TRACE_START (0 by default: from the reset) and MAME
-- quits after ARQ_TRACE_FRAMES frames (10 by default). ARQ_TRACE_CPU=io traces the I/O board's Z80 in
-- place of the V60, in the format `mdlrun -tio` writes: "Z", then PC, AF, BC, DE, HL, IX, IY, SP and the
-- Z80's clocks since power-on. (One CPU a run: tracelog writes to the trace of the debugger's visible CPU.)

local file = os.getenv("ARQ_TRACE")
local start = tonumber(os.getenv("ARQ_TRACE_START") or "0")
local frames = tonumber(os.getenv("ARQ_TRACE_FRAMES") or "10")
local debugger = manager.machine.debugger

local format = "T %08X %08X"
local args = "pc,psw"
for r = 0, 28 do
	format = format .. " %08X"
	args = args .. ",r" .. r
end
format = format .. " %08X %08X %08X %d\\n"
args = args .. ",ap,fp,sp,totalcycles"
local cpu = "maincpu"
local command = 'trace ' .. file .. ',maincpu,noloop,{tracelog "' .. format .. '",' .. args .. '}'
if os.getenv("ARQ_TRACE_CPU") == "io" then
	cpu = "ioboard:iocpu"
	debugger.visible_cpu = manager.machine.devices[":" .. cpu]
	command = 'trace ' .. file .. ',' .. cpu .. ',noloop,{tracelog "Z %04X %04X %04X %04X %04X %04X %04X %04X %d\\n",'
		.. 'pc,af,bc,de,hl,ix,iy,sp,totalcycles}'
end

local frame = 0
local subscription
local function begin()
	debugger:command(command)
end
if start == 0 then
	begin()
end
subscription = emu.add_machine_frame_notifier(function()
	frame = frame + 1
	if frame == start then
		begin()
	end
	if frame == start + frames then
		debugger:command("trace off," .. cpu)
		manager.machine:exit()
	end
end)
debugger:command("go")
