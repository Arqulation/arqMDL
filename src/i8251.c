/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Follows MAME 0.289's i8251.cpp and emu/diserial.cpp (BSD-3-Clause; copyright smf, Robbbert, Carl and
 * Miodrag Milanovic); see LICENSES/BSD-3-Clause-MAME.txt. */

#include "i8251.h"

#include "inline.h"

struct I8251Lines i8251Lines[I8251_UNITS];

enum { NEXT_COMMAND, NEXT_MODE, NEXT_SYNC1, NEXT_SYNC2 };
enum { PARITY_NONE, PARITY_ODD, PARITY_EVEN, PARITY_MARK, PARITY_SPACE };
enum { STOP_BITS_0, STOP_BITS_1, STOP_BITS_1_5, STOP_BITS_2 };
enum { RECEIVE_WAITING_FOR_START_BIT = 0x01, RECEIVE_SYNCHRONISED = 0x02, RECEIVE_FULL = 0x04 };
_Static_assert(I8251_RX_BUSY == (RECEIVE_SYNCHRONISED | RECEIVE_FULL), "i8251.h's I8251_RX_BUSY");
enum { TRANSMIT_EMPTY = 0x01 };

static void txdLine(struct I8251* u, int state) {
	if (i8251Lines[u->unit].txd) {
		i8251Lines[u->unit].txd(state);
	}
}

static int parityOf(unsigned v) {
	return __builtin_popcount(v) & 1;
}

// ---- The frame and the shift registers (diserial)

static void receiveRegisterReset(struct I8251* u) {
	u->rcvBitsReceived = 0;
	u->rcvFlags &= (uint8_t) ~RECEIVE_FULL;
	if (!u->dfStartBits) {
		u->rcvFlags |= RECEIVE_SYNCHRONISED;
		u->rcvFlags &= (uint8_t) ~RECEIVE_WAITING_FOR_START_BIT;
	} else {
		u->rcvFlags &= (uint8_t) ~RECEIVE_SYNCHRONISED;
		u->rcvFlags |= RECEIVE_WAITING_FOR_START_BIT;
	}
}

static void setDataFrame(struct I8251* u, int startBits, int dataBits, int parity, int stopBits) {
	bool changed = startBits != u->dfStartBits || dataBits != u->dfWordLength || parity != u->dfParity;
	uint8_t const oldStop = u->dfStopBits, oldMinRxStop = u->dfMinRxStopBits;
	u->dfWordLength = (uint8_t) dataBits;
	switch (stopBits) {
	case STOP_BITS_1:
		u->dfStopBits = 1;
		u->dfMinRxStopBits = 1;
		break;
	case STOP_BITS_1_5:  // sent as 2 (MAME: "TODO: support 1.5 stop bits")
	case STOP_BITS_2:
		u->dfStopBits = 2;
		u->dfMinRxStopBits = 1;
		break;
	default:
		u->dfStopBits = 0;
		u->dfMinRxStopBits = 0;
		break;
	}
	changed = changed || u->dfStopBits != oldStop || u->dfMinRxStopBits != oldMinRxStop;
	if (!changed) {
		return;
	}
	u->dfParity = (uint8_t) parity;
	u->dfStartBits = (uint8_t) startBits;
	// At least one stop bit is needed to receive, asynchronously.
	u->rcvBitCount = (uint8_t) (u->dfWordLength + u->dfMinRxStopBits + (u->dfParity != PARITY_NONE));
	receiveRegisterReset(u);
}

