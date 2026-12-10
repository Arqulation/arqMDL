# Copyright (c) 2026 Magnominus
# SPDX-License-Identifier: GPL-2.0-or-later
#
# For tools/mb86235fuzz.cpp: prints the functions named in -v names="..." from MAME's mb86235.cpp, as they
# are (each with a #line pointing back at the original, and a template line before it kept), so that
# the fuzzer compiles MAME's interpreter without its device and DRC code. A function starts at a line
# that isn't indented and defines mb86235_device::name( and ends at the first line that is "}".
# With -v out=file it writes there rather than to the standard output.
#
#   awk -v names="execute_run device_reset" -f extract.awk .../mb86235.cpp > out.ipp

function emit(text) {
	if (out != "")
		print text > out
	else
		print text
}

BEGIN {
	n = split(names, list, " ")
	for (k = 1; k <= n; k++)
		want[list[k]] = 1
}
!inside && $0 !~ /^[ \t]/ && match($0, /mb86235_device::[A-Za-z_0-9]+\(/) {
	name = substr($0, RSTART + 16, RLENGTH - 17)
	if (name in want) {
		found[name] = 1
		inside = 1
		if (prev ~ /^template/) {
			emit(sprintf("#line %d \"%s\"", NR - 1, FILENAME))
			emit(prev)
		} else {
			emit(sprintf("#line %d \"%s\"", NR, FILENAME))
		}
	}
}
inside {
	emit($0)
	if ($0 ~ /^}/) {
		inside = 0
		emit("")
	}
}
{ prev = $0 }
END {
	for (k = 1; k <= n; k++) {
		if (!(list[k] in found)) {
			printf "extract.awk: %s not found\n", list[k] > "/dev/stderr"
			exit 1
		}
	}
}
