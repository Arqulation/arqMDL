/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Follows MAME 0.289's multipcm.cpp and gew.cpp (BSD-3-Clause; copyright Miguel Angel Horna); see
 * LICENSES/BSD-3-Clause-MAME.txt. The figures in the tables are MAME's. */

#include "multipcm.h"

#include <math.h>
#include <string.h>

enum { TL_SHIFT = 12, EG_SHIFT = 16, LFO_SHIFT = 8 };
enum { ATTACK, DECAY1, DECAY2, RELEASE };

// The envelope's times at each rate, in milliseconds at 44100 Hz (scaled to the chip's rate below).
static const double baseTimes[64] = {
	0, 0, 0, 0,
	6222.95, 4978.37, 4148.66, 3556.01,
	3111.47, 2489.21, 2074.33, 1778.00,
	1555.74, 1244.63, 1037.19, 889.02,
	777.87, 622.31, 518.59, 444.54,
	388.93, 311.16, 259.32, 222.27,
	194.47, 155.60, 129.66, 111.16,
	97.23, 77.82, 64.85, 55.60,
	48.62, 38.91, 32.43, 27.80,
	24.31, 19.46, 16.24, 13.92,
	12.15, 9.75, 8.12, 6.98,
	6.08, 4.90, 4.08, 3.49,
	3.04, 2.49, 2.13, 1.90,
	1.72, 1.41, 1.18, 1.04,
	0.91, 0.73, 0.59, 0.50,
	0.45, 0.45, 0.45, 0.45,
};
static const float lfoFrequencies[8] = {0.168f, 2.019f, 3.196f, 4.206f, 5.215f, 5.888f, 6.224f, 7.066f};  // Hz
static const float phaseScaleLimits[8] = {0.0f, 3.378f, 5.065f, 6.750f, 10.114f, 20.170f, 40.180f, 79.307f};  // cents
static const float amplitudeScaleLimits[8] = {0.0f, 0.4f, 0.8f, 1.5f, 3.0f, 6.0f, 12.0f, 24.0f};  // dB

// The voice registers' numbering skips every eighth.
static const int32_t valueToChannel[32] = {
	0, 1, 2, 3, 4, 5, 6, -1,
	7, 8, 9, 10, 11, 12, 13, -1,
	14, 15, 16, 17, 18, 19, 20, -1,
	21, 22, 23, 24, 25, 26, 27, -1,
};

// The tables, the same for every chip at the clock given.
static float rate;
static uint32_t attackSteps[0x40], decayReleaseSteps[0x40], freqSteps[0x400];
static int32_t leftPan[0x800], rightPan[0x800], linearToExp[0x400], totalLevelSteps[2];
static int32_t pitchTable[256], amplitudeTable[256], pitchScales[8][256], amplitudeScales[8][256];

static uint32_t toFixed(uint32_t bits, float value) {
	return (uint32_t) ((float) (1 << bits) * value);
}