static void receiveRegisterUpdateBit(struct I8251* u, int bit) {
	int const previous = (u->rcvRegister >> 15) & 1;
	u->rcvRegister = (uint16_t) ((u->rcvRegister >> 1 & 0x7fff) | bit << 15);
	if (u->rcvFlags & RECEIVE_WAITING_FOR_START_BIT) {
		if ((previous ^ bit) & 1 && !bit) {
			// A start bit.
			u->rcvFlags &= (uint8_t) ~RECEIVE_WAITING_FOR_START_BIT;
			u->rcvFlags |= RECEIVE_SYNCHRONISED;
			u->rcvBitsReceived = 0;
			u->rcvFramingError = false;
			u->rcvParityError = false;
		}
	} else if (u->rcvFlags & RECEIVE_SYNCHRONISED) {
		u->rcvBitsReceived++;
		if (!bit && u->rcvBitsReceived > u->rcvBitCount - u->dfMinRxStopBits) {
			u->rcvFramingError = true;
		}
		if (u->rcvBitsReceived == u->rcvBitCount) {
			u->rcvBitsReceived = 0;
			u->rcvFlags &= (uint8_t) ~RECEIVE_SYNCHRONISED;
			u->rcvFlags |= RECEIVE_WAITING_FOR_START_BIT | RECEIVE_FULL;
		}
	}
}

static void receiveRegisterExtract(struct I8251* u) {
	receiveRegisterReset(u);
	// The bit count is 1 to 16 once a frame is set; before that MAME asserts.
	int const count = u->rcvBitCount ? u->rcvBitCount : 16;
	uint8_t const data = (uint8_t) ((u->rcvRegister >> (16 - count)) & ~(0xffu << u->dfWordLength));
	u->rcvByte = data;
	if (u->dfParity == PARITY_NONE) {
		return;
	}
	int const received = (u->rcvRegister >> (16 - count + u->dfWordLength)) & 1;
	switch (u->dfParity) {
	case PARITY_ODD:
		u->rcvParityError = u->rcvParityError || received == parityOf(data);
		break;
	case PARITY_EVEN:
		u->rcvParityError = u->rcvParityError || received != parityOf(data);
		break;
	case PARITY_MARK:
		u->rcvParityError = u->rcvParityError || !received;
		break;
	case PARITY_SPACE:
		u->rcvParityError = u->rcvParityError || received;
		break;
	}
}

static void transmitRegisterAddBit(struct I8251* u, int bit) {
	u->traRegister = (uint16_t) (u->traRegister << 1 | (bit & 1));
	u->traBitCount++;
}

static void transmitRegisterSetup(struct I8251* u, uint8_t byte) {
	u->traBitsSent = 0;
	u->traBitCount = 0;
	u->traFlags &= (uint8_t) ~TRANSMIT_EMPTY;
	for (int i = 0; i < u->dfStartBits; i++) {
		transmitRegisterAddBit(u, 0);
	}
	uint8_t data = byte;
	for (int i = 0; i < u->dfWordLength; i++) {
		transmitRegisterAddBit(u, data & 1);
		data >>= 1;
	}
	if (u->dfParity != PARITY_NONE) {
		int parity = 0;
		switch (u->dfParity) {
		case PARITY_ODD:
			parity = parityOf(byte) ^ 1;
			break;
		case PARITY_EVEN:
			parity = parityOf(byte);
			break;
		case PARITY_MARK:
			parity = 1;
			break;
		}
		transmitRegisterAddBit(u, parity);
	}
	for (int i = 0; i < u->dfStopBits; i++) {
		transmitRegisterAddBit(u, 1);
	}
}

static int transmitRegisterGetDataBit(struct I8251* u) {
	// MAME shifts by the bit's place in a 16-bit register; a frame longer than that (two sync bytes'
	// worth) isn't made by the modes here.
	int const at = u->traBitCount - 1 - u->traBitsSent;
	int const bit = at >= 0 && at < 16 ? (u->traRegister >> at) & 1 : 0;
	u->traBitsSent++;
	if (u->traBitsSent == u->traBitCount) {
		u->traFlags |= TRANSMIT_EMPTY;
	}
	return bit;
}

// ---- The chip

bool i8251TxReady(const struct I8251* u) {
	return (u->command & 1) && !u->cts && (u->status & I8251_STATUS_TX_READY);
}

bool i8251RxReady(const struct I8251* u) {
	return (u->command & 4) && (u->status & I8251_STATUS_RX_READY);
}

static bool txEnabled(const struct I8251* u) {
	return (u->command & 1) && !u->cts;
}

static void updateRxReady(struct I8251* u) {
	if (i8251Lines[u->unit].rxrdy) {
		i8251Lines[u->unit].rxrdy(i8251RxReady(u));
	}
}

