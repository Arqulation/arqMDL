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

## The Model 1 board

- **What the traces compare with.** The MAME here is 0.285; the board follows 0.289. `mdlrun
  -mame285` does what 0.285 does where they differ, for traces only: the interrupt mask reads 0
  (0.289 reads it back), the two timers never run (0.289 has them), and the serial link to the sound
  board raises level 3 only when the V60 writes its registers. 0.289's i8251 raises it at every bit
  time while the link is idle, as the board does by default; 0.285's traces show it doesn't, and
  whether the real board does is open.
- **The Z80 at power-on.** MAME starts it with AF 0x0040, IX and IY 0xffff and SP 0; Zilog's part
  starts with AF and SP 0xffff and the rest undefined, as ares has it, which the board follows (and
  `-mame285` doesn't). The I/O board's program sets them before it needs them.
- **Timeslices.** MAME runs the V60, the TGP and the I/O board's Z80 in slices that end at every edge
  of the serial link's 500 kHz clock (16 V60 clocks) and at each event, in that order. A processor
  that ends short of the slice's end (its clock doesn't divide the time left) brings the end back for
  those after it, and a sync (a FIFO read empty or written full, an interrupt or halt line changed)
  ends the running processor's slice after its instruction. The board does the same, keeping time in
  80 MHz units that all three clocks divide. MAME's Z80 stops partway through an instruction at a
  slice's end; the board gets the same order a cheaper way: the Z80 runs whole instructions, and
  before each access to its I/O controller, the board runs the slices up to that access's time. A
  real board has no slices; what the processors see of each other within a slice is MAME's model.
- **The FIFOs between the V60 and the TGP** are MAME's: a read of one empty stalls the reader (the
  instruction is run again) and, if it is still empty when the board syncs, halts it until the other
  side pushes; a halted processor's clock runs on. How long the real chips wait is open.
- **The I/O board's analog inputs at rest** are worked out from MAME's input ports by
  `tools/mksets.py` (a pedal at the bottom of its range, a reversed one turned over), not yet
  checked against what MAME reads.

## The TGP

- **Timing.** Every instruction takes a cycle, and two when its ALU operation is a floating-point one:
  MAME's assumption, which the traces match but no document backs.
- **What isn't there**, as in MAME: fixed-point mode (Sega's programs switch to floating point first
  and stay there), interrupts (the programs have a handler, at 0x004, that MAME never calls), and
  the meaning of the clr1 and set instructions' bits.
- **A float out of an integer's range** (or NaN) converts to 0x80000000, as MAME does on x86-64; what
  the chip does is open.

## The video

The video is MAME 0.289's simulation: what the board's two other MB86233s and its rasterizer do is
modelled in C, not run, so its open questions are MAME's.

- **Changes since 0.285 that MAME made from pictures, not documents:** pen colors at half brightness
  where bit 15 of the palette entry is clear; a checkerboard (moiré) quad on the pixels where x and y
  are both even or both odd, the other phase from 0.285's; color modes in bits 10 and 11 of a texture
  word (unlit, blinking); specular light; objects over the HUD that show only through its dark
  pixels (any channel at 8 or below); direct polygons not clipped to the view; wires drawn as lines.
  arqMDL follows 0.289 in all of them.
- **What MAME leaves to chance:** a display list without an end, an upload or object outside the
  color RAM, polygon RAM or ROM, and more polygons than its arrays hold run past MAME's arrays or
  never stop. Here the walk stops after 65,536 commands, reads outside give 0, writes outside are
  dropped and polygons past 32,768 in a viewport are dropped, each counted (`mdlrun` prints them). None
  of the sets that get that far does any of it in its first 1,500 fields.
- **The polygon RAM** is 0x40000 words, what MAME saves in its save states (it allocates 0x400000);
  the sets use under 0x600.
- **When the picture is drawn:** at the end of the vertical blank, before the field's number goes
  up, as MAME does with VIDEO_UPDATE_AFTER_VBLANK. The drawing sets bit 6 of the list control from
  bit 3 when bit 2 is clear, which the V60 can read.

## The sets

- MAME 0.289 marks two of the three TGP program ROMs (315-5711 and 315-5724) as bad dumps. The sets
  load with them, and the core says so.
- One set's sound program is loaded twice by MAME, the second time only its first 128 KB (MAME's own
  comment on the line is a question mark). arqMDL does the same.