void multiPcmInit(uint32_t clock) {
	rate = (float) clock / (float) MULTIPCM_DIVIDER;
	for (int32_t level = 0; level < 0x80; ++level) {
		float const volDb = (float) level * (-24.0f) / 64.0f;
		float const totalLevel = powf(10.0f, volDb / 20.0f) / 4.0f;
		for (int32_t pan = 0; pan < 0x10; ++pan) {
			float panLeft, panRight;
			if (pan == 0x8) {
				panLeft = 0.0f;
				panRight = 0.0f;
			} else if (pan == 0x0) {
				panLeft = 1.0f;
				panRight = 1.0f;
			} else if (pan & 0x8) {
				panLeft = 1.0f;
				int32_t const inverted = 0x10 - pan;
				float const panDb = (float) inverted * (-12.0f) / 4.0f;
				panRight = (float) pow(10.0f, panDb / 20.0f);  // MAME's pow here, not powf
				if ((inverted & 7) == 7) {
					panRight = 0.0f;
				}
			} else {
				panRight = 1.0f;
				float const panDb = (float) pan * (-12.0f) / 4.0f;
				panLeft = (float) pow(10.0f, panDb / 20.0f);
				if ((pan & 7) == 7) {
					panLeft = 0.0f;
				}
			}
			leftPan[pan << 7 | level] = (int32_t) toFixed(TL_SHIFT, panLeft * totalLevel);
			rightPan[pan << 7 | level] = (int32_t) toFixed(TL_SHIFT, panRight * totalLevel);
		}
	}
	for (int32_t i = 0; i < 0x400; ++i) {
		float const fcent = rate * (1024.0f + (float) i) / 1024.0f;
		freqSteps[i] = toFixed(TL_SHIFT, fcent);
	}
	double const attackDecayRatio = 14.32833;
	for (int32_t i = 4; i < 0x40; ++i) {
		attackSteps[i] = (uint32_t) ((float) (0x400 << EG_SHIFT) / (float) (baseTimes[i] * 44100.0 / 1000.0));
		decayReleaseSteps[i] =
			(uint32_t) ((float) (0x400 << EG_SHIFT) / (float) (baseTimes[i] * attackDecayRatio * 44100.0 / 1000.0));
	}
	attackSteps[0] = attackSteps[1] = attackSteps[2] = attackSteps[3] = 0;
	attackSteps[0x3f] = 0x400 << EG_SHIFT;
	decayReleaseSteps[0] = decayReleaseSteps[1] = decayReleaseSteps[2] = decayReleaseSteps[3] = 0;
	totalLevelSteps[0] = (int32_t) (-(float) (0x80 << TL_SHIFT) / (78.2f * 44100.0f / 1000.0f));    // lower
	totalLevelSteps[1] = (int32_t) ((float) (0x80 << TL_SHIFT) / (78.2f * 2 * 44100.0f / 1000.0f));  // raise
	for (int32_t i = 0; i < 0x400; ++i) {
		float const db = -(96.0f - (96.0f * (float) i / (float) 0x400));
		linearToExp[i] = (int32_t) toFixed(TL_SHIFT, powf(10.0f, db / 20.0f));
	}
	// The LFOs: a triangle for the pitch, a ramp for the amplitude, scaled to each depth.
	for (int32_t i = 0; i < 256; ++i) {
		pitchTable[i] = i < 64 ? i * 2 + 128 : i < 128 ? 383 - i * 2 : i < 192 ? 384 - i * 2 : i * 2 - 383;
		amplitudeTable[i] = i < 128 ? 255 - i * 2 : i * 2 - 256;
	}
	for (int32_t table = 0; table < 8; ++table) {
		float limit = phaseScaleLimits[table];
		for (int32_t i = -128; i < 128; ++i) {
			float const value = (limit * (float) i) / 128.0f;
			pitchScales[table][i + 128] = (int32_t) toFixed(LFO_SHIFT, powf(2.0f, value / 1200.0f));
		}
		limit = -amplitudeScaleLimits[table];
		for (int32_t i = 0; i < 256; ++i) {
			float const value = (limit * (float) i) / 256.0f;
			amplitudeScales[table][i] = (int32_t) toFixed(LFO_SHIFT, powf(10.0f, value / 20.0f));
		}
	}
}

void multiPcmPower(struct MultiPcm* m) {
	memset(m, 0, sizeof(*m));
}

void multiPcmReset(struct MultiPcm* m) {
	for (int i = 0; i < MULTIPCM_VOICES; ++i) {
		m->slots[i].playing = false;
	}
}

static uint8_t readByte(const struct MultiPcmRom* rom, uint32_t address) {
	address &= 0x3fffff;
	if (address < 0x100000) {
		return address < rom->lowSize ? rom->low[address] : 0;
	}
	address -= 0x100000;
	return address < 0x100000 && address < rom->highSize ? rom->high[address] : 0;
}

// ---- The envelope

static uint32_t getRate(const uint32_t* steps, int32_t r, uint32_t value) {
	if (!value) {
		return steps[0];
	}
	if (value == 0xf) {
		return steps[0x3f];
	}
	int32_t const at = 4 * (int32_t) value + r;
	return steps[at < 0 ? 0 : at > 0x3f ? 0x3f : at];
}

