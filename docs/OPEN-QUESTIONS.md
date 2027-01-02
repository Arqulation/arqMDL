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

These give MAME's values, written so that they are defined in C (MAME's own code is undefined there,
and gives these values only as its x86-64 build happens to):

- **Shifts by 32 or more:** CLR1, SET1, NOT1 and TEST1 with a bit offset past 31, the bit-field
  instructions' offsets and lengths, and SCLF shift by the count modulo 32, as x86 does. (The manual
  has CLR1 and the others raise an Illegal Data Field exception for an offset outside 0-31; neither
  raises it.)
- **REM.W by -1:** the remainder is 0. MAME's `%` stops the host with a divide error for
  0x80000000 % -1.
- **A destination in a reserved addressing mode** (an immediate, or the mode MAME calls `am2Error1`).
  The manual makes these modes reserved, but neither raises an exception for them.
  - **An immediate:** the port takes it as an address, as MAME does since pull request 16010 (after
    0.289). Before that, MAME kept the register flag the previous operand left, so the result could
    go to a register.
  - **`am2Error1`:** this mode leaves the operand as the last one set it. Where that operand is "a
    register" past the 32, MAME indexes past its registers; the port takes it as an address instead.

### The lockstep check against MAME

`tools/v60fuzz.c`, `tools/v60fuzz.lua` and `tools/v60fuzz.py` run random programs on the port and on
MAME 0.285's V60 (on a Model 1 board, through its debugger) and compare them after every instruction:
the PC, the PSW, all 32 registers and the clocks, and at the end the bytes each wrote. A test is 64
random bytes of code (or, with `-groups`, a random two-byte instruction first: floating point,
strings, bit fields, decimal) in RAM filled with words from a fixed seed, a quarter of them addresses
into it, with random registers and flags and interrupts off.

Sixty seeds of 1,000 tests each were run: 101 to 140 plain, and 500 to 519 with `-groups`.

- **What matched:** 509,000 instructions ran the same in both, 86,800 of them other than NOP (most
  of a test's 64 bytes are NOPs past its last instruction). They cover 209 different instructions.
- **What differed:** 331 tests went differently. Each one stops at an instruction where the port
  follows the manual or MAME 0.285 has a bug:
  - 305 at SHL or SHA, and 23 at MUL, where the port follows the manual (see above).
  - 2 at SUBC: 0.285 adds the carry to the source first, cut to the operand's size, so its flags
    are wrong when that wraps. 0.289 fixed this.
  - 1 at an OR whose destination is an immediate, as the test's first instruction. 0.285 takes the
    register flag left by an earlier test's last operand (the harness can't set it). With the flag
    set, it indexes its registers with the immediate and crashes. MAME fixed this after 0.289
    (pull request 16010).
- **With MAME 0.285's MUL, SHL, SHA, ADDC and SUBC** built into the port instead
  (`v60fuzz-mame`), 59,999 of the 60,000 tests ran the same. The one left is the OR.
- **Where MAME stopped:** five tests, each at an opcode MAME doesn't have (reached after one of the
  differences above) or at the OR's crash. Each was compared as far as MAME's trace went.

What it can't check:

- instructions MAME doesn't have (it stops);
- what MAME's C leaves undefined (such tests are dropped);
- state the debugger can't set, such as the register flag above;
- interrupts and exceptions from the board, and I/O ports;
- anything after a read outside the RAM;
- the timing (both take 8 clocks an instruction).

And it checks the port against MAME, not against the chip: where both are wrong it finds nothing.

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
  instructions) is ported as it is: the lockstep check shows it does what MAME does, not what the chip
  does. The manual still decides, and hasn't been read for these yet.

## The i960

### Where the port differs from MAME 0.289

The port follows Intel's 80960KB Programmer's Reference Manual (March 1988) where it and MAME differ.
Each of these has a test in `tests/i960test.c` that MAME's code fails: built with MAME's versions
(`tools/i960fuzz-mame.inc`), `i960test` fails exactly these checks.

- **addc:** the manual sets the carry from the ordinal sum. MAME adds in 32 bits and widens the
  result afterwards, so its carry is never set, and the manual's own example of a 64-bit add comes
  out wrong.
- **subc:** MAME subtracts src1 plus the carry (a borrow) and never sets the carry. The port takes
  src2 - src1 - 1 + the carry, with the carry the ordinal sum's carry out (set is no borrow, as the
  i960's compares set it), so that subc chains for a 64-bit subtract. The scanned manual's action
  line reads "src2 - (src1 - 1) + C", which can't chain; the port's reading is the one that does,
  and is open until a later Intel manual or a board settles it.
- **dmovt:** MAME clears the arithmetic controls' upper 16 bits with the condition code, the rounding
  mode among them. The manual changes only the condition code.
- **modi:** MAME adds the divisor to a remainder that isn't 0 when src2 * src1, in 32 bits, is
  negative. The product wraps for large operands: 0x40000000 modulo -3 is 1 there, -2 in the port,
  which tests whether the operands' signs differ (the manual: a remainder that isn't 0 has the
  divisor's sign).
- **faultno:** MAME branches where the condition code is 000, as if it were bno. The manual raises a
  constraint-range fault there; the port stops at `I960_FATAL`, as it and MAME do for the other
  fault-if instructions.
- **Rounding to the nearest** (rounding mode 00, for cvtri, cvtril, roundr and roundrl): MAME uses
  C's round(), which takes ties away from 0 (2.5 to 3). The manual's mode 00 is to the nearest even
  (2.5 to 2).
- **The priority an interrupt sets:** MAME clears bits 8 to 12 of the process controls (its comment
  says the priority), then ors the interrupt's level into the priority field (bits 16 to 20). An
  interrupt taken in another's handler leaves the two levels or'd: 10, then 12, gives 14. The manual
  sets the priority to the interrupt's and clears trace enable and trace-fault pending, as the port
  does.

Where MAME's C is undefined or its host traps, the port does this:

- **Division by 0** (remo, remi, modi, divi, ediv) **and -2^31 by -1**: MAME's host stops with a
  divide error, and the port stops at `I960_FATAL`. divo by 0 gives 0, as MAME's does (a "HACK" in
  its source).
- **A register pair from g15** (emul, ediv, cvtril, cvtzril) and **movre's third word past g15 or
  fp3**: MAME reads or writes the word after its registers. The port reads 0 and writes nothing.
- **movl, movt and movq onto overlapping registers:** MAME's memcpy is undefined there; the port
  reads the source before writing. A source past g15 reads 0.
- **A conversion to an integer out of range, or of a NaN:** the lowest integer, as MAME's x86-64
  build gives.
- **The interrupt table's and the interrupt stack's addresses** are read from the PRCB at power-on
  and at the reinitialize IAC and kept, as Intel's manual has the chip do; MAME reads them from the
  PRCB at each interrupt. Three 2A-CRX sets clear their RAM, the PRCB they moved there included,
  after the reinitialize, and run on as the hardware would; MAME skips one store of the clearing loop
  instead (in those sets' driver inits), so its RAM keeps what was there. Their pictures are
  MAME 0.285's scene at frame 1200 with a few thousand pixels apart (not traced).

And these are as MAME's, which the lockstep check showed:

- **Word accesses at an address not aligned:** the i960's own (instruction fetches, the calls'
  frames, the interrupt table, synmov) drop the low two bits, as MAME's bus does; loads and stores
  are split into bytes.
- **movre** copies its three words one at a time, so that a source the destination overlaps gives
  the words already copied.

### The lockstep check against MAME

`tools/i960fuzz.c`, `tools/i960fuzz.lua` and `tools/i960fuzz.py` run random code on the port and on
MAME 0.285's i960 (on an original Model 2 board, its interrupts off, through its debugger) and compare
them after every instruction: IP, the arithmetic and process controls, all 32 registers and the
clocks, and at the end the bytes each wrote. A test is 16 random words of code in 256 KB of the work
RAM, filled with words from a fixed seed, a quarter of them addresses into it, with random registers
and controls at priority 31. Tests that write outside the RAM or over the harness's own code, or
reach an instruction MAME stops at, are dropped.

Eight seeds of 3,000 tests (21 to 28) were run, and 150 tests for each of 163 opcodes (`-op`): 48,450
tests.

- **What differed:** 2,121 tests, each at an instruction where the port follows the manual (see
  above): 992 at subc, 943 at dmovt, 143 at modi, 43 at addc.
- **With MAME 0.285's versions** built into the port instead (`i960fuzz-mame`), all 48,450 ran the
  same: 178,548 instructions, in 290 instruction forms (alterbit counted by bit).
- **Where MAME stopped:** 198 tests, at an opcode MAME doesn't have or a fault it doesn't take, each
  after the port had stopped the test (outside the RAM or at a lower priority). Each was compared as far as MAME's
  trace went.

