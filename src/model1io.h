/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// Model 1's I/O boards: a Z80 that reads the cabinet's controls and tells the main board through the RAM
// they share, with a 315-5338A I/O controller, an MSM6253 for the analog controls and a 93C46 EEPROM. The
// first kind (837-8950) has a Z80 at 4 MHz; the second (837-10859 and later) a TMPZ84C015 at 9.8304 MHz,
// a Z80 with its own CTC, PIO and SIO, interrupting the Z80 through a daisy chain, and DIP switches. They
// follow MAME 0.289's model1io.cpp, model1io2.cpp, 315_5338a.cpp, msm6253.cpp and eepromser.cpp
// (BSD-3-Clause; Dirk Best, AJR, Aaron Giles); see LICENSES/BSD-3-Clause-MAME.txt. The Z80 is Arqulators'.

#ifndef ARQ_MDL_MODEL1IO_H
#define ARQ_MDL_MODEL1IO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

// The first kind's Z80 runs at 32 MHz / 8: a clock is 20 of the main board's 80 MHz units (a quarter of the
// V60's). The second's runs at 19.6608 MHz / 2, 3125/384 units a clock.
enum { M1IO_UNITS_PER_CLOCK = 20 };

// What the board reads from the cabinet: its three digital ports and its eight analog inputs (the second
// four when the program switches to the second set of controls), the four buttons on the board itself
// (active low) and its three DIP switch banks (the second kind's; the first reads them in place of the
// digital ports when switched to its second set of controls). On an R360 cabinet, what its controller
// reports as the throttle.
struct Model1IoInputs {
	uint8_t digital[3];
	uint8_t analog[8];
	uint8_t buttons;
	uint8_t dsw[3];
	uint8_t throttle;
	// The light guns' positions, in MAME's order (player 1's y and x, then player 2's), with each one's
	// range (its port's PORT_MINMAX).
	uint16_t gun[4], gunLow[4], gunHigh[4];
};
extern struct Model1IoInputs model1ioInputs;

// A byte of what the light guns' reader gives (the second kind's FPGA, MAME's fpga_r, and 2A-CRX's
// gun reader on the 315-5649, MAME's lightgun_mux_r): 0 to 7 the positions, low byte first, and 8 the
// off-screen bits (a gun within 5% of its range's ends, bit 0 player 1's, bit 1 player 2's).
uint8_t model1ioGunRead(int offset);

// Powers the board on, of the second kind or the first, with its BIOS (rom, at least 16 KB for the first
// kind and 32 KB for the second), the EEPROM's contents (128 bytes, or NULL for a blank one) and the main
// board's 2 KB of shared RAM, which the board writes through its I/O controller. With r360, the second
// kind has an R360 cabinet's controller on its drive port. False if the BIOS isn't there, and the board
// then does nothing.
bool model1ioPower(bool second, bool r360, const uint8_t* rom, uint32_t romSize, const uint8_t* eeprom, uint32_t eepromSize,
	uint8_t* sharedRam);

// Whether the Z80 runs (the board has its BIOS), the Z80's clock in the main board's units since
// power-on, and one instruction of it. Before each access to its I/O controller, which the V60 sees through the RAM
// they share, it has the main board catch up (model1SyncTo).
bool model1ioRunning(void);
uint64_t model1ioTime(void);
void model1ioStep(void);

// The outputs the program drives: the cabinet's lamps (the first kind's port F, the second's port D) and
// port E (to a drive board).
uint8_t model1ioLamps(void);
uint8_t model1ioDrive(void);

// Called with each byte the board writes to port E (a drive board's command) and when, in the units
// model1ioTime counts; none (NULL) after power-on until the main board sets it.
extern void (*model1ioDriveWrite)(uint8_t data, uint64_t at);

// The board's state, for save states: its size and a copy in or out.
// The EEPROM's cells, for keeping with the power off: 128 bytes, each cell low byte first (as a set's
// default is), out and in.
enum { M1IO_EEPROM_BYTES = 128 };
void model1ioEepromSave(uint8_t* data);
void model1ioEepromLoad(const uint8_t* data);

size_t model1ioStateSize(void);
void model1ioStateSave(void* data);
void model1ioStateLoad(const void* data);

// A trace of the Z80, one line per instruction ("Z", then PC, AF, BC, DE, HL, IX, IY, SP and its clocks
// since power-on), as tools/mametrace.lua has MAME write them; NULL for none.
void model1ioTrace(FILE* file);

extern uint64_t model1ioInstructions;

#endif