static void envelopeCalc(struct MultiPcmSlot* s) {
	int32_t octave = s->octave;
	if (octave & 8) {
		octave -= 16;
	}
	int32_t const r = s->sample.keyRateScale != 0xf ? (octave + s->sample.keyRateScale) * 2 + ((s->pitch >> 9) & 1) : 0;
	s->envelope.attackRate = (int32_t) getRate(attackSteps, r, s->sample.attackReg);
	s->envelope.decay1Rate = (int32_t) getRate(decayReleaseSteps, r, s->sample.decay1Reg);
	s->envelope.decay2Rate = (int32_t) getRate(decayReleaseSteps, r, s->sample.decay2Reg);
	s->envelope.releaseRate = (int32_t) getRate(decayReleaseSteps, r, s->sample.releaseReg);
	s->envelope.decayLevel = 0xf - s->sample.decayLevel;
	s->envelope.reverb = false;
}

static int32_t envelopeUpdate(struct MultiPcmSlot* s) {
	switch (s->envelope.state) {
	case ATTACK:
		// A fixed share of what is left closed each sample, not a straight line in decibels: the YMF278B
		// manual's attack times are 67 steps (0-100%) of att -= (att >> 4) + 1 from 0x2a0, and this stays
		// within 3% of them (MAME after 0.289; 0.289 ramped from 0 in a straight line).
		s->envelope.volume += (int32_t) (((int64_t) ((0x817 << (EG_SHIFT - 1)) - s->envelope.volume) *
				s->envelope.attackRate) >> 24);
		if (s->envelope.volume >= 0x3ff << EG_SHIFT) {
			s->envelope.state = DECAY1;
			if (s->envelope.decay1Rate >= 0x400 << EG_SHIFT) {
				s->envelope.state = DECAY2;  // no first decay
			}
			s->envelope.volume = 0x3ff << EG_SHIFT;
		}
		break;
	case DECAY1:
		s->envelope.volume -= s->envelope.decay1Rate;
		if (s->envelope.volume <= 0) {
			s->envelope.volume = 0;
		}
		if (s->envelope.volume >> (EG_SHIFT + 6) <= s->envelope.decayLevel) {
			s->envelope.state = DECAY2;
		}
		break;
	case DECAY2:
		s->envelope.volume -= s->envelope.decay2Rate;
		if (s->envelope.volume <= 0) {
			s->envelope.volume = 0;
		}
		break;
	case RELEASE:
		s->envelope.volume -= s->envelope.releaseRate;
		if (s->envelope.volume <= 0) {
			s->envelope.volume = 0;
			s->playing = false;
		}
		break;
	default:
		return 1 << TL_SHIFT;
	}
	// (MAME's reverb, for the GEW7, is never set on this chip.)
	return linearToExp[(s->envelope.volume >> EG_SHIFT) & 0x3ff];
}

static void retrigger(struct MultiPcmSlot* s) {
	s->offset = 0;
	s->prevSample = 0;
	s->totalLevel = s->destTotalLevel << TL_SHIFT;
	envelopeCalc(s);
	s->envelope.state = ATTACK;
	s->envelope.volume = (0x3ff - 0x2a0) << EG_SHIFT;  // the attack starts at -63 dB (see envelopeUpdate)
}

static void updateStep(struct MultiPcmSlot* s) {
	uint8_t const oct = (uint8_t) ((s->octave - 1) & 0xf);
	uint32_t pitch = freqSteps[s->pitch & 0x3ff];
	if (oct & 8) {
		pitch >>= 16 - oct;
	} else {
		pitch <<= oct;
	}
	s->step = (uint32_t) ((float) pitch / rate);
}

// ---- The LFOs

static int32_t lfoStep(struct MultiPcmLfo* lfo, bool amplitude) {
	lfo->phase = (uint16_t) (lfo->phase + lfo->phaseStep);
	int32_t const at = (lfo->phase >> LFO_SHIFT) & 0xff;
	int32_t const p = amplitude ? amplitudeScales[lfo->scale & 7][amplitudeTable[at]] : pitchScales[lfo->scale & 7][pitchTable[at]];
	return p << (TL_SHIFT - LFO_SHIFT);
}

