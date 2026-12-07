# Open questions

## The V60

### Where the port differs from MAME 0.289

The port follows NEC's uPD70616 Programmer's Reference Manual where it and MAME differ. The first
three have tests in `tests/v60test.c` that MAME's code fails; the fourth has a test of what the port
does.

- **MUL.B, MUL.H, MUL.W:** MAME sets OV when the product's high bits aren't 0, so every negative
  product overflows. The manual sets OV when the product doesn't fit the operand, and so does the
  port.
- **SHA, shifting left:** the manual sets OV if the sign changes at any time during the shift. MAME
  checks only the bits shifted out, not the one that becomes the new sign, so 0x40000000 shifted
  left by 1 doesn't overflow there. The port checks the top count + 1 bits (or, for a count past the
  operand's size, any bit set).
- **SHL and SHA past the operand's size:** the manual leaves 0 (left, and SHL right) or the sign (SHA
  right), with CY the last bit shifted out. MAME shifts by the count as it is: a word shifted by 32 or
  more gets whatever the host's shift gives (x86 takes the count modulo 32), and CY comes from a shift
  by a negative or too large amount. The port does what the manual says.
- **DIVX and DIVUX by zero:** MAME divides as it is, which stops the host with a divide error. The
  port leaves the operand as it was, as MAME's DIV.W does.
- **The PSW's ASA bit on an exception:** set with `1u << 31` (MAME shifts a signed 1 into the sign
  bit). The same value.

### Not settled

- **Timing.** Every instruction takes 8 clocks, MAME's average ("actual cycles / instruction is
  unknown"), and the parts of the programmer's reference read so far give no counts. Model 1's speed
  depends on this, so it needs NEC's data sheet or measurements from a board.
- **Exceptions the manual defines and MAME doesn't raise:** reserved instructions and addressing
  modes, zero divides, address traps. Opcodes MAME doesn't have stop the machine at `V60_FATAL`
  (MAME stops there too). If a set's code turns out to rely on any of these, it comes from section 8
  of the manual.
- **DIV.W of 0x80000000 by -1** leaves the destination as it was with OV set, as MAME does. The
  manual's DIV page hasn't been checked for what the destination holds.
- **The rest of MAME's V60** (strings, bit fields, decimal, floating point, the privileged
  instructions) is ported as it is and not yet tested here. The lockstep check against MAME's V60
  (`docs/ROADMAP.md`) will show only where the port and MAME differ, so the manual still decides.

## The sets

- MAME 0.289 marks two of the three TGP program ROMs (315-5711 and 315-5724) as bad dumps. The sets
  load with them, and the core says so.
- One set's sound program is loaded twice by MAME, the second time only its first 128 KB (MAME's own
  comment on the line is a question mark). arqMDL does the same.