static void updateTxReady(struct I8251* u) {
	if (i8251Lines[u->unit].txrdy) {
		i8251Lines[u->unit].txrdy(i8251TxReady(u));
	}
}

static void updateSyndet(struct I8251* u, bool voltage) {
	if (voltage) {
		u->status |= 0x40;
	} else {
		u->status &= (uint8_t) ~0x40;
	}
}

static void updateTxEmpty(struct I8251* u) {
	if (u->status & I8251_STATUS_TX_EMPTY) {
		if (u->syncByteCount && txEnabled(u)) {
			if (u->syncByteCount == 2) {
				transmitRegisterSetup(u, (uint8_t) (u->sync16 >> u->txSyncShift));
				u->txSyncShift ^= 8;  // the high byte (the first sync byte), then the low
			} else {
				transmitRegisterSetup(u, u->sync8);
			}
			u->status &= (uint8_t) ~I8251_STATUS_TX_EMPTY;
		} else {
			txdLine(u, !(u->command & 8));
		}
	}
}

static void startTx(struct I8251* u) {
	transmitRegisterSetup(u, u->txData);
	u->status &= (uint8_t) ~I8251_STATUS_TX_EMPTY;
	u->status |= I8251_STATUS_TX_READY;
}

static void checkForTxStart(struct I8251* u) {
	if (txEnabled(u) && (u->status & (I8251_STATUS_TX_EMPTY | I8251_STATUS_TX_READY)) == I8251_STATUS_TX_EMPTY) {
		startTx(u);
	}
}

static void receiveCharacter(struct I8251* u, uint8_t ch) {
	u->rxData = ch;
	if (u->status & I8251_STATUS_RX_READY) {
		u->status |= I8251_STATUS_OVERRUN_ERROR;  // the last one wasn't read
	}
	u->status |= I8251_STATUS_RX_READY;
	updateRxReady(u);
}

void i8251Power(struct I8251* u, int unit) {
	*u = (struct I8251) {0};
	u->unit = (uint8_t) unit;
	u->rcvRegister = 0x8000;
	u->traFlags = TRANSMIT_EMPTY;
	u->cts = u->dsr = u->rxd = 1;
}

void i8251Reset(struct I8251* u) {
	txdLine(u, 1);  // the data sheet's state at reset
	u->traFlags |= TRANSMIT_EMPTY;
	receiveRegisterReset(u);
	u->next = NEXT_MODE;
	u->status = I8251_STATUS_TX_EMPTY | I8251_STATUS_TX_READY;
	u->mode = 0;
	u->command = 0;
	u->rxData = 0;
	u->txData = 0;
	u->rxcCount = u->txcCount = 0;
	u->baudFactor = 1;
	updateTxEmpty(u);
	updateRxReady(u);
	updateTxReady(u);
}

static void receiveClock(struct I8251* u) {
	if (!(u->command & 4)) {
		return;
	}
	bool const sync = u->rcvFlags & RECEIVE_SYNCHRONISED;
	if (sync && --u->rxcCount) {
		return;
	}
	receiveRegisterUpdateBit(u, u->rxd);
	if (u->rcvFlags & RECEIVE_SYNCHRONISED) {
		// The first data bit is sampled a bit and a half after the start bit's edge, the rest a bit apart.
		u->rxcCount = sync ? u->baudFactor : 3 * u->baudFactor / 2;
	}
	if (u->rcvFlags & RECEIVE_FULL) {
		receiveRegisterExtract(u);
		if (u->rcvParityError) {
			u->status |= I8251_STATUS_PARITY_ERROR;
		}
		if (u->rcvFramingError) {
			u->status |= I8251_STATUS_FRAMING_ERROR;
		}
		receiveCharacter(u, u->rcvByte);
	}
}

