#!/bin/sh
# Copyright (c) 2026 Magnominus
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Writes a trace of a Model 1 set's V60 from MAME (tools/mametrace.lua), from a power-on with no saved
# NVRAM or settings, as `mdlrun -t` starts:
#
#   tools/mametrace.sh set rompath out.tr [frames [start]]
#
# With ARQ_TRACE_CPU=io set, the I/O board's Z80 is traced in place of the V60, with ARQ_TRACE_CPU=tgp
# the TGP and with ARQ_TRACE_CPU=snd the sound board's 68000 (tools/mametrace.lua).
# MAME counts frames as mdlrun does: a trace started at frame `start` lines up with `mdlrun -ts start`,
# a few instructions apart, which `tracecmp.py -a` skips. MAME keeps what it writes (settings, NVRAM) in a folder made beside out.tr and
# emptied first.

set -e
[ $# -ge 3 ] || { echo "usage: mametrace.sh set rompath out.tr [frames [start]]" >&2; exit 2; }
set_name=$1
rompath=$2
out=$(realpath "$3")
frames=${4:-10}
start=${5:-0}
here=$(dirname "$(realpath "$0")")
work=$out.mame
rm -rf "$work"
mkdir -p "$work"
cd "$work"
HOME=$work ARQ_TRACE=$out ARQ_TRACE_START=$start ARQ_TRACE_FRAMES=$frames \
	${MAME:-mame} "$set_name" -rompath "$rompath" -noreadconfig -cfg_directory cfg -nvram_directory nvram \
	-diff_directory diff -snapshot_directory snap -video none -sound none -skip_gameinfo -nothrottle \
	-debug -debugger none -autoboot_script "$here/mametrace.lua" -autoboot_delay 0 \
	-seconds_to_run $((start / 50 + frames / 50 + 30))