### Not settled

- **The register sets on the chip.** The manual's 80960KB has four sets of local registers, the
  current one among them: the fourth call deep stores the oldest set to its frame, which adds 24
  clocks to the call, and a return to a stored set adds 24. MAME keeps four sets besides the current
  one, stores the current set (not the oldest) when they're full, and charges nothing for either. The
  values restored are the same; what is in the frames in memory before a flushreg, and the clocks,
  differ. The port keeps MAME's until Model 2's timing is looked at as a whole: MAME's i960 has no
  wait states either, so one piece of the manual's timing alone may not bring the board closer.
- **Timing.** The cycles are MAME's for each instruction. Its call and ret take the manual's 9 and 7
  clocks (appendix C, zero-wait-state memory); the rest haven't been checked against the appendix one
  by one.
- **Faults** aren't raised, as in MAME: an instruction that would raise one does what MAME's does,
  or stops at `I960_FATAL` where MAME stops (opcodes it doesn't have, reserved operands, supervisor
  calls). If a set's code relies on a fault, it comes from the manual's chapter on faults.
- **Floating point** is in double precision, as MAME's, not the chip's 80-bit extended: the
  extended-real instructions (movre, cpysre) and the floating-point registers keep 64 bits.
- **The transcendental instructions** are the C library's sin, cos, tan, atan2, log2, pow and fmod,
  as MAME's: on the desktop both use the same glibc. Another C library may round the last bit
  differently.

## The Model 1 board

- **What the traces compare with.** The MAME here is 0.285; the board follows 0.289. `mdlrun
  -mame285` does what 0.285 does where they differ, for traces only: the interrupt mask reads 0
  (0.289 reads it back) and masks nothing, the two timers never run (0.289 has them), and the serial
  link raises no interrupt. 0.285 raises the sound interrupt at line 192 of every field instead:
  level 3, or level 0 for one set by its own name (not its clone's). That is worked out from 0.285's
  trace, where the V60 takes it there, and from older MAME's source as remembered; 0.285's own source
  hasn't been read. That the mask masks nothing shows where a set enables interrupts again with its
  mask just rewritten and both the vertical blank and the sound interrupt pending: 0.285 takes level
  1, then level 3, as 0.289's lowest-first choice would if both were raised. 0.289's i8251 raises
  level 3 at every bit time while the link can take or give a byte and level 3 is unmasked, as the
  board does by default; what the real board does is open.
- **The field's phase.** MAME's screen starts at the top of its vertical blank (line 384), but its
  first blank begins only a whole field in, with the first vertical blank interrupt, and only a
  blank's beginning sets the time its end draws the field: the first field is drawn a field and 40
  lines in. The board does the same, so its fields are numbered as MAME's are, which matters where a
  set has the display lists swap every other field (bit 2 of 0x680000): the V60's trace confirms
  both. Where a real board's field is at power-on is unknown. A MAME trace started at frame N
  (`tools/mametrace.sh`) lines up with `mdlrun -ts N`, a few instructions apart, which `tracecmp.py
  -a` skips; MAME's snapshot N is `mdlrun`'s field N + 1.
- **The Z80 at power-on.** MAME starts it with AF 0x0040, IX and IY 0xffff and SP 0; Zilog's part
  starts with AF and SP 0xffff and the rest undefined, as ares has it, which the board follows (and
  `-mame285` doesn't). The I/O board's program sets them before it needs them.
- **Timeslices.** MAME runs the V60, the TGP and the I/O board's Z80 in slices that end at every edge
  of the serial link's 500 kHz clock (16 V60 clocks) and at each event, in that order. A processor
  that ends short of the slice's end (its clock doesn't divide the time left) brings the end back for
  those after it, and a sync (a FIFO read empty or written full, an interrupt or halt line changed)
  ends the running processor's slice after its instruction. The V60's interrupt line changes at that
  sync, as MAME queues the change: when the V60's own write changes it (unmasking a level already
  pending, say), it takes the interrupt after that instruction, not partway through it. A halted
  processor runs (letting its time pass) after those that aren't: MAME's list of processors puts a
  suspended one at the end. The board does the same, keeping time in 80 MHz units, with the TGP's
  cycle as MAME's scheduler has it (`src/model1.h`): 5 parts in 10^8 short of 6 units, so its cycle
  count gains a cycle about every 1.5 seconds, as MAME's does, and the traces show. MAME's Z80 stops
  partway through an instruction at a slice's end; the board gets the same order a cheaper way: the
  Z80 runs whole instructions, and before each access to its I/O controller, the board runs the
  slices up to that access's time.
- **Where MAME's slices end on the other boards.** That cheaper way misses one thing, which matters
  only to a halted processor: MAME's list puts it after the I/O board's Z80 and the sound board's
  68000, and either can end its part of the slice short of the slice's end, which brings the end
  back for the halted one, so it lets less time pass. In MAME 0.285's source the Z80 stops at the
  first step of an instruction (an access, or a count of clocks) at or past the time it was given,
  and the 68000 never runs past it: its core keeps what an instruction runs over for its next slice,
  so it always stops on its own clock, the last one before the slice's end. Two places where the
  traces part come from this, each with the halted V60 resuming a clock earlier in MAME than here:
  in one set's 490th field, where the Z80 stopped partway through an instruction, and in another's
  209th, where the 68000 stopped on its clock. Following the 68000's rule alone brings the second
  into line but parts the first set's trace a clock the other way at an earlier resume in the same
  field, so MAME's slices end elsewhere there too: the YM3438's timers and the syncs MAME's ymfm
  makes on some of its writes are events of MAME's, and a link board's Z80 is in the list once the
  program lets it out of reset. The board doesn't follow these: it would mean running MAME's slices
  on all three boards, for a clock of difference in when a halted processor resumes. A real board
  has no slices; what the processors see of each other within a slice is MAME's model.
- **The FIFOs between the V60 and the TGP** are MAME's: a read of one empty stalls the reader (the
  instruction is run again) and, if it is still empty when the board syncs, halts it until the other
  side pushes; a halted processor's clock runs on. How long the real chips wait is open.
- **The I/O board's analog inputs at rest** are worked out from MAME's input ports by
  `tools/mksets.py`: an axis MAME reverses rests at the other end of its range if it rests at an end
  (a pedal), and where it is if it rests between them (a stick). The second board's Z80 reads the
  same values as MAME's in its traces of two sets.
- **The controls** are scaled as MAME scales a pad's: a stick's or a wheel's two halves each side of
  its default to the two ends of its range, a pedal from the bottom of its range (the top, where MAME
  reverses it) with the trigger. A real cabinet's pots don't reach the ends of the range, and MAME's
  sensitivity and key speed settings aren't followed (the d-pad pushes a stick all the way at once).
  How the buttons sit on a pad is the core's choice, not MAME's (`src/mdl.h`).
- **Save states** are the board's structures copied as they are, taken between fields, where MAME's
  are its registered variables: one can't load the other's. A state carries a version, raised when a
  structure changes, and each structure's size: a state from a build with other structures is refused
  as long as one of those changed, but a build from another compiler, or for a machine of the other
  byte order, isn't caught and must not be given one. The TGP's program, its table ROM and the pens
  are worked out again from the set and the palette, and the video's per-field lists start empty.
- **The tracker board** (one set, for its headset) isn't run. In MAME 0.289 it is an i386SX at 16 MHz
  with 16 KB of RAM and its 32 KB ROM, connected to nothing: no memory or line of the main board's
  or the I/O board's, so nothing the board runs could see it run. What MAME does instead is put a
  pose in the RAM the main board shares with the I/O board at reset (the camera looking ahead),
  where the tracker's position would be; the board does the same (0.285 doesn't, nor `-mame285`).
  The headset's look is on the first pad's right stick, as MAME's pull request 17027 has it (see
  "MAME after 0.289"). How the real tracker reaches the board, and what it reports, is open; MAME
  marks the set not working.

## The second I/O board

The second kind follows MAME 0.289's model1io2.cpp and the TMPZ84C015's parts it uses.

- **The CTC's timers** count from the I/O write that starts them, timed at the start of the Z80's
  I/O cycle (four clocks before the core has counted at the write), which is where MAME's trace puts
  its first interrupt. MAME's Z80 takes an interrupt before an instruction that starts once the timer is
  due, with IFF1 set and not right after EI; the board does the same.
- **RETI** (ED 4D) ends the CTC's interrupt in service: the board sees it by reading the two bytes
  at PC before running the instruction, where MAME's daisy chain watches the opcode fetches.