// The synchronous modes' receivers: one sync byte (sync1Rxc) or two.
static void syncRxc(struct I8251* u, bool two) {
	if (!(u->command & 4) || (u->syndetPin && !u->extSynSet)) {
		return;
	}
	int const needParity = (u->mode >> 4) & 1;
	if (needParity && u->rxdBits == u->dataBits) {
		if (((__builtin_popcount(u->sync1) + u->rxd + ((u->mode >> 5) & 1)) & 1) == 0) {
			u->status |= I8251_STATUS_PARITY_ERROR;
		}
	} else {
		u->sync1 = (uint8_t) ((u->sync1 >> 1) | u->rxd << (u->dataBits - 1));
		if (two) {
			u->sync2 = (uint16_t) ((u->sync2 >> 1) | u->rxd << (u->dataBits * 2 - 1));
		}
	}
	bool wasHunting = false;
	if (u->huntOn) {
		if (two ? u->sync2 != u->sync16 : u->sync1 != u->sync8) {
			return;
		}
		if (needParity && u->rxdBits < u->dataBits) {
			u->rxdBits = u->dataBits;
			return;
		}
		u->rxdBits = u->dataBits;
		u->huntOn = false;
		wasHunting = true;
	}
	u->rxdBits++;
	if (u->rxdBits < u->dataBits + needParity) {
		return;
	}
	if (!wasHunting) {
		receiveCharacter(u, u->sync1);
	}
	if (two ? u->sync2 == u->sync16 : u->sync1 == u->sync8) {
		updateSyndet(u, true);
	}
	u->rxdBits = 0;
	u->sync1 = 0;
	u->sync2 = 0;
}

static void transmitClock(struct I8251* u) {
	if (++u->txcCount != u->baudFactor) {
		return;
	}
	u->txcCount = 0;
	if (u->traFlags & TRANSMIT_EMPTY) {
		if (!(u->status & I8251_STATUS_TX_READY) && (txEnabled(u) || u->delayedTxEnable)) {
			startTx(u);
		} else {
			u->status |= I8251_STATUS_TX_EMPTY;
		}
		updateTxReady(u);
		updateTxEmpty(u);
	}
	if (!(u->traFlags & TRANSMIT_EMPTY)) {
		txdLine(u, transmitRegisterGetDataBit(u));
	}
}

static void commandWrite(struct I8251* u, uint8_t data) {
	u->command = data;
	if (data & 0x10) {
		u->status &= (uint8_t) ~(I8251_STATUS_PARITY_ERROR | I8251_STATUS_OVERRUN_ERROR | I8251_STATUS_FRAMING_ERROR);
	}
	if (data & 0x40) {
		u->next = NEXT_MODE;
	}
	u->huntOn = false;
	updateSyndet(u, false);
	if (u->syncByteCount) {
		u->huntOn = (data >> 7) & 1;
	}
	if (u->huntOn) {
		u->extSynSet = false;
	}
	if (data & 8) {
		txdLine(u, 0);  // a break
	}
	checkForTxStart(u);
	updateRxReady(u);
	updateTxReady(u);
	updateTxEmpty(u);
}

static void modeWrite(struct I8251* u, uint8_t data) {
	u->mode = data;
	u->dataBits = (uint8_t) (((data >> 2) & 3) + 5);
	int const parity = (data & 0x30) == 0x10 ? PARITY_ODD : (data & 0x30) == 0x30 ? PARITY_EVEN : PARITY_NONE;
	u->baudFactor = 1;
	u->next = NEXT_COMMAND;
	u->syncByteCount = 0;
	u->syndetPin = false;
	if (data & 3) {
		// Asynchronous: bits 6-7 the stop bits, 0-1 the baud rate factor.
		int const stopBits = (data & 0xc0) == 0x40 ? STOP_BITS_1 : (data & 0xc0) == 0x80 ? STOP_BITS_1_5
			: (data & 0xc0) == 0xc0 ? STOP_BITS_2 : STOP_BITS_0;
		setDataFrame(u, 1, u->dataBits, parity, stopBits);
		u->baudFactor = (data & 3) == 2 ? 16 : (data & 3) == 3 ? 64 : 1;
	} else {
		// Synchronous: one or two sync bytes to follow.
		u->next = (data & 0x80) ? NEXT_SYNC2 : NEXT_SYNC1;
		u->syncByteCount = (data & 0x80) ? 1 : 2;
		setDataFrame(u, 0, u->dataBits, parity, STOP_BITS_0);
		u->syndetPin = (data >> 6) & 1;
		u->sync8 = 0;
		u->sync16 = 0;
		u->txSyncShift = 8;
		u->rxdBits = 0;
		u->sync1 = 0;
	}
	receiveRegisterReset(u);
	u->txcCount = 0;
}