static void lfoComputeStep(struct MultiPcmLfo* lfo, uint32_t frequency, uint32_t scale) {
	float const step = lfoFrequencies[frequency & 7] * 256.0f / rate;
	lfo->phaseStep = (uint32_t) ((float) (1 << LFO_SHIFT) * step);
	lfo->scale = (uint8_t) scale;
}

// ---- The registers

static void initSample(struct MultiPcmSlot* s, const struct MultiPcmRom* rom, uint32_t index) {
	uint32_t const a = index * 12;
	s->sample.start = (uint32_t) readByte(rom, a) << 16 | (uint32_t) readByte(rom, a + 1) << 8 | readByte(rom, a + 2);
	s->sample.format = (uint8_t) ((s->sample.start >> 20) & 0xfe);
	s->sample.start &= 0x3fffff;
	s->sample.loop = (uint32_t) readByte(rom, a + 3) << 8 | readByte(rom, a + 4);
	s->sample.end = 0x10000 - ((uint32_t) readByte(rom, a + 5) << 8 | readByte(rom, a + 6));
	s->sample.attackReg = (readByte(rom, a + 8) >> 4) & 0xf;
	s->sample.decay1Reg = readByte(rom, a + 8) & 0xf;
	s->sample.decay2Reg = readByte(rom, a + 9) & 0xf;
	s->sample.decayLevel = (readByte(rom, a + 9) >> 4) & 0xf;
	s->sample.releaseReg = readByte(rom, a + 10) & 0xf;
	s->sample.keyRateScale = (readByte(rom, a + 10) >> 4) & 0xf;
	s->sample.lfoVibratoReg = readByte(rom, a + 7);
	s->sample.lfoAmplitudeReg = readByte(rom, a + 11) & 0xf;
}

static void writeSlot(struct MultiPcmSlot* s, const struct MultiPcmRom* rom, int reg, uint8_t data) {
	s->regs[reg] = data;
	switch (reg) {
	case 0:  // pan
		s->pan = (data >> 4) & 0xf;
		break;
	case 1:  // the sample, which brings its envelope and LFO settings with it (as on the YMF278)
		initSample(s, rom, (uint32_t) (s->regs[1] | (s->regs[2] & 1) << 8));
		s->regs[7] = (uint8_t) (s->sample.attackReg << 4 | s->sample.decay1Reg);
		s->regs[8] = (uint8_t) (s->sample.decayLevel << 4 | s->sample.decay2Reg);
		s->regs[9] = (uint8_t) (s->sample.keyRateScale << 4 | s->sample.releaseReg);
		writeSlot(s, rom, 6, s->sample.lfoVibratoReg);
		writeSlot(s, rom, 10, s->sample.lfoAmplitudeReg);
		if (s->playing) {
			retrigger(s);
		}
		break;
	case 2:  // pitch
	case 3:
		s->octave = s->regs[3] >> 4;
		s->pitch = (uint16_t) ((s->regs[3] & 0xf) << 6 | s->regs[2] >> 2);
		updateStep(s);
		break;
	case 4:  // key on or off
		if (data & 0x80) {
			s->playing = true;
			retrigger(s);
		} else if (s->playing) {
			if (s->sample.releaseReg != 0xf) {
				s->envelope.state = RELEASE;
			} else {
				s->playing = false;
			}
		}
		break;
	case 5:  // the level, set at once or moved to
		s->destTotalLevel = (data >> 1) & 0x7f;
		if (!(data & 1)) {
			s->totalLevelStep = (s->totalLevel >> TL_SHIFT) > s->destTotalLevel ? totalLevelSteps[0] : totalLevelSteps[1];
		} else {
			s->totalLevel = s->destTotalLevel << TL_SHIFT;
		}
		break;
	case 6:  // the LFOs' frequency and the pitch LFO's depth
	case 10:  // the amplitude LFO's depth
		s->lfoFrequency = (s->regs[6] >> 3) & 7;
		s->vibrato = s->regs[6] & 7;
		s->tremolo = s->regs[10] & 7;
		if (data) {
			lfoComputeStep(&s->pitchLfo, s->lfoFrequency, s->vibrato);
			lfoComputeStep(&s->amplitudeLfo, s->lfoFrequency, s->tremolo);
		}
		break;
	// The envelope: 7 attack and first decay rates, 8 decay level and second decay rate, 9 rate
	// correction and release rate (MAME after 0.289; 0.289 took 7 as the amplitude LFO's depth and
	// clamped any register past 7 to it, so a release rate written to 9 set the deepest tremolo).
	case 7:
	case 8:
	case 9:
		s->sample.attackReg = s->regs[7] >> 4;
		s->sample.decay1Reg = s->regs[7] & 0xf;
		s->sample.decayLevel = s->regs[8] >> 4;
		s->sample.decay2Reg = s->regs[8] & 0xf;
		s->sample.keyRateScale = s->regs[9] >> 4;
		s->sample.releaseReg = s->regs[9] & 0xf;
		envelopeCalc(s);
		break;
	}
}