- **The SIO and the PIO** hold what is written to them, and the PIO's ports read their inputs; the
  sets never set either up to interrupt, so neither does here. The SIO's transmitters run as far as
  the BIOSes see them: about 683 fields in, one BIOS starts sending a short string out of channel A, a
  character at a time, polling for the transmit buffer to empty before each (nothing is plugged in, so
  it goes nowhere). The buffer empties at once while the shift register is idle, as in MAME; a byte
  written while it is busy waits a character's time from the write, where MAME ends it at the bit slot
  its clock's edges fall in (the BIOSes never write that fast). Before this the board hung there,
  reading no controls. The TMPZ84C015's watchdog and the
  board's MB3773 (which resets the board when the program stops kicking it) aren't emulated.
- **The FPGA** for a light gun reads 0x80 until it has been loaded (0x1400 writes), then the guns'
  positions and off-screen bits, as MAME's light-gun reads give them.
- **The R360 cabinet's controller** (one set: the cabinet that turns the player over) is on the drive
  port (E): the program writes it a game state and reads its status back on port C, which MAME 0.289
  answers as though the player did at once whatever the state asks (lever up, button pushed, game
  start; 0x40 otherwise), inverted, and with the throttle after command 0xaf; before any command it
  reads 0. The board does the same, and the throttle is a control of its own (the board's third
  analog input reads 0 on that set, as in MAME). The I/O board's Z80 then agrees with MAME 0.285's
  trace over the first commands. What the real controller answers, and when, is open, and in MAME as
  here that set's attract mode doesn't take a start with credits in; why hasn't been looked into.

## The sound board

- **The serial link** is two i8251s ported from MAME 0.289's, with its diserial bit timing: the main
  board's 500 kHz clock drives both chips' TxC and RxC, and each bit crosses at a clock edge. When
  the V60 sends its first bytes, the sound board's chip isn't set up yet, and they are lost, in MAME
  too.
- **Running two leading processors.** The I/O board's Z80 and the sound board's 68000 each run
  whole instructions and have the board catch up before an access the other side can see. When one
  of them runs an instruction past the other's time, the board's events in between come one
  instruction late for the other: rare, and the traces don't show it.
- **The 68000's timing at the board's level:** 34 clocks from reset to its first instruction and 44
  to take an interrupt, as the trace of MAME's has them. The core adds MAME's 4 clocks of interrupt
  acknowledge.
- **The YM3438's busy flag** reads set for 192 of its clocks after a data write, as MAME's ymfm has
  it; 0.285's trace shows a sound program waiting on it. Reads at the chip's other three addresses
  give 0, as ymfm has them; the chip's own behaviour there isn't settled.
- **The MultiPCM** follows MAME's model, worked out in floating point from figures measured off the
  chip, with two changes MAME made after 0.289: voice registers 7 to 10, and the attack's curve (see
  "MAME after 0.289").
  - Its pan table is made with `pow` in double precision. Whether MAME's resolves to the float
    version, which could change an entry's last bit, hasn't been checked.
  - A write after selecting one of the voice numbers that map to no voice (7, 15, 23, 31) reaches
    past MAME's array of voices; here it is dropped.
- **The mix and the rate.** MAME's mix (the YM3438 at 0.30, each MultiPCM at 0.5 and clamped
  first) is resampled to the frontend's rate by averaging each output sample's time, so loudness
  matches MAME's and the samples don't.

## The digital sound board

The DSB one set adds (`src/dsb.c`): a Z80 at 4 MHz listening in on the sound board's TxD through its
own i8251, and MPEG audio layer II out of its ROMs (`src/mpeg.c`, a port of MAME 0.289's decoder).

- **The decoder** gives the same samples as MAME's: built on its own beside MAME's file, the two
  decode all 7281 frames of the set's data the same, bit for bit, with 802 decodes cut short by a
  limit along the way. One place differs from MAME's on purpose: joint stereo's bands above its
  bound. MAME 0.289's loop for them stops at the bound, so it drops them and reads the rest of the
  frame out of step. Here they are decoded as ISO 11172-3 has them, and MAME has made the same
  fix since 0.289. The set's data is all plain stereo
  (128 kbit/s at 32 kHz), so this doesn't change what it plays.
- **When a write is heard.** MAME brings the board's stream up to date only at its own sound
  updates, so a write is heard from the start of the update it falls in; here each 32 kHz sample is
  made at its own time, after the writes before it. Against MAME 0.285's recording of the board's
  own channels, over a minute of a game coined up and started (`-mame285`), the Z80's writes to the
  stream's ports are the same, value for value and to within 45 microseconds. The music starts in the
  same half second, each half second's loudness agrees to within 4%, and the waveforms correlate at
  0.987 to 0.999, ours 10 to 12 ms later.
- **The Z80** runs whole instructions to each edge of the link's clock (MAME's stops within one at a
  slice's end); nothing but its i8251 sees it. Its interrupt is the i8251's RxRDY, its data bus
  0xff when one is taken. Its own TxD goes nowhere, as in MAME.
- **Panning 3**, which the Z80 never writes, plays silence here; MAME moves the update's later
  samples up in its place. What bit 7 of the volume does isn't known (MAME's note).