uint8_t i8251Read(struct I8251* u, int offset) {
	if (offset) {
		uint8_t const status = (uint8_t) (u->dsr << 7 | u->status);
		u->seenReady = (status & I8251_STATUS_TX_READY) != 0;
		updateSyndet(u, false);
		return status;
	}
	u->status &= (uint8_t) ~I8251_STATUS_RX_READY;
	updateRxReady(u);
	return u->rxData;
}

void i8251Write(struct I8251* u, int offset, uint8_t data) {
	u->seenReady = false;
	if (!offset) {
		u->txData = data;
		u->status &= (uint8_t) ~I8251_STATUS_TX_READY;
		updateTxReady(u);
		u->delayedTxEnable = txEnabled(u);
		checkForTxStart(u);
		updateTxReady(u);
		updateTxEmpty(u);
		return;
	}
	switch (u->next) {
	case NEXT_SYNC1:
		u->sync16 = (uint16_t) (data << 8);
		u->next = NEXT_SYNC2;
		break;
	case NEXT_SYNC2:
		if (u->syncByteCount == 2) {
			u->sync16 |= data;
		} else {
			u->sync8 = data;
		}
		u->next = NEXT_COMMAND;
		break;
	case NEXT_MODE:
		modeWrite(u, data);
		break;
	default:
		commandWrite(u, data);
		break;
	}
}

bool i8251TakesCommand(const struct I8251* u) {
	return u->next == NEXT_COMMAND;
}

void i8251TakeReceiver(struct I8251* u, const struct I8251* from) {
	uint8_t const RECEIVED = I8251_STATUS_RX_READY | I8251_STATUS_PARITY_ERROR | I8251_STATUS_OVERRUN_ERROR |
		I8251_STATUS_FRAMING_ERROR | 0x40;
	u->rcvRegister = from->rcvRegister;
	u->rcvFlags = from->rcvFlags;
	u->rcvBitsReceived = from->rcvBitsReceived;
	u->rcvByte = from->rcvByte;
	u->rcvFramingError = from->rcvFramingError;
	u->rcvParityError = from->rcvParityError;
	u->sync1 = from->sync1;
	u->sync2 = from->sync2;
	u->status = (uint8_t) ((u->status & ~RECEIVED) | (from->status & RECEIVED));
	u->rxd = from->rxd;
	u->rxc = from->rxc;
	u->rxcCount = from->rxcCount;
	u->rxData = from->rxData;
	u->huntOn = from->huntOn;
	u->rxdBits = from->rxdBits;
}

void i8251WriteRxd(struct I8251* u, int state) {
	u->rxd = state ? 1 : 0;
}

void i8251WriteCts(struct I8251* u, int state) {
	u->cts = state ? 1 : 0;
	checkForTxStart(u);
	updateTxReady(u);
	updateTxEmpty(u);
}

void i8251WriteDsr(struct I8251* u, int state) {
	u->dsr = !state;
}

// (Out of line, as i8251Txc and i8251Rxc call these only when an edge has work to do.)
OUT_OF_LINE void i8251WriteRxc(struct I8251* u, int state) {
	state = state ? 1 : 0;
	if (!u->rxc && state) {
		if (u->syncByteCount) {
			syncRxc(u, u->syncByteCount == 2);
		} else {
			receiveClock(u);
		}
	}
	u->rxc = (uint8_t) state;
}

OUT_OF_LINE void i8251WriteTxc(struct I8251* u, int state) {
	state = state ? 1 : 0;
	if (u->txc != state) {
		u->txc = (uint8_t) state;
		if (!state) {
			transmitClock(u);
		}
	}
}