void multiPcmWrite(struct MultiPcm* m, const struct MultiPcmRom* rom, int offset, uint8_t data) {
	switch (offset) {
	case 0:
		if (m->curSlot < MULTIPCM_VOICES && m->address < 11) {  // registers past 10 aren't known
			writeSlot(&m->slots[m->curSlot], rom, (int) m->address, data);
		}
		break;
	case 1:
		m->curSlot = (uint32_t) valueToChannel[data & 0x1f];
		break;
	case 2:
		m->address = data;
		break;
	}
}

// ---- The sound

void multiPcmSample(struct MultiPcm* m, const struct MultiPcmRom* rom, int32_t out[2]) {
	int32_t left = 0, right = 0;
	for (int v = 0; v < MULTIPCM_VOICES; ++v) {
		struct MultiPcmSlot* s = &m->slots[v];
		if (!s->playing) {
			continue;
		}
		uint32_t const vol = ((s->totalLevel >> TL_SHIFT) | s->pan << 7) & 0x7ff;
		uint32_t spos = s->offset >> TL_SHIFT;
		uint32_t step = s->step;
		int32_t csample;
		int32_t const fpart = (int32_t) (s->offset & ((1 << TL_SHIFT) - 1));
		if (s->reverse) {
			spos = s->sample.end - spos - 1;
		}
		if (s->sample.format & 4) {
			// 12 bits: two samples in three bytes.
			uint32_t const a = s->sample.start + (spos >> 1) * 3;
			if (!(spos & 1)) {
				csample = (int16_t) (readByte(rom, a) << 8 | (readByte(rom, a + 1) & 0xf) << 4);
			} else {
				csample = (int16_t) (readByte(rom, a + 2) << 8 | (readByte(rom, a + 1) & 0xf0));
			}
		} else {
			csample = (int16_t) (readByte(rom, s->sample.start + spos) << 8);
		}
		int32_t sample = (csample * fpart + s->prevSample * ((1 << TL_SHIFT) - fpart)) >> TL_SHIFT;
		if (s->vibrato) {
			step = step * (uint32_t) lfoStep(&s->pitchLfo, false);
			step >>= TL_SHIFT;
		}
		s->offset += step;
		if (spos ^ (s->offset >> TL_SHIFT)) {
			s->prevSample = csample;
		}
		if (s->offset >= s->sample.end << TL_SHIFT) {
			s->offset -= (s->sample.end - s->sample.loop) << TL_SHIFT;
			s->reverse = false;
		}
		if ((s->totalLevel >> TL_SHIFT) != s->destTotalLevel) {
			s->totalLevel += (uint32_t) s->totalLevelStep;
		}
		if (s->tremolo) {
			sample = sample * lfoStep(&s->amplitudeLfo, true);
			sample >>= TL_SHIFT;
		}
		sample = (sample * envelopeUpdate(s)) >> 10;
		left += (leftPan[vol] * sample) >> TL_SHIFT;
		right += (rightPan[vol] * sample) >> TL_SHIFT;
	}
	// MAME's put_int_clamp: to 32768 either way, which its stream reads as -1.0 to 1.0.
	out[0] = left < -32768 ? -32768 : left > 32768 ? 32768 : left;
	out[1] = right < -32768 ? -32768 : right > 32768 ? 32768 : right;
}
