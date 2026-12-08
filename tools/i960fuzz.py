#!/usr/bin/env python3
# Copyright (c) 2026 Magnominus
# SPDX-License-Identifier: GPL-2.0-or-later
#
# The i960 lockstep test against MAME (tools/i960fuzz.c makes the tests and runs them on arqMDL's i960,
# tools/i960fuzz.lua runs them on MAME's), as tools/v60fuzz.py is the V60's:
#
#   i960fuzz.py run dir set rompath   has MAME run dir/tests.bin on a Model 2 set, starting it again
#                                     past any test it stopped at (dir/mame.crash lists those)
#   i960fuzz.py compare dir [-v] [-ours name]
#                                     compares MAME's run with ours (or with dir/name.tr and name.end,
#                                     a replay: tools/i960fuzz.c), test by test
#
# A test's lines are compared up to where ours ended it (at END, or where it read outside the RAM or
# lowered the processor's priority): the IP, AC, PC and the 32 registers exactly, the cycles from the
# test's first line. A test that reached END must have reached it in MAME at the same line, and written
# the same bytes. A test MAME stopped at is compared as far as its trace goes. The differences are
# counted by the instruction (MAME's disassembly of the line before the first difference), with the
# first test of each; -v shows every test's.
#
# MAME runs from a folder made in dir, with no settings of the user's: HOME=/nonexistent, a 2 GB memory
# limit (systemd-run; ARQ_FUZZ_CAPPED=1 leaves that to the caller), nice.

import os
import re
import subprocess
import sys

TEST_BYTES = 32 * 4 + 2 * 4 + 16 * 4
FIELDS = ["IP", "AC", "PC", "pfp", "sp", "rip"] + ["r%d" % r for r in range(3, 16)] + ["g%d" % g for g in range(15)] + ["fp"]


def done(dir):
    """The last test MAME finished, or -1."""
    last = -1
    path = os.path.join(dir, "mame.end")
    if os.path.exists(path):
        with open(path) as f:
            for line in f:
                if line.strip():
                    last = int(line.split()[0])
    return last


def run(dir, set_name, rompath):
    count = os.path.getsize(os.path.join(dir, "tests.bin")) // TEST_BYTES
    for name in ("mame.tr", "mame.end", "mame.crash", "mame-test.tr", "mame.retry"):
        if os.path.exists(os.path.join(dir, name)):
            os.remove(os.path.join(dir, name))
    work = os.path.join(dir, "mame-work")
    os.makedirs(work, exist_ok=True)
    here = os.path.dirname(os.path.realpath(__file__))
    first = 0
    fruitless = 0
    while first < count:
        # ARQ_FUZZ_CAPPED=1: the caller has already capped this (a job queue's own limits).
        capped = os.environ.get("ARQ_FUZZ_CAPPED") == "1"
        command = ([] if capped else ["systemd-run", "--user", "--scope", "-q", "-p", "MemoryMax=2G", "-p",
                "MemorySwapMax=0"]) + ["env", "-i",
                "PATH=/usr/bin:/bin:/usr/games", "HOME=/nonexistent", "ARQ_FUZZ_DIR=" + os.path.abspath(dir),
                "ARQ_FUZZ_FIRST=" + str(first), "nice", "-n", "10", "mame", set_name, "-rompath", rompath, "-noreadconfig", "-cfg_directory", "cfg", "-nvram_directory",
                "nvram", "-diff_directory", "diff", "-snapshot_directory", "snap", "-video", "none", "-sound", "none",
                "-skip_gameinfo", "-nothrottle", "-debug", "-debugger", "none", "-autoboot_script",
                os.path.join(here, "i960fuzz.lua"), "-autoboot_delay", "0"]
        with open(os.path.join(work, "log.txt"), "w") as log:
            subprocess.run(command, cwd=work, stdout=log, stderr=subprocess.STDOUT)
        last = done(dir)
        if last + 1 >= count:
            break
        retry = os.path.join(dir, "mame.retry")
        if os.path.exists(retry):
            # MAME's i960 had been stalled by an earlier test: the test it ran nothing of is tried again from
            # a fresh start (once).
            with open(retry) as f:
                again = int(f.read())
            os.remove(retry)
            if again != first:
                first = again
                continue
        # Twice in a row without a test done is MAME not starting at all (see mame-work/log.txt).
        fruitless = fruitless + 1 if last < first else 0
        if fruitless == 2:
            sys.exit("MAME finished no test twice in a row: see %s" % os.path.join(work, "log.txt"))
        # MAME stopped at test last + 1 (an instruction it doesn't have, or one that traps on the host):
        # kept, with its trace so far, and MAME started again past it.
        stopped = last + 1 if last + 1 >= first else first
        with open(os.path.join(work, "log.txt")) as log:
            why = [l.strip() for l in log if ("rror" in l or "exception" in l.lower()) and "XDG" not in l]
        trace = []
        test_trace = os.path.join(dir, "mame-test.tr")
        if os.path.exists(test_trace):
            with open(test_trace) as f:
                trace = f.read().splitlines()[:2000]
            os.remove(test_trace)
            # Its trace is compared as far as it goes, as i960fuzz.lua's finish() keeps it.
            with open(os.path.join(dir, "mame.tr"), "a") as f:
                f.write("N %d\n" % stopped)
                f.writelines(l + "\n" for l in trace)
        with open(os.path.join(dir, "mame.crash"), "a") as f:
            f.write("%d %s\n" % (stopped, " | ".join(why[-1:] + trace[-4:])))
        print("MAME stopped at test %d; going on from %d" % (stopped, stopped + 1), flush=True)
        first = stopped + 1
    print("MAME ran %d tests" % (done(dir) + 1))