- **On Model 2C-CRX** one set and its three clones carry the same board, listening in on the main
  board's TxD to its sound board, as in MAME. Against MAME 0.289 over a minute of attract mode, the
  mix's loudness is MAME's to within 1% and its waveform correlates at 0.95-0.96 (MAME's libretro
  output is 35 ms behind ours on every set, the digital board's or not).

## The second digital sound board

The DSB2 (`src/dsb2.c`), on one Model 2C-CRX set and its three clones: a 68000 listening in on the main
board's TxD through its own i8251, and MPEG audio layer II out of its ROMs, as MAME 0.289's dsb2.cpp
has it.

- **Its clocks are MAME's guesses**, which nothing documents: the 68000 at 8 MHz and a level-2
  interrupt at 1 kHz, held until taken. The i8251's RxRDY is level 1.
- **The stream's FIFO** takes MAME's commands: start, end, play and stop, each with the player's
  number in its low bit (MAME plays one stream). A window outside the ROM, or empty, isn't played
  (MAME's guard). Volume and panning are MAME's defaults, which nothing writes.
- **Against MAME 0.289** over the 17 seconds MAME's libretro core runs the set before it crashes:
  the loudness, second by second, is MAME's (its envelope correlating at 0.999), and the waveforms
  correlate at 0.96-0.97, ours 1.4 ms later. MAME's output clips more often than ours.

## The original Model 2 board

- **A cycle after a wait on the TGP.** When the i960 reads the TGP's empty output FIFO it is halted
  until the TGP writes one. In MAME 0.285 it runs again a cycle earlier than in this port's copy of
  MAME's scheduler: by MAME's own clocks, its next instruction starts
  before the TGP's write that releases it, so MAME's time slice ended there, before the write. No event
  this port knows of falls there: not the main board's, nor the YM3438's timers or synced writes, nor
  the sound, I/O or drive boards' processors' clocks. The hardware has no slices: the i960 runs again
  when the word is there. Until the slice is found, traces are compared without the clocks after the
  first such wait (`tools/tracecmp.py -l`).
- **A stick at rest.** MAME reads a stick whose default is an end of its range as resting in the
  middle of it (one set's brake: 0x80, not its default of 0x00); the sets follow MAME
  (`tools/mksets.py`). The cabinet's own rest is open.
- **The link board, with no other cabinet.** A set that turns its link board on waits for the board to
  answer each frame before it starts its music. With only the board's registers (MAME 0.289 as
  built by default), the set never gets an answer and stays silent. MAME 0.285 here behaves as
  m2comm's simulation (`M2COMM_SIMULATION` in 0.289's source) does when a cabinet's output comes
  back to its own input: its flag and shared RAM read the same, frame by frame. This port runs that
  simulation as a ring of one cabinet, so what it sends it reads back at once. A set then brings its
  link up as master of one at the same frame as in MAME 0.285, and sends the sound board its music at
  the same time. What the real board does alone, with no cable in, is open.
- **Polygons, against MAME 0.285.** The picture is MAME 0.289's renderer. MAME 0.285 cut each polygon
  into a fan of triangles, took a texel's depth from x86's approximate reciprocal (rcpss, whose result
  differs between Intel and AMD) and set a span's texture start without 0.289's sub-pixel correction.
  So on textured surfaces 2-8% of pixels differ from 0.285's, nearly all by under 8 levels of 255,
  and the polygon count the i960 can read counts 0.285's triangles. `mdlrun -mame285` draws as 0.285
  did, and then every frame compared (three sets, frames 1500 and 2400) matches MAME 0.285's pixel for
  pixel.

## The 2A-CRX board

- **Its sound.** The SCSP is Mednafen's (by way of arqSAT, in Arqulators), not MAME's: the maintainer chose it
  over a port of MAME's. Its MIDI port times its own bytes, so the serial link's bits differ
  from MAME's device_serial_interface by up to a bit's time, and the samples are not MAME's. The 68000
  waits a clock on each access to the RAM and the SCSP, as MAME's map has it (its before_delay; the
  Saturn's figures, which MAME says it took, are longer). Against MAME 0.285's recording of the same
  seconds of attract mode, a set's music starts in the same second and rises and falls with MAME's.
  The sets select the chip's 18-bit DAC, for which Mednafen's SCSP shifts its 16-bit mix left two bits
  and still hands it on as 16 bits: four times as loud as MAME's (12 dB), and wrapping round past a
  quarter of full scale. MAME keeps the 18-bit DAC at the 16-bit mix's level, as any DAC on the chip's
  output would be (its top 16 bits are the mix itself), so Model 2 has Arqulators' SCSP leave the
  shift out (SCSP_DAC18_SHIFT). Against MAME 0.289's libretro core over 30 seconds of attract mode,
  2A, 2B and 2C sets are then 0.8 to 1.05 times MAME's loudness, their waveforms correlating at 0.92
  to 0.98. One 2A set is about a third of MAME's: it keeps the master volume at its top, so that isn't
  MVOL's curve (Mednafen's 3 dB steps against MAME's straight line); not found yet. The sound
  program's RAM is MAME's to within a few bytes until the music starts. One set (8b22b1e7) is silent
  in attract mode in both.
- **One set's attract mode** (d076e69d) shows other teams and another stadium than MAME's from about
  frame 800. Its RAM is MAME's at frame 59; in frame 59 the i960 waits on the TGP's full input FIFO,
  and MAME 0.285 has it run again a clock earlier than here, as after a wait on the TGP's empty output
  FIFO (above, for the original board). By frame 60 the set's idle loop has made two fewer passes, its
  random numbers take that count in, and by frame 100 they are MAME's no longer. Kept: the hardware
  has no time slices. The 315-5838's sets match MAME 0.285's picture at frames 300 and 600 and part
  from it later, likely the same way (not traced). Both read 0x0062fffc often, which nothing in
  MAME's map answers.
- **The 315-5881's status** always reads ready, and its address's high half is taken as 0 whatever is
  written, as in MAME.
- **The 315-5838** (317-0229) on three 2A-CRX sets: MAME doesn't know its cipher for them. Its
  stand-in gives two spaces and then a 48-byte string the program checks, read two
  bytes to each half-word with the first in the high byte, as MAME's compilers order the two reads in
  its data_r; the tables the program uploads, and the compressed data it leaves in the chip's RAM,
  go unused. arqMDL gives the same, taking the string from the set's program (by its CRC-32), so it
  keeps no copy of it. The status bit at 0x01d8400c changes at each read, as MAME's status read for these sets has it.
- **Sets on more than one board:** clones on 2A-CRX whose parents are 2B-CRX sets need the parent's zip.
  The set with Model 1's sound board beside its own runs both on the one link, each answering on the
  main board's RxD (where, as in MAME, the last to change the line counts), their samples added.
- **The motorbike cabinets' seat** (`seatAnswer` in `src/model2.c`, five sets on 2A-CRX): the deluxe
  cabinet's drive board tilts the seat, and its program isn't dumped; MAME has no board there, and the
  deluxe sets stop on their check of it. Read from the programs of 3cda53d5 and a5aa744a
  (disassembled): they wait for CE on the 315-5649's port D, send a command from 70 to 8F on port E
  (inverted), and wait for CD; a5aa744a then sends E0 to EF and wants one bit low for each, the low
  three bits' own. B0 to B7 are faults, by their messages. The stand-in answers that at once, a seat
  at rest. A guess: that C0, which both send as they start, is what starts the board over. The two
  twin sets draw the same with it or without.
- **Two modified sets' protection:** 52d46a03's PIC (MAME's maxx_r, by a count of its reads) and
  df895b84's banks over a megabyte of the data ROMs (gtx_r) are MAME 0.289's simulations. Without them
  the first stops on its settings screen and the second draws a garbled sign in its races.
- **The drive board** (`src/driveboard.c`, two sets and their clones, b3e245f8's on the original
  board and b82f6f5d's on 2A-CRX): its Z80 runs its program as MAME's does, behind the main board
  (nothing there reads it back), brought up to each command, each vertical blank and each frame's end.
  Logged over 5000 frames with MAME's inputs (`mdlrun -tdrive`, and `-mamedrive` for MAME's
  unconnected A/D converter), its I/O is MAME 0.285's, value for value in the same order; on
  b3e245f8 20 of 418 changes fall a frame apart, all at a frame's edge, and on b82f6f5d only the
  watchdog's port differs, its first write 0xff here and 0x00 in MAME (the Z80's A at power-on, which
  the chip leaves undefined). From its program: the first 315-5296 gives the main board's command on
  ports G and H, and its port D echoes each one, a reply MAME wires to nothing (the main boards' ports
  for it read 0xff, here too; on b82f6f5d the main board sends no command after its first, in both,
  maybe waiting for it). The second's ports C and D are the board's two 7-segment LEDs, showing the
  command in hex (segments active low: 0xc0 "0", 0xf9 "1", 0x8e "F"), and its port G the motor,
  active low: bits 0-5 the torque, bit 7 low one way and bit 6 low the other, both high for off. The
  MSM6253's first channel reads the wheel's position, which MAME leaves unconnected (0xff, the wheel
  hard over); here it reads where the player steers, as the main board does (a guess: the cabinet may
  have a pot of its own for it, scaled otherwise), and b82f6f5d, which reads all four channels, gets
  0xff on the other three. The torque then answers the wheel (steered left it falls, right it rises),
  but in a race it holds a steady push one way, a pad having no wheel for the motor to turn. So the
  rumble (Input: Wheel Rumble) is by default how fast the torque changes, sixteen steps in a frame for
  the full strength (a ramp moves it two), or else the torque itself. The commands seen (0x2x, 0x3x,
  0x4x, 0x5x, 0x7x) look like the family Supermodel's Model 3 wheel board documents (friction,
  vibration, a power slide, turning the wheel, the steering's set-up), read for behaviour only; the
  board's own program makes the torque from them here.
- **Controls:** MAME's five gear buttons (neutral and gears 1 to 4, its gearbox read) are Gear Up
  and Gear Down here, from neutral; the bits the gear gives are MAME's. A light gun's off-screen bits
  are MAME's: a gun within 5% of its range's ends. A 2A-CRX gun set started and fired at the
  screen's middle matches MAME 0.285 pixel for pixel through the first two shots; from the third it
  is about a frame ahead, and with the shot a frame later it is near MAME's but not the same, so the
  difference is in when MAME's script and mdlrun's -input set the trigger within a frame. Not traced
  further. The four-player set reads players 3 and 4, and
  their start buttons, at rest (two pads), as MAME does with the cabinet set for two players.

## The 2B-CRX board

- **Its FIFOs and the SHARC's flags** are MAME's (model2b_state::machine_start): 16 words each way;
  the i960 halts on a full FIFO to the SHARC or an empty one from it, as on the other boards, while
  the SHARC reads a 0 from an empty FIFO and writes past a full one without stopping, its program
  testing its flags first. Flag 0 says the FIFO to the SHARC is empty. Flag 1 is said, in MAME's
  reset, to be the FIFO from it being full, but MAME sets it from the FIFO *to* it, whenever the FIFO
  from it moves; kept as MAME has it. A change of flag the i960 makes waits for the next sync, as
  MAME's set_flag_input defers one made from another device.
- **Words written past a full FIFO.** MAME keeps any number; arqMDL keeps 2048. A block of the
  SHARC's results, a hundred words or more, comes out faster than the i960 reads them: with room for
  64, one set lost a few of a block's words and its i960 waited on them for good, its fights drawn
  with no polygons.
- **Timing.** MAME runs this SHARC through its recompiler by default, whose DMA moves a block at once
  after a quarter of its words' cycles, and which defers the core's write stall; arqMDL ports the
  interpreter, which moves a word a cycle (MAME's own interpreter, run with -nodrc, draws the sets
  checked as its recompiler does). The 18000 Hz quantum MAME sets for the board never binds
  here: the board's slices already end at each line (41 µs) or sooner.
- **Against MAME 0.289** (its libretro core on the test machine, which is that version), at frame
  1200 of attract mode: five of the fifteen parents' pictures match pixel for pixel. Eight more show
  the same scene a frame or more apart (one, whose box behind a line of text is drawn every other
  frame, a frame out of step), and two show their attract mode where MAME stops on the coprocessor's
  error screen. The eighteen clones likewise: their parents' scenes, three where MAME shows that
  error.
- **One set's motion board** (MAME's rchase2_drive_board_r): port D answers each of four commands
  written to port E with a bit low, as MAME's stand-in does; the cabinet's own Z80 board and its
  CXD1095, which MAME runs connected to nothing, aren't run.

