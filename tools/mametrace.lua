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
-- Z80's clocks since power-on. ARQ_TRACE_CPU=tgp traces the TGP, as `mdlrun -ttgp` does: "G", then PC,
-- ST, A, B, D, P, B0, B1, X0, X1, I0, I1, C0, C1, R and its cycles since power-on (MAME names its PC
-- and ST curpc and curflags). ARQ_TRACE_CPU=snd traces the sound board's 68000, as `mdlrun -tsnd` does:
-- "S", then PC, SR, D0 to D7, A0 to A7 and its clocks since power-on. (One CPU a run: tracelog writes to
-- the trace of the debugger's visible CPU.)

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
-- Model 2's i960: "I", then IP, AC, PC (its process controls), its 32 registers and its cycles, as
-- `mdlrun -t` writes them for a Model 2 set.
local model2 = manager.machine.devices[":copro_tgp"] ~= nil
if model2 then
	format = "I %08X %08X %08X"
	args = "ip,ac,pc,pfp,sp,rip"
	for r = 3, 15 do
		args = args .. ",r" .. r
	end
	for g = 0, 14 do
		args = args .. ",g" .. g
	end
	args = args .. ",fp,totalcycles"
	for r = 1, 32 do
		format = format .. " %08X"
	end
	format = format .. " %d\\n"
end
local command = 'trace ' .. file .. ',maincpu,noloop,{tracelog "' .. format .. '",' .. args .. '}'
if os.getenv("ARQ_TRACE_CPU") == "io" then
	cpu = "ioboard:iocpu"
	debugger.visible_cpu = manager.machine.devices[":" .. cpu]
	command = 'trace ' .. file .. ',' .. cpu .. ',noloop,{tracelog "Z %04X %04X %04X %04X %04X %04X %04X %04X %d\\n",'
		.. 'pc,af,bc,de,hl,ix,iy,sp,totalcycles}'
elseif os.getenv("ARQ_TRACE_CPU") == "snd" then
	cpu = "m1audio:sndcpu"
	debugger.visible_cpu = manager.machine.devices[":" .. cpu]
	local f = "S %06X %04X"
	local a = "curpc,sr"
	for r = 0, 7 do
		f = f .. " %08X"
		a = a .. ",d" .. r
	end
	for r = 0, 6 do
		f = f .. " %08X"
		a = a .. ",a" .. r
	end
	f = f .. " %08X"
	a = a .. ",sp"  -- MAME's name for A7 ("a7" would be read as a number)
	command = 'trace ' .. file .. ',' .. cpu .. ',noloop,{tracelog "' .. f .. ' %d\\n",' .. a .. ',totalcycles}'
elseif os.getenv("ARQ_TRACE_CPU") == "tgp" then
	cpu = model2 and "copro_tgp" or "tgp_copro"
	debugger.visible_cpu = manager.machine.devices[":" .. cpu]
	command = 'trace ' .. file .. ',' .. cpu .. ',noloop,{tracelog "G %04X %08X %08X %08X %08X %08X %04X %04X %04X '
		.. '%04X %04X %04X %02X %02X %02X %d\\n",curpc,curflags,a,b,d,p,b0,b1,x0,x1,i0,i1,c0,c1,r,totalcycles}'
end

local frame = 0
local function begin()
	debugger:command(command)
end
if start == 0 then
	begin()
end
-- A global: MAME drops a notifier when its subscription is garbage collected, which for a local
-- comes some 50 frames after the script ends.
arqTraceSubscription = emu.add_machine_frame_notifier(function()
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