def mnemonic(disassembly):
    """The instruction's name in MAME's disassembly ("addr: name operands")."""
    if ": " not in disassembly:
        return "?"
    match = re.match(r"[a-z0-9]+(\.[a-z]+)?", disassembly.split(": ", 1)[1])
    return match.group(0) if match else "?"


def read_trace(path, mame):
    """Each test's lines: a list of (fields, disassembly)."""
    tests = {}
    current = None
    with open(path) as f:
        for line in f:
            if line.startswith("N "):
                current = tests.setdefault(int(line.split()[1]), [])
            elif line.startswith("T ") and current is not None:
                current.append([line.split()[1:], ""])
            elif mame and current and ": " in line and not line.startswith(" "):
                current[-1][1] = line.strip()
    return tests


def read_ends(path):
    ends = {}
    with open(path) as f:
        for line in f:
            words = line.split()
            if words:
                ends[int(words[0])] = words[1:]
    return ends


def compare(dir, verbose, name):
    ours = read_trace(os.path.join(dir, name + ".tr"), False)
    mame = read_trace(os.path.join(dir, "mame.tr"), True)
    ours_ends = read_ends(os.path.join(dir, name + ".end"))
    mame_ends = read_ends(os.path.join(dir, "mame.end"))
    escapes = read_ends(os.path.join(dir, "ours.end"))

    def stopped_at(test):
        return {e[3] for e in (ours_ends.get(test), escapes.get(test)) if e and e[0] == "read"}

    crashed = {}
    if os.path.exists(os.path.join(dir, "mame.crash")):
        with open(os.path.join(dir, "mame.crash")) as f:
            for line in f:
                crashed[int(line.split()[0])] = line.split(None, 1)[1].strip() if " " in line.strip() else ""
    same = 0
    instructions = 0
    differences = {}  # instruction -> [count, first test, its description]
    covered = {}  # instruction -> how many times it ran the same in both
    for test in sorted(ours):
        if test not in mame_ends and test not in crashed:
            continue
        stop, lines = ours_ends[test][0], int(ours_ends[test][1])
        a, b = ours[test], mame.get(test, [])
        if 0 < len(b) < lines and b[-1][0][0] in stopped_at(test):
            # MAME is stopped at the instruction where ours read outside the RAM the first time it gets
            # there: a test that read outside on a later pass is compared up to the first, and a replay
            # (name) up to where ours stopped MAME.
            lines = len(b)
        problem = None
        for i in range(lines):
            if i >= len(b):
                problem = (i, "MAME's trace ends at line %d of %d" % (len(b), lines))
                break
            x, y = a[i][0], b[i][0]
            fields = [FIELDS[k] for k in range(35) if x[k] != y[k]]
            if int(x[35]) - int(a[0][0][35]) != int(y[35]) - int(b[0][0][35]):
                fields.append("clocks")
            if fields:
                problem = (i, ", ".join("%s ours %s MAME %s" % (f, x[FIELDS.index(f)], y[FIELDS.index(f)])
                        if f != "clocks" else "clocks" for f in fields))
                break
        if not problem and test in crashed and (stop == "end" or not b):
            why = crashed[test].split(" | ")[0]
            problem = (len(b), "MAME stopped: %s" % (why if why and not why.startswith("T ") else "no reason given"))
        if not problem and stop == "end":
            if len(b) != lines:
                problem = (lines, "MAME reached END at line %d, ours at %d" % (len(b), lines))
            elif ours_ends[test][2:] != mame_ends[test]:
                ow = dict(w.split("=") for w in ours_ends[test][2:])
                mw = dict(w.split("=") for w in mame_ends[test])
                diff = sorted(set(ow) ^ set(mw) | {k for k in set(ow) & set(mw) if ow[k] != mw[k]})
                problem = (lines, "writes differ at %s (ours %s, MAME %s)" % (
                        ",".join(diff[:4]), [ow.get(k) for k in diff[:4]], [mw.get(k) for k in diff[:4]]))
        if problem is None:
            same += 1
            instructions += lines - 1
            for i in range(1, lines):
                name = mnemonic(b[i - 1][1])
                covered[name] = covered.get(name, 0) + 1
            continue
        i, what = problem
        culprit = b[i - 1][1] if 0 < i <= len(b) else (b[-1][1] if b else "?")
        entry = differences.setdefault(mnemonic(culprit), [0, test, "test %d line %d after %s: %s" % (test, i, culprit, what)])
        entry[0] += 1
        if verbose:
            print("test %d line %d after %s: %s" % (test, i, culprit, what))
    ran = len([t for t in ours if t in mame_ends or t in crashed])
    print("%d tests compared: %d the same (%d instructions), %d different; MAME stopped at %d" % (
            ran, same, instructions, ran - same, len(crashed)))
    for name, (n, test, what) in sorted(differences.items(), key=lambda e: -e[1][0]):
        print("  %-8s %5d  e.g. %s" % (name, n, what))
    if verbose:
        print("covered: " + " ".join("%s=%d" % (k, covered[k]) for k in sorted(covered)))
    if crashed:
        print("MAME stopped at:")
        for test, why in sorted(crashed.items())[:20]:
            print("  test %d: %s" % (test, why[:300]))


def main():
    if len(sys.argv) >= 5 and sys.argv[1] == "run":
        run(sys.argv[2], sys.argv[3], sys.argv[4])
    elif len(sys.argv) >= 3 and sys.argv[1] == "compare":
        rest = sys.argv[3:]
        name = rest[rest.index("-ours") + 1] if "-ours" in rest[:-1] else "ours"
        compare(sys.argv[2], "-v" in rest, name)
    else:
        sys.exit("usage: i960fuzz.py run dir set rompath | compare dir [-v] [-ours name]")


if __name__ == "__main__":
    main()
