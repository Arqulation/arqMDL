/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
// Sega's 315-5881, the decryption (and decompression) chip on some Model 2 and Model 3 boards: a stream
// cipher in counter mode over a 16-bit block cipher, keyed per set, reading its words from the board's
// RAM. MAME 0.289's 315-5881_crypt.cpp, for Model 2's little-endian bus (its iomap_le).
#ifndef ARQ_MDL_CRYPT5881_H
#define ARQ_MDL_CRYPT5881_H
#include <stdbool.h>
#include <stdint.h>

enum { CRYPT5881_BUFFER = 2, CRYPT5881_LINE = 512 };

// The word at a 16-bit address in what it reads, high byte first.
typedef uint16_t (*Crypt5881Read)(uint32_t address);

// No pointers, so that a save state is a copy of it.
struct Crypt5881 {
	uint32_t address;
	uint16_t subkey, decHist, buffer2a;
	uint32_t decHeader;
	bool ready, firstRead;
	uint8_t buffer[CRYPT5881_BUFFER];
	uint8_t line[2][CRYPT5881_LINE];
	uint8_t lineCur;  // the line being read; the other is the one before
	uint8_t buffer2[2];
	int32_t bufferPos, linePos, lineSize, bufferBit, bufferBit2;
	int32_t blockPos, blockNumLines, blockSize, doneCompression;
};

void crypt5881Reset(struct Crypt5881* c);
// Its registers, by their offsets: a write to 0x8 (the address's low half), 0xa (its high half) or
// 0xc (the subkey); a read of 0x0 (its status) or 0xe (the next word, decrypted).
void crypt5881Write(struct Crypt5881* c, int offset, uint16_t data);
uint16_t crypt5881Read(struct Crypt5881* c, int offset, uint32_t key, Crypt5881Read read);
#endif
