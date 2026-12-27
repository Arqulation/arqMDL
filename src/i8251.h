/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Follows MAME 0.289's i8251.cpp and emu/diserial.cpp (BSD-3-Clause; copyright smf, Robbbert, Carl and
 * Miodrag Milanovic); see LICENSES/BSD-3-Clause-MAME.txt. */

// Intel's 8251 serial chip and the parts made like it (NEC's uPD71051 on Model 1's main board, Toshiba's
// T82C51 on its sound board, and the digital sound board's, which listens in), as MAME has it: the two
// ends of the serial link between the boards, and the third on the sound board's TxD. It is
// clocked by its TxC and RxC lines, one edge at a time, and it drives its TxD, RxRDY and TxRDY lines
// through the board's I8251Lines.

#ifndef ARQ_MDL_I8251_H
#define ARQ_MDL_I8251_H

#include <stdbool.h>
#include <stdint.h>

enum {
	I8251_STATUS_TX_READY = 0x01,
	I8251_STATUS_RX_READY = 0x02,
	I8251_STATUS_TX_EMPTY = 0x04,
	I8251_STATUS_PARITY_ERROR = 0x08,
	I8251_STATUS_OVERRUN_ERROR = 0x10,
	I8251_STATUS_FRAMING_ERROR = 0x20,
};

// A chip's state: no pointers, so that a save state is a copy of it.
struct I8251 {
	// The frame and the shift registers (MAME's device_serial_interface).
	uint8_t dfStartBits, dfWordLength, dfParity, dfStopBits, dfMinRxStopBits;
	bool seenReady;  // the status last read had room to send, and nothing has been written since
	uint16_t rcvRegister;
	uint8_t rcvFlags, rcvBitsReceived, rcvBitCount, rcvByte;
	bool rcvFramingError, rcvParityError;
	uint16_t traRegister;
	uint8_t traFlags, traBitsSent, traBitCount;

	// The chip.
	uint8_t next;  // what a write to the control register is: a mode, a sync byte or a command
	uint8_t syncByteCount, sync1;
	uint16_t sync2;
	uint8_t status, command, mode;
	bool delayedTxEnable;
	uint8_t cts, dsr, rxd, rxc, txc;  // its input lines
	int32_t rxcCount, txcCount, baudFactor;
	uint8_t rxData, txData, sync8;
	uint16_t sync16;
	uint8_t txSyncShift;
	bool syndetPin, huntOn, extSynSet;
	uint8_t rxdBits, dataBits;

	uint8_t unit;  // which of the board's chips it is: its lines are i8251Lines[unit]
};

// Where a chip's output lines go. Each is called whenever the chip drives it, changed or not (as MAME's
// devcb lines are): what is listening may act on the call itself.
struct I8251Lines {
	void (*txd)(int state);
	void (*rxrdy)(int state);
	void (*txrdy)(int state);
};
enum { I8251_UNITS = 4 };
extern struct I8251Lines i8251Lines[I8251_UNITS];

// Power-on (MAME's device_start) and the reset line (device_reset).
void i8251Power(struct I8251* u, int unit);
void i8251Reset(struct I8251* u);

// The bus: offset 0 is the data register, 1 the status and control registers.
uint8_t i8251Read(struct I8251* u, int offset);
void i8251Write(struct I8251* u, int offset, uint8_t data);

// Whether a write to the control register now is a command.
bool i8251TakesCommand(const struct I8251* u);
// Everything of from's receiver taken into u: for a chip whose two halves were clocked apart, in two copies.
void i8251TakeReceiver(struct I8251* u, const struct I8251* from);

// The input lines.
void i8251WriteRxd(struct I8251* u, int state);
void i8251WriteCts(struct I8251* u, int state);
void i8251WriteDsr(struct I8251* u, int state);
void i8251WriteRxc(struct I8251* u, int state);
void i8251WriteTxc(struct I8251* u, int state);

// The clock lines, with their commonest edges handled here and the rest by i8251WriteRxc and
// i8251WriteTxc (the same in all). The link's clocks change a million times a second, and most edges
// change nothing but the line's level: RxC falling, or rising while the receiver isn't enabled, or waits
// on an idle line with its register all ones (I8251_RX_BUSY is a character under way); TxC rising, or
// falling short of a bit's last clock.
enum { I8251_RX_BUSY = 0x06 };

static inline void i8251Rxc(struct I8251* u, int state) {
	state = state ? 1 : 0;
	if (!state || u->rxc ||
		(!u->syncByteCount &&
			(!(u->command & 4) || (!(u->rcvFlags & I8251_RX_BUSY) && u->rxd && u->rcvRegister == 0xffff)))) {
		u->rxc = (uint8_t) state;
		return;
	}
	i8251WriteRxc(u, state);
}

static inline void i8251Txc(struct I8251* u, int state) {
	state = state ? 1 : 0;
	if (u->txc == state) {
		return;
	}
	if (state || u->txcCount + 1 != u->baudFactor) {
		u->txc = (uint8_t) state;
		if (!state) {
			u->txcCount++;
		}
		return;
	}
	i8251WriteTxc(u, state);
}

// The RxRDY and TxRDY outputs.
bool i8251RxReady(const struct I8251* u);
bool i8251TxReady(const struct I8251* u);

#endif