## The 2C-CRX board

- **Its FIFOs** are the TGP's (MAME's model2c_state::machine_start): 8 words each way; the MB86235
  stalls on an empty FIFO in (the instruction runs again) and halts if it is still empty after a
  sync, and halts when the FIFO out is still full after one, as the i960 does on its sides. MAME
  holds the chip halted from reset and lets it go when the i960 ends the program's upload, without a
  reset.
- **Its program** is 64-bit words, which the i960 writes 32 bits at a time, low half first. Its
  external bus has the buffer RAM at 0x400000 (mirrored to 0x7fffff) and the data ROM at 0x800000.
- **Its map** is 2B's (texture RAM at 0x11000000, luma at 0x11400000, the coprocessor's status at
  0x980014) with 2A's 8251 at 0x1c80000.
- **Against MAME 0.289** (its libretro core on the test machine): all ten parents and eight clones show
  MAME's picture at frame 600, or 1200, or the frame before it, to within 100 pixels, single texels
  scattered over the polygons (rounding, as on 2B). Why most sets are a frame behind MAME's count
  isn't known. MAME's run of one set stopped after frame 600, where its picture and ours match.
- **One set's attract music** stops after two seconds here and plays on in MAME. Its main board
  sends a MIDI System Reset (0xff) while the sound program is still setting up; the byte waits in
  the SCSP's input FIFO, as in MAME, and when the program enables interrupts its handler restarts the
  program. Here that comes at 2.9 seconds, and a click is heard; MAME is silent until 8.7 seconds, and
  its music then plays on. Where the two part isn't found yet. The other 2C sets' sound is MAME's:
  silent in attract mode in both, or rising and falling with MAME's.

## The MB86235

- **MAME's interpreter**, function by function (`src/cpu/mb86235/mb86235.inc` lists what looks wrong
  in it and is kept: FEA and FES keep only the exponent and OR the new one in; CFIB sets AU and AV
  and never clears them; FMUL never clears MV or MU and sets MU on a zero result; NOT and NOP read
  their unused second operand; branch conditions 14, 15 and IF are never true).
- **Floats** are the host's single precision, with x86-64's NaNs put in by hand, so that the bits are
  MAME's on any host. FLOG calls the C library's log, which may round a unit differently on ARM.
- **Checked against MAME 0.289's interpreter** in lockstep, on random code (`tools/mb86235fuzz.cpp`):
  25 million tests over eight seeds, and 7.8 million under UBSan, no differences. It found two, both
  in which NaN comes out when both operands are NaNs (FMUL's and FADD's), now MAME's.

## The SHARC

- **MAME's interpreter**, with what looks wrong in it kept as it is (`src/cpu/sharc/sharc.inc` lists
  each): host boot starts at 0x20005 though it sets 0x20004; an interrupt is chosen from all those
  pending, masked or not, once an unmasked one is; the status stack holds four, not five; RTI pops it
  even when its condition fails; register-form ASHIFT and BTGL aren't there (MAME stops on them).
- **A float out of an integer's range** (or NaN) converts to 0x80000000, as MAME does on x86-64.
- **Checked against MAME 0.289's interpreter** in lockstep, on random code (`tools/sharcfuzz.cpp`,
  which builds MAME's own source beside the port): 16 million tests over eight seeds, no differences.
  It found two, both now MAME's: a write to MR0 from a register clears all of MR (MAME's mask is a
  32-bit constant, complemented to 0), and ABS of 0x80000000 gives 0x80000000 with no flags (MAME's
  std::abs, undefined there, compiled by GCC or Clang). SCALB's exponent sum wraps, as MAME's does.
  Not covered: the host's DMA and the flag inputs, whose timing is the board's.

## The PowerPC 603e

- **What the manuals leave undefined** is given as follows: divw by 0, or of 0x80000000 by -1, gives
  -1 for a negative dividend and 0 otherwise, and divwu by 0 gives 0; mffs's and fctiw's high words
  are 0xfff80000, as a 750's are; fctiw leaves FPRF as it was. Each is a
  guess until a game shows otherwise.
- **fres and frsqrte** give the correctly rounded result, not the 603e's estimates (to 1 part in 4096
  and 32), whose exact bits Motorola doesn't publish. A game that checks them would see a difference.
- **rfi copies SRR1's bit 0 to the MSR**, a reserved bit the PEM says is kept; after a TLB-miss
  handler, whose SRR1 holds CR0 in bits 0-3, it is CR0's LT. Whether a 603e keeps it is unknown.
- **mtspr to 268 or 269**, the time base's numbers for reading, does nothing. Step 2's BIOS writes
  TBL through 268 in supervisor mode, where the PEM lets an implementation trap or give undefined
  results, and the boards boot, so the 603e doesn't trap; whether it writes TBL is unknown (MAME
  ignores it). Other SPRs the 603e lacks still take the illegal-instruction exception.
- **Checked against qemu-ppc** (10.2.1, `-cpu 603e_v1.3`), on random user code (`tools/ppcfuzz`):
  100,000 programs over twenty seeds, no differences. Where qemu parts from the PEM, the fuzz build
  takes qemu's way or leaves the bits out: qemu sets FX at every exception, not only when an exception
  bit goes from 0 to 1, but not at mtfsb1; it doesn't keep FR; it clears FI and sets FPRF's C bit at
  an invalid compare; it doesn't set FI at an overflow; it sets VXIMZ alone where a multiply-add has
  both an SNaN and infinity times zero (the PEM allows both); its mffs and fctiw high words differ; it
  keeps XER's reserved bits. Programs that compute with the bits left out are skipped. It found seven
  bugs, all fixed: mtfsf and mtfsfi setting FX by the usual rule, a writable reserved FPSCR bit, FR and
  FI left set by a NaN result, a single-precision multiply-add's exact zero signed by the wrong
  rounding mode, fctiw of an infinity, VXIMZ missed when frB was a NaN, a zero divide raised for
  infinity over zero. `ppctest` found a machine check's wrong SRR1 bit and its MSR[ME] left set.
- **Found by Model 3's sets:** a TLB entry matched on the VSID, the API and the set but not on EA
  bits 10-14, so pages 128 KB apart in one segment shared an entry (a Step 1.0 set read a length
  through the wrong page after its title); `ppctest` now checks such a pair.
- **A misaligned access across a page boundary** is split, as MAME splits it, with a DSI if the second
  page's translation fails (the 603e manual's section 4.5.3). Its section 4.5.6.1 says such an access
  under page translation can take an alignment exception, and this core took one; but a Step 1.0
  family's attract copies from a ROM resource at an odd address, a word of it ending at a
  page's 0xFFD, and its BIOS's handler for the exception stops the board (in all four of its sets,
  the upright's too); a Step 2.1 brawler's two sets stopped the same way on their title, and now play
  their 3D attract. Which accesses, if any, a 603e does raise it for is unknown.
- **Not checked against anything but the manuals:** the supervisor side (`ppctest`), the cycle
  counts (MAME's front end's, unchecked until a trace of a game can be compared), and little-endian
  mode.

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
  arqMDL follows 0.289 in all of them. Two more show against 0.285's pictures of one second-board
  set while the V60 traces agree, both in the tile layers: 0.289 draws the back two layers opaque,
  so where 0.285 shows black the board shows their color 0 (grey there), and in one field 0.285
  shows none of the credit text that 0.289's drawing does. 0.285's source hasn't been read to
  confirm what changed.
- **What MAME 0.289 leaves to chance:** a display list without an end, an upload or object outside
  the color RAM, polygon RAM or ROM, and more polygons than its arrays hold. These run past MAME's
  arrays or never stop. Here each is counted (`mdlrun` prints the counts):
  - the walk stops after 65,536 commands;
  - an object with its color or polygon address out of range isn't drawn, as in MAME after 0.289;
  - uploads to the polygon RAM wrap;
  - other reads outside give 0, and other writes outside are dropped;
  - polygons past 32,768 in a viewport are dropped.

  None of the sets does any of these in its first 1,500 fields. In 3,000 fields of a scripted game,
  none sends an out-of-range address or a list without an end.
- **The polygon RAM** is 0x8000 words, with uploads wrapping in it. That follows MAME after 0.289,
  which presumes it to be the memory board's four 32K x 8 SRAMs. (0.289 allocated 0x400000 words and
  saved 0x40000.) The sets use under 0x600.
- **When the picture is drawn:** at the end of the vertical blank, before the field's number goes
  up, as MAME does with VIDEO_UPDATE_AFTER_VBLANK. The drawing sets bit 6 of the list control from
  bit 3 when bit 2 is clear, which the V60 can read.

## The Model 3 board

