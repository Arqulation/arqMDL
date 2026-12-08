/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Follows MAME 0.289's multipcm.cpp and gew.cpp (BSD-3-Clause; copyright Miguel Angel Horna), with the
 * voice registers 7-10 as MAME has them after 0.289; see LICENSES/BSD-3-Clause-MAME.txt. */

// Sega's MultiPCM (315-5560, Yamaha's YMW-258-F "GEW8"): 28 voices playing 8- and 12-bit samples from
// its own ROM, with an envelope, a level, a pan and two LFOs each. It makes a sample every 224 of its
// clocks (MULTIPCM_DIVIDER). As MAME has it: its rates, envelopes and LFOs are worked out in floating
// point from figures measured off the chip, not from the chip's own counters.

#ifndef ARQ_MDL_MULTIPCM_H
#define ARQ_MDL_MULTIPCM_H

#include <stdbool.h>
#include <stdint.h>

enum { MULTIPCM_VOICES = 28, MULTIPCM_DIVIDER = 224 };

struct MultiPcmLfo {
	uint16_t phase;
	uint32_t phaseStep;
	uint8_t scale;  // which of the tables of its depth it reads (MAME's table pointers)
};

struct MultiPcmSlot {
	uint8_t regs[11];
	bool playing;
	struct {
		uint32_t start, loop, end;
		uint8_t attackReg, decay1Reg, decay2Reg, decayLevel, releaseReg, keyRateScale;
		uint8_t lfoVibratoReg, lfoAmplitudeReg, format;
	} sample;
	uint32_t offset;
	uint8_t octave;
	uint16_t pitch;
	uint32_t step;
	bool reverse;
	uint32_t pan, totalLevel, destTotalLevel;
	int32_t totalLevelStep, prevSample;
	struct {
		int32_t volume;
		uint8_t state;
		bool reverb;
		int32_t attackRate, decay1Rate, decay2Rate, releaseRate, decayLevel;
	} envelope;
	uint8_t lfoFrequency, vibrato, tremolo;
	struct MultiPcmLfo pitchLfo, amplitudeLfo;
};

// A chip's state: no pointers, so that a save state is a copy of it.
struct MultiPcm {
	struct MultiPcmSlot slots[MULTIPCM_VOICES];
	uint32_t curSlot;  // MULTIPCM_VOICES or above: none (MAME indexes outside its slots there)
	uint32_t address;
};

// What it reads: its 22-bit address space, a megabyte of ROM at 0 and a megabyte from its bank at
// 0x100000, as the board maps them; the rest reads 0.
struct MultiPcmRom {
	const uint8_t* low;
	uint32_t lowSize;
	const uint8_t* high;
	uint32_t highSize;
};

// Works out its tables for a chip clocked at clock (once), and powers a chip on and resets it.
void multiPcmInit(uint32_t clock);
void multiPcmPower(struct MultiPcm* m);
void multiPcmReset(struct MultiPcm* m);

// Its registers: offset 0 is the data, 1 the voice and 2 the register written next.
void multiPcmWrite(struct MultiPcm* m, const struct MultiPcmRom* rom, int offset, uint8_t data);

// Its next sample, left and right, as MAME's stream has it (each clamped to -32768 to 32768).
void multiPcmSample(struct MultiPcm* m, const struct MultiPcmRom* rom, int32_t out[2]);

#endif