`src/model3.c` follows MAME 0.289's driver (`model3.cpp`, `machine/model3.cpp`), with the 53C810
(`src/lsi53c810.c`), the RTC-72421 (`src/rtc72421.c`) and the tile generator (`src/model3video.c`)
ported from its devices. Where it differs, or stops short:

- **MAME's per-set ROM patches are not taken:** it patches out JTAG checks, force-feedback waits and
  one set's own bug. arqMDL runs the ROMs as dumped; a set that needs one is looked at on its own,
  and the fix goes in the hardware where it can.
- **The bridge on Step 1.x** is always the MPC105, as Supermodel has it. MAME gives ten Step 1.0 and
  1.5 sets the MPC106; with it, four Step 1.5 versions of one sports game find the MPC106 and use its
  second address map, at 0xfec00000, which their page tables don't cover: a data TLB miss there
  begins a spiral of faults, and they never draw (MAME marks them not working, with "massive memory
  trashing and page faults"). With the MPC105 they play their attract. The other six run as before
  with either bridge: two Step 1.5 sets play the same attract, their timing a little apart; of four
  Step 1.0 sets one plays the same, and three stopped on the same I/O board error, as MAME notes (their
  cabinets' mechanism board, below).
- **One Step 2.0 set's error screen:** from a blank EEPROM its defaults set the country (setting 10)
  to Japan, and about 26 seconds into that country's attract it calls its own fatal-error routine
  (code 701), "unknown error code", as MAME does. The call is in the program ROM: the attract prints
  message 701 then 700 (PRESS START BUTTON on each player's side), and the first of those calls (at
  0xafc1c in RAM, copied from CROM at 0x6afc1c) reads 4bf6005d, a call to the fatal routine at
  0xfc78, one byte from 4bf6735d, the text routine at 0x16f78 that the code around it calls. Either
  the dump has a misread byte (an EPROM losing charge turns 0 bits into 1, not 0x73 into 0x00), or
  the game has a bug in a path only the Japanese setting takes, and its boards were set to another
  country. The set now starts with a default EEPROM (`eepromDefaults` in `src/model3.c`): the game's
  own defaults with the country set to 1, the plain export title (2 shows an Australian one), which
  the game keeps. Choosing Japan in it would still reach the call.
- **The mechanism board.** One family's deluxe and standard cabinets move the rod with motors, run by a
  board of their own (a KL5C80A16 with a 315-5296 and a 315-5649) that the main board talks to over
  its 315-5649's ports: it drives port E with a command and reads the board's answers on ports C and
  D and on port B's high half. At power-on the game sends 32 test commands and wants a fixed answer to
  each, or shows its I/O board error; then it starts the mechanism (C0) and waits for its ready bit.
  MAME has the board's CPU and ROM in one of the three sets but connects them to nothing. Here the
  board's side is followed from that ROM's program (`mech` in `src/model3.c`): it takes a command
  once its 4 ms timer interrupt has seen the same lines four times running, flips a status bit for
  each, answers the test from its two tables, and reports what the D0 to D6 commands pick: its
  switches, its status, its DIP switches (all through the same two bytes, so after C1 to C3 it repeats
  the last report, which the game reads for its status). What it doesn't have is the mechanism: the motors and the
  brake move nothing, the switches rest (the limits open, the line's four sensors off), the board
  reports no fault, and its start-up takes the five seconds its program takes when a DIP switch says
  there's no mechanism, where the real one's homing time is unknown. The rod's two buttons reach the
  game through the board's switches, from the pad's buttons MAME gives them; the line's sensors (the
  rod's direction: up, down, left, right, the low half of the D0 report, which the game smooths
  over six reads and uses for the direction of the line's pull and in the fight) aren't on any
  control yet, so the rod always reads as centred on the line (open: whether they belong on one).
  The game's input test shows its analog inputs as the rod's pull and swing positions, TENSION, the
  reel's speed and the stick: MAME's AN0 to AN5, with AN2, which MAME leaves unused (0xff), the
  line's tension. The program takes the pull on the line as (AN2 - rest) x 16384 / (max - rest),
  with the rest and maximum from the pot ranges it keeps (the slack pot's start at 0x06, 0x75 and
  0xe4, as low, centre and high), so 0xff was more than full tension all the time; and the reel
  (AN3, centre 0x80) below its centre is wound backwards, which the game shows as "Winding
  opposite!", where MAME's pedal rests at 0. `PORT_FIXES` in `tools/mksets.py` puts the tension on
  the left trigger, resting at 0x06 and rising to 0xe4, and the reel on the right trigger, resting
  at 0x80 and wound forward to 0xff. With the board, the PowerPC's page-crossing fix and a cleared
  backup RAM (below), all four sets play their attracts and, with a coin, their game.
- **Backup RAM** starts cleared, as Supermodel has it; MAME fills it with ones. Games keep their
  credits there and don't check it at power-on, so from ones a fresh board had 255 credits: the
  soccer series showed 99 and PRESS START, a rail shooter and three fishing sets 9, and the export
  deluxe fishing set, which doesn't cap them at 9, drew the tens digit of 255 from a glyph table
  of ten and wrote a message through texture data until it ran off the end of memory (about 44
  seconds in). Cleared, they show no credits and ask for coins; a motorcycle set that went to its
  bike-select screen within 20 seconds now waits for coins first. A real board's RAM comes up in no
  set state; a cleared one is what an operator's backup clear would leave (unchecked).
- **The comm board** answers as MAME's stub does (its registers read back, its 68000 never runs), so
  sets see no link.
- **The real-time clock's interrupt** is not wired to anything.
- **The sound board** is Model 2A-CRX's (`src/model2snd.c`) with the second SCSP and its RAM at
  0x200000 and 0x300000, as MAME's `model3_snd` map has them; the second SCSP's sound is added to the
  first's at 1, as MAME mixes them, and its interrupt and MIDI port go nowhere, as in MAME. The PowerPC's
  sound interrupt, while the 8251's control word has bit 5 set, comes a byte's time (320 us) after the
  last byte was written, as the link's transmitter would ask for the next. MAME's stand-in, a 1 ms tick,
  is a third of that: 08f41827 sent commands faster at the start of a run, filled its queue of 32 and
  waited for room with its interrupts off, stopped at the gate.
  2b805325's opening logo is silent with it: the game asks for a tune, stops it about a second later and
  fades it out by 6.9 seconds. With the 1 ms tick the tune played on to second 11; at a dozen other
  paces and offsets it never starts (open: whether a board plays that first second).
- **The serial link's timing:** its 500 kHz clock gives 41 edges a line (it was 82 before the sound board
  came, twice the rate). The PowerPC runs a whole line, then the sound boards run up to each of that
  line's edges in turn, so what the PowerPC reads of the 8251 is up to a line (41 us) late. MAME syncs
  its CPUs at 600 Hz on Step 1.0 and at its default elsewhere, coarser still; a MIDI byte takes 320 us.
  Over the first 30 seconds of the sets that play then, the sound's loudness follows MAME's,
  starting in the same half-second.
- **The Real3D** is drawn as MAME 0.289 draws it (`src/model3real3d.c`), in software: its display
  list's viewports, culling nodes and matrices, models from polygon RAM or the video ROMs, lighting,
  clipping, textures from the FIFO or the video ROMs, bilinear filtering and MAME's six kinds of span,
  with the tile layers over and under, as its `screen_update` puts them. Where MAME's C++ leaves a
  result to the machine (a float out of an integer's range, its filter's rounding), it is done as MAME
  on x86-64 does it. MAME's limits stay (two lists deep, 50000 opaque and 15000 translucent triangles a
  frame); where MAME would read or write past its memory, this port wraps or reads 0, and it stops
  walking a display list that loops. An upload drops every decoded texture it overlaps, where MAME
  drops only those that start in the tiles it covers.
  A Step 1.5 or later culling node can move the textures of its models and its children's: word 2,
  bit 15, turns its offset on, bits 7 to 12 and 0 to 4 give it in 32 texels (wrapping in the sheet)
  and bit 14 flips the sheet, as Supermodel reads it. MAME has no such offset, so a Step 2.1
  brawler's fighters wear pieces of each other's textures there, and one half-used texture shows as
  colored noise; with it, each wears its own.
  A polygon's header word 4, bit 7, turns on what Supermodel calls the translator map: its colour is
  taken times 16. MAME has none, so a Step 2.1 truck game's driver, textured and colored 101010, had
  a black head; times 16 his face and hair show as the texture has them. Supermodel also inverts the
  texture when header word 6's top bits are 2, which isn't followed here.
- **The light's normal** departs from MAME, following Supermodel's hardware-tested behaviour (so the
  comparisons below hold only for scenes without it): MAME lights every polygon by the normals in
  its vertices' low bytes. Only a smooth-shaded polygon (header word 1, bit 3) has those; any
  other is lit by its own normal (header words 1 to 3), and a fixed-shaded one (bit 5, not smooth)
  carries the sun's term itself in its vertices' x bytes, signed (a render setting through the
  JTAG port, not followed, makes it 0 to 1). The change is a slight shift on some polygons (5 of
  19 parents at frame 2400).
- **A texel's middle** is half a texel in from its corner, as Supermodel has it; MAME puts it on the
  corner. A real board shows which: one set's logo has letters whose faces sit on the first edge, white,
  of a repeating texture that runs from white to black. On the corner they are the white (a grey of 120
  to 127 as lit), half a texel in an even mix of the two (56 to 63). In a video captured from a Model 3
  board (youtube.com/watch?v=kraFwQluDpY, at 25 and 30 seconds) they are 56 to 63, with the same bright
  bevels, and they are dark on a cabinet's screen filmed by someone else (PK2ZI6vjBEM, at 330 seconds).
- **Real3D's own PRO-1000 Developer's Guide** (version 4.0e, archived from real3d.com/support/pro in
  May 1998) describes its library, not the header bits, but bears out several readings taken from
  Supermodel: translucency is holes in a polygon's pixels, in one of two patterns that are each other's
  opposite; a contour texture has a one-bit mask with anti-aliased, translucent edges; a texture isn't
  blended across its wrap unless asked; a polygon's translucency is its own times its texture's times its
  culling nodes'; fog is an offset plus a density times the distance, held to its most; a luminous polygon
  takes no light at all (but see Step 1.5's, below). Texture coordinates are "relative to the lower left corner of the texture map",
  as with a texel's middle half a texel in. It has nothing on highlights (the PRO-1000's library has none).
- **Step 1.5's luminous polygons** are drawn half as bright again as their color, as Supermodel has them,
  where Real3D's guide says at their own color. A video captured from a Step 1.5 board
  (youtube.com/watch?v=N6tzEZulFog) bears out Supermodel: with the video's response to brightness taken
  from the parts both rules draw alike, the mean of the other parts came out nearer to half as bright
  again in 14 of 18 moments of the attract mode (at 78, 80 and 84 seconds: 115, 103 and 88 in the video,
  112, 102 and 91 half as bright again, 74, 71 and 64 at their own color).
- **Fog** is drawn as Supermodel reads it; MAME has none. A viewport gives a color (node word 34), a
  density (35, its size; not a number turns fog off), a start (37's low half, signed, over 255)
  and a fog ambient (37's bits 16 to 23, over 255) the color is taken by; a polygon gives its fog
  intensity (header word 6, bits 11 to 15, in 16ths). Each pixel's color moves toward the fog's by
  the intensity times the start plus the density times its w, held to 0 to 1, before any blending
  with what is drawn. One fishing set's evening dock is lit by no ambient light with the sun
  behind it, so it was black against the sunset; in the fog it is a dark blue silhouette.
  Its scroll fog, on the tile layers, is drawn too (`fillFor`), but not a spotlight's light on it.
- **Against MAME 0.289's pictures** on the test machine: its core is built for x86-64-v3, where the
  compiler fuses multiplies and adds into FMA instructions, rounding once instead of twice. This core
  doesn't (its results are the same on ARM and x86), so on textured 3D a third of the pixels differ
  from MAME's, nearly all by 1 or 2 levels of 255. Built with the same fusing in `model3real3d.c`
  alone, as a test, every 3D scene compared matches MAME's pixel for pixel: a Step 1.0 set's frame
  1800 (3 million triangles drawn since power-on), a Step 1.5 set's frame 600 and a Step 2.0 set's
  logo at frame 1200. Of fourteen more parents at frame 1200, nine match pixel for pixel (most of
  them before any 3D), and three show the same 3D a frame or so out of step, or with a tile layer's
  blinking out of step; the others are the link screen and a set stalled on the JTAG chain (since passed). Whether the Real3D
  itself rounds as either does isn't known.
- **States** now hold the texture RAM (8 MB) and the 3D frame buffer, about 32 MB in all; the decoded
  textures are dropped at each load and decoded again from the texture RAM as they are drawn. With the
  GPU renderer the 3D frame buffer is not drawn, so a state saved there differs from the CPU's in it.
  The GPU has no picture of the state's last display list, so a load walks the list in the Real3D's
  memory again (`model3Real3dRedraw`); `mdlrun -statetest` with `-gpu` checks the GPU's first and last
  pictures from the state, and they matched on five 3D scenes. A game that had begun writing its next
  list into that memory when the state was saved would show that one, for a field.
- **The GPU renderer** (`src/gpu/m3gpu.c`) draws each pixel's texel, filter and color as the CPU does,
  but its own interpolation and blending put many pixels a level or a few off the CPU's, leaning a level
  brighter (on four 3D scenes: half the pixels or fewer, most by 1-3, a few hundred by more than 32 at
  polygons' edges). Its depth is w times 2^-34 in a float buffer, so every w keeps its order. A pixel any
  triangle drew is opaque even if it was blended by 0, as in MAME, where it is blended with the cleared,
  black frame buffer.
- **The Real3D's JTAG chain** follows Supermodel's reading of it (behaviour only): the ASICs and
  3D-RAMs in one IEEE 1149.1 chain (ten devices on Step 1.x, seventeen on Step 2.x), each ASIC with
  its ID code, a mode word and, on one, the three memory-size registers, the 3D-RAMs always bypassed.
  MAME answers only the IDs; a Step 2.0 set and a Step 2.1 set, with their clones, check the chain
  further (they shift patterns through it and read them back a device's length later) and wait for
  ever without it, so MAME patches those calls out of their ROMs. They now pass. Step 2.1's Jupiter
  and Earth give 0x516c7057 and 0x516c5057 (Supermodel's), where MAME gives Step 2.0's. The mode
  words are kept but not used: one Mars bit clamps the sun's light in Supermodel. Step 2.1 sets that
  print what they find at boot now say a daughter board was detected (the chain's second half), where
  they said none was; their attract runs as before, a few frames apart. One Step 2.0 prototype now
  gets past the check and stops on its own debug message about an illegal loop (in its program).
- **The drive boards** (`src/m3drive.c`): the sets whose program the set carries (a wheel's board,
  and the force-feedback lever's on the Step 2.1 set above) run it on a Z80 at 4 MHz, as Supermodel
  does: the command on the 315-5649's port E, the answer on port D, its A/D converter reading the I/O
  board's inputs for the same controls, a non-maskable interrupt every 2.5 ms while the board turns
  them on. The lever's set showed "failed feedback lever initialize" without it, after the JTAG check;
  the wheel's sets now see their board start up (about ten seconds, its wheel centring) before their
  attract, where they read 0xff before (the linked sets' settings screen now says the drive board
  is initialising, hands off). The Step 2.0 deluxe version of the rally set, black before, plays its
  attract. The motors drive nothing.
- **The ski cabinet's board** (`src/skiboard.c`, on one Step 2.0 set and one 2C-CRX set) has no
  program in the sets; it follows what the games ask of it. Once the main board drives its command
  lines it reports CF, CE, CD and CC, a second each, then its status (0xff, nothing at fault) or what
  a D0-D7 command picks (D1 its DIP switches, D4 the foot sensors). The games wait for CE, send their
  settings, and wait for 0xff; any other status is a trouble code (an incrementing status, as
  Supermodel answers, shows code 11). Both now pass their check and play their attract.
- **The Real3D's ping_pong bit through Step 2's DMA:** a register read through the DMA's command
  register gives the status with its ping_pong bit (0x02000000), which flips once a frame at the line
  the tile generator's register 0x08 gives, and all ones for the rest, as Supermodel has it. MAME
  flips every bit at each read. The ski set (Step 2.0) times its frames by that bit: at boot it sets
  the decrementer to run out at the flip, and its vertical blank's handler reloads it. With MAME's
  value it measured the flip right after the vertical blank, the decrementer ran out inside a longer
  handler (from frame 1846, on a course title), and the game, waiting for the reload, stopped. Not
  changed: the direct read of the status at 0x84000000 keeps MAME's value (all bits flipping at each
  read, the vertical blank's in the first word). The DMA's busy time is still MAME's 50 us.
- **One Step 2.0 set's comm board:** it tests the comm board's RAM, finds it, uploads a program for
  the board's 68000 and waits for the board to answer (status bit 15), which with the 68000 held in
  reset never comes; it stays black. MAME lets the 68000 run when the set writes that register (a
  hack it notes for this set); Supermodel, without its net board, has nothing there, so the RAM test
  fails and the set goes on. With the comm board taken away it plays its attract here too.
- **The link sets** wait on their network screens, as they do in MAME, with no other cabinet. One
  Step 2.1 set stops on a cabinet network error that MAME patches out of its ROM (with the attract's
  sound behind it); here it stays there, silent.
- **The tile generator's row scroll and row mask** have no manual, and MAME and Supermodel differ. The
  games settle it. The row scroll (0xf6000, little-endian halfwords) moves a row left by single
  pixels and wraps at 512; MAME doubles it, and doesn't wrap. The row mask (0xf7000), which picks the
  layer of a pair in each 32 pixels, stays with the screen, its top bit the leftmost span; MAME's
  moves with each layer and starts from the low bit. That is Supermodel's way, without the 16 pixels
  of overscan its notes put before the first span: b6ac7ff4's title loses the end of its copyright
  line with them. With MAME's order the same title loses the start of a logo, and other sets a logo
  and their credit count.
  A layer's row scroll is on by its register's bit 15, which MAME doesn't read: 6a7016f5 clears the
  bit after a slide and leaves the old values in the table. With it on, the table is used in place
  of the register's own scroll, as Supermodel has it; no set seen has both.

## The sets

- MAME 0.289 marks two of the three TGP program ROMs (315-5711 and 315-5724) as bad dumps. The sets
  load with them, and the core says so. 315-5711 as 0.289 lists it is a repair of the older dump: two
  bits were set that shouldn't have been (MAME pull request 15649). One made a branch land in the
  middle of a routine's setup. The other made a loop add 2 to every result of a collision test, so
  that it never hit. A zip that still holds the older dump (CRC c5ddb8fc) has the two bits cleared
  as it loads, which gives 0.289's file.
- **One set's collisions** (9c6d08e2: fighters missing hits, or both falling to one) are fixed in
  MAME 0.289 and here, though 0.289 still marks the set not working and its source's header still
  lists them as broken. The cause was the TGP's RAM port: the set keeps its collision spheres as four
  words each (X, Y, Z, radius), in four blocks of 30 at 0x800, 0x880, 0x900 and 0x980 (two buffers a
  fighter), and its TGP program reads each coordinate across all 30 through page 4 (address bit 18),
  which steps four words at a time (MAME pull request 15582, June 2026). 0.285 moved page 4 a word at a
  time in a separate area, so its fights go differently from about field 2000 of a scripted game.
  `-mame285` does what 0.285 does there. With it, the scripted game's pictures at fields 2000 and 3000
  match 0.285's except for the shadows, which are the checkerboard of the other phase (0.289's
  change). Without it, the fighters stand elsewhere. The V60 hands the spheres over and takes the
  results back through the FIFOs only, so the V60's speed against the TGP's can't change the outcome.
- **One set's other known issues in MAME 0.289** (f33db1e4): ship models that disappear for a frame
  or two ("after recent changes"), and "indeterminate issues" with the analog controls.
  - Ship models: in 3,000 fields of a scripted game, no field here draws 40 or more quads fewer than
    the fields on either side. That holds with the V60 at 8 clocks an instruction, and also at 6
    and at 4, so the V60's speed doesn't cause it here. Whether it happens here at all hasn't been
    seen.
  - Analog controls: MAME doesn't say what the issues are, so there is nothing yet to check.
- One set's sound program is loaded twice by MAME, the second time only its first 128 KB (MAME's own
  comment on the line is a question mark). arqMDL does the same.

## MAME after 0.289

MAME has had no release since 0.289 (July 2026). These are its changes since then, to early December
2026, to the parts of MAME the board follows, and what arqMDL does with each.

**Ported:**

- **The V60's immediate destination** (pull request 16010). See "The V60".
- **The polygon RAM** (pull request 16892) is 0x8000 words. See "The video".
- **Objects with out-of-range addresses** (pull request 16877): an object whose color or polygon
  address is out of range isn't drawn. In 3,000 fields of a scripted game, none of the ten sets
  sends one.
- **The MultiPCM's voice registers 7 to 10** (commit d65391dcf).
  - Registers 7 to 9 are the envelope: attack and first decay rates, decay level and second decay
    rate, and rate correction and release rate. Register 10 is the amplitude LFO's depth. Choosing a
    sample loads all four from its header, and registers past 10 are ignored.
  - 0.289 took register 7 as the amplitude LFO's depth and clamped any higher register to 7.
  - Two sets' sound programs (86b7dc9f and f540c081) write 0x0f to register 9, 244 times in 3,000
    fields of a game. That is a release rate of 15, so the voice stops at key off. Under 0.289 the
    same write set the voice's tremolo to its deepest.
- **The MultiPCM's attack** (pull request 16177) rises exponentially from -63 dB, which matches the
  YMF278B manual's attack times. 0.289 ramped it in a straight line in decibels from silence. A
  sample that attacks at once sounds the same either way.
- **What the two MultiPCM changes do to the sound:** in 3,000 fields of a scripted game on four sets
  (86b7dc9f, f540c081, f33db1e4 and 88f85dfc), the sound differs from 0.289's in only one to three
  seconds of each. Over the whole game, the difference comes to 0.6 to 3.5% of the sound's RMS,
  with nothing more clipped.
- **The MPEG decoder's joint-stereo bands** (commit f43983b62): arqMDL already decoded them as
  ISO 11172-3 has them. See "The digital sound board".
- **The headset's look** (pull request 17027, not merged yet), for 5c6c3da3. MAME has two analog
  controls, yaw and pitch, each 0x00 to 0xff and 0x80 looking ahead. At the start of each field
  (scanline 0) it writes them into the shared RAM's words at 0x86 and 0x8a, over the pose put there at
  reset: 12868 + (value - 0x80) × 5000 / 128, up to about 35 degrees each way. arqMDL does the same
  from the first pad's right stick (left and up low, as MAME's stick controls), and not with
  `-mame285`. Centred, the words are the reset pose's.

**Not ported.** Each set ran 3,000 fields of a scripted game to check whether it does what these
change.

- **The i8251:**
  - A command that sets internal reset is taken as a plain 0x40, other bits and all (pull request
    16863). No set does this.
  - Clearing SBRK ends a break, and a false start bit is caught (16874). No set clears SBRK, and
    the link here never glitches.
  - RxRDY is driven only when it changes (16894). Here the interrupt line is worked out from TxRDY
    and RxRDY's levels whenever it is needed, so a repeated level can't drop an interrupt.
  - TxRDY comes back only after the write recovery time (16994). Here it comes back at once, so the
    main board's serial interrupt after each byte the V60 sends could come a few of the chip's
    clocks early.
- **The Z80 CTC** starts its timer when a channel goes from counter to timer mode without a reset
  (commit 99552e54d). No set does this.
- **The Z80 SIO's interrupt, DMA and status handling** (commits f6dfb51ef and ac746b061). The sets
  never set the SIO up for interrupts or DMA (see "The second I/O board").

**Open pull requests:**

- **17027** hooks up one set's headset (5c6c3da3): ported (see above). It also notes that the set's
  first MultiPCM ROM is all zeros, most likely a bad dump.
- **17083** emulates the R360 tower's own board (837-7337) for one set (7604f009), in place of
  MAME's table of replies. That board has two Z80s, a V9958 for the attendant's monitor, and the
  servo drives. It needs a kanji ROM that the set's zip doesn't have.

## Namco System 21 (the later board)

How far it runs: the two 68000s, the C148s, the shared memory and the five signal processors. All seven
sets get through their start-up checks and load the processors' programs. Two do so with the board as it
is; the other five were run with a test standing in for the C68, which isn't there yet and whose "ready"
they wait for.

- **The point ROM's sum.** Two sets (one game's) ask the master processor to add up the point ROM and
  compare the result with a value in their data ROM. The sum here is 0xee52d5df and theirs is 0xed53d5df:
  the low half agrees, and the top bytes' sum is 0xff too high. The adding is done by the chip's own
  program, and the files' bytes added up apart from the emulator give the same 0xee52d5df. So either one
  byte of the dump or the value itself is off. The program only writes "CPU:ERROR" in its status texts
  and goes on.
- **One set's "CPU:ABORT".** MAME changes a word of this set's program so that it doesn't set the word at
  200128h. Here the program is left as it is: its status text says ABORT, and both 68000s and the
  processors go on working. What the word is for is to be found with the 3D.
- **The key chip** (the master's data at 2000h to 200fh) reads as 0. Five sets show "ID:NG" and two
  "ID:OK"; none stops there. MAME answers it by which game runs and where its program is.
- **Writes to 280000h:** once, as each program starts. What they do isn't known.
- **The C139's status** reads as 4, MAME's "nothing linked".
- **One game's slave** clears memory from a register that other routines have changed since it was set, and
  so writes over 64 KB of its ROM. That is the program's own slip, and does nothing.
- **Turns.** The 68000s take turns of 32 clocks (MAME's are up to a 60,000th of a second).
