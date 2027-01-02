/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * See namco21.h. */

#include "namco21.h"
#include "mdl.h"

#include <string.h>

struct Namco21 n21;
void (*namco21Unknown)(bool sub, bool write, uint32_t address, uint16_t data);

// The two 68000s take turns this many clocks long, and the signal processors after them: what one writes
// the others see that much later at most.
enum { TURN = 32 };

// The picture's clock is 38.76922 MHz / 4 and a line 616 of it; both fields' lines pass in the time of 525
// at twice that. A frame in the 68000s' clocks is this fraction.
enum { FRAME_TOP_LINE = 756940800, FRAME_BOTTOM = 1938461 };  // 12288000 * 616 / 19384610, over 10

static inline uint16_t word(const uint8_t* p) {
	return (uint16_t) (p[0] << 8 | p[1]);
}

static inline void put(uint8_t* p, uint16_t data, uint16_t mask) {
	if (mask & 0xff00) {
		p[0] = (uint8_t) (data >> 8);
	}
	if (mask & 0xff) {
		p[1] = (uint8_t) data;
	}
}

static uint16_t rom(int region, uint32_t at) {
	const struct MdlRegionData* r = &mdlGame.region[region];
	return at + 1 < r->size ? word(r->data + at) : 0xffff;
}

// Memory both 68000s have as plain bytes: where address is in it, or NULL.
static uint8_t* plain(bool sub, uint32_t a) {
	switch (a >> 16) {
	case 0x10: return n21.ram[sub] + (a & 0xffff);
	case 0x11: case 0x12: case 0x13: return sub ? n21.ram[1] + (a & 0x3ffff) : NULL;
	case 0x70: case 0x71: return n21.sprites + (a & 0x1ffff);
	case 0x72: return a < 0x720008 ? n21.spritePlace + (a & 7) : NULL;
	case 0x74: case 0x75: return n21.palette + (a & 0x1ffff);
	case 0x90: return n21.shared + (a & 0xffff);
	case 0xb0: return a < 0xb04000 ? n21.link + (a & 0x3fff) : NULL;
	}
	return NULL;
}

static void linesChanged(int which);

uint16_t namco21Read(bool sub, uint32_t address, uint16_t mask) {
	uint32_t const a = address & 0xfffffe;
	if (a < 0x100000) {
		return rom(sub ? MDL_REGION_SLAVE : MDL_REGION_MAINCPU, a);
	}
	const uint8_t* p = plain(sub, a);
	if (p) {
		return word(p);
	}
	switch (a >> 20) {
	case 0x1:
		if (!sub && a >= 0x180000 && a < 0x184000) {
			return 0xff00 | n21.nvram[(a & 0x3fff) >> 1];
		}
		if (a >= 0x1c0000) {
			return 0xff00 | c148Read(&n21.cpu[sub].intc, a & 0x3ffff, 7);  // input bit 1: the EEPROM is ready
		}
		break;
	case 0x2:
		if (a < 0x210000) {
			return n21.dsp.ram[(a & 0xffff) >> 1];
		}
		break;
	case 0x4:
		if (a == 0x440000) {
			return namco21PointRead();
		}
		if (a >= 0x480000 && a < 0x480800) {
			return namco21CueRead((a & 0x7ff) >> 1);
		}
		break;
	case 0x7:
		if (a == 0x760000) {
			return n21.videoEnable;
		}
		break;
	case 0x8:
		return rom(MDL_REGION_DATA, a & 0xfffff);
	case 0xa:
		if (a < 0xa01000) {
			return n21.dpram[(a & 0xfff) >> 1];
		}
		break;
	case 0xb:
		if (a >= 0xb80000 && a < 0xb80010) {
			return a == 0xb80000 ? 4 : word(n21.linkRegs + (a & 15));  // nothing linked, as MAME has it
		}
		break;
	case 0xc: case 0xd:
		return rom(MDL_REGION_EDATA, a & 0xfffff);
	}
	if (namco21Unknown) {
		namco21Unknown(sub, false, a, mask);
	}
	return 0xffff;
}

void namco21Write(bool sub, uint32_t address, uint16_t data, uint16_t mask) {
	uint32_t const a = address & 0xfffffe;
	uint8_t* p = plain(sub, a);
	if (p) {
		put(p, data, mask);
		return;
	}
	bool const low = mask & 0xff;
	switch (a >> 20) {
	case 0x1:
		if (!sub && a >= 0x180000 && a < 0x184000) {
			if (low) {
				n21.nvram[(a & 0x3fff) >> 1] = (uint8_t) data;
			}
			return;
		}
		if (a >= 0x1c0000) {
			if (low) {
				switch (c148Write(&n21.cpu[sub].intc, a & 0x3ffff, (uint8_t) data)) {
				case C148_OTHER:
					c148Ask(&n21.cpu[!sub].intc, C148_CPU);
					break;
				case C148_OUT1:
					if (!sub) {
						linesChanged(0);
					}
					break;
				case C148_OUT2:
					if (!sub) {
						linesChanged(1);
					}
					break;
				}
			}
			return;
		}
		break;
	case 0x2:
		if (a < 0x210000) {
			uint16_t const at = (uint16_t) ((a & 0xffff) >> 1);
			namco21DspRamWrite(at, (uint16_t) ((n21.dsp.ram[at] & ~mask) | (data & mask)));
			return;
		}
		if (a == 0x280000) {
			return;  // written once as the program starts; what it does isn't known
		}
		break;
	case 0x4:
		if (a == 0x400000) {
			namco21PointControl((uint16_t) ((n21.dsp.pointControl & ~mask) | (data & mask)));
			return;
		}
		if (a == 0x440000) {
			if (low) {
				namco21PointWrite((uint8_t) data);
			}
			return;
		}
		if (a >= 0x480000 && a < 0x480800) {
			if (low) {
				namco21CueWrite((a & 0x7ff) >> 1, (uint8_t) data);
			}
			return;
		}
		break;
	case 0x7:
		if (a == 0x760000) {
			n21.videoEnable = (uint16_t) ((n21.videoEnable & ~mask) | (data & mask));
			return;
		}
		break;
	case 0xa:
		if (a < 0xa01000) {
			if (low) {
				n21.dpram[(a & 0xfff) >> 1] = (uint8_t) data;
			}
			return;
		}
		break;
	case 0xb:
		if (a >= 0xb80000 && a < 0xb80010) {
			put(n21.linkRegs + (a & 15), data, mask);
			return;
		}
		break;
	}
	if (namco21Unknown) {
		namco21Unknown(sub, true, a, data);
	}
}

// The master's C148's outputs: the first lets the sound's 6809 run (bit 0) and starts the signal processors
// on their first frame (bit 2); the second lets the slave, the C68 and the signal processors run (bit 0).
static void linesChanged(int which) {
	uint8_t const out = n21.cpu[0].intc.out[which];
	if (!which) {
		n21.soundReset = !(out & 1);
		if (out & 4) {
			namco21DspStart();
		}
		return;
	}
	bool const reset = !(out & 1);
	if (reset && !n21.othersReset) {
		c148Reset(&n21.cpu[1].intc);
	}
	if (!reset && n21.othersReset) {
		n21.cpu[1].reset = false;
		n21.cpu[1].clock = n21.cpu[0].clock;
		namco21SubReset();
	}
	n21.cpu[1].reset = reset;
	n21.othersReset = reset;
	namco21DspReset(reset);
}

static void runTo(int64_t until) {
	while (n21.cpu[0].clock < until) {
		int64_t to = n21.cpu[0].clock + TURN;
		to = to < until ? to : until;
		namco21MainRun(to);
		namco21SubRun(to);
		namco21DspRun(to * 625 / 768);  // 10 MHz cycles
	}
}

void namco21RunFrame(void) {
	int64_t const blank = n21.frameStart + (int64_t) ((FRAME_TOP_LINE * (int64_t) N21_PICTURE_LINES + n21.frameRest) / FRAME_BOTTOM);
	int64_t const whole = FRAME_TOP_LINE * (int64_t) N21_LINES + n21.frameRest;
	int64_t const end = n21.frameStart + whole / FRAME_BOTTOM;
	runTo(blank);
	c148Ask(&n21.cpu[0].intc, C148_VBLANK);
	c148Ask(&n21.cpu[1].intc, C148_VBLANK);
	namco21DspBlank();
	runTo(end);
	n21.frameStart = end;
	n21.frameRest = (uint32_t) (whole % FRAME_BOTTOM);
	n21.frames++;
}

// Two clocks that should be near each other: a state with others would take for ever to run.
static bool near(int64_t a, int64_t b) {
	uint64_t const apart = a > b ? (uint64_t) a - (uint64_t) b : (uint64_t) b - (uint64_t) a;
	return apart < N21_CPU_HZ;
}

bool namco21StateLoad(const void* data) {
	static struct Namco21 saved;  // (not on the stack: it is large; and the bytes may not be aligned)
	memcpy(&saved, data, sizeof(saved));
	int64_t const now = saved.cpu[0].clock;
	if (now < 0 || now > INT64_MAX / 1000 || !near(now, saved.frameStart) || !near(now, saved.cpu[1].clock) ||
		saved.frameRest >= FRAME_BOTTOM || !near(now * 625 / 768, saved.dsp.master.clock) || !namco21DspSane(&saved.dsp)) {
		return false;
	}
	for (int i = 0; i < N21_SLAVES; i++) {
		if (!near(saved.dsp.master.clock, saved.dsp.slave[i].cpu.clock)) {
			return false;
		}
	}
	memcpy(&n21, &saved, sizeof(n21));
	namco21MainLoaded();
	namco21SubLoaded();
	return true;
}

void namco21Power(void) {
	memset(&n21, 0, sizeof(n21));
	const struct MdlRegionData* nvram = &mdlGame.region[MDL_REGION_NVRAM];
	memset(n21.nvram, 0xff, sizeof(n21.nvram));
	if (nvram->data) {
		memcpy(n21.nvram, nvram->data, nvram->size < sizeof(n21.nvram) ? nvram->size : sizeof(n21.nvram));
	}
	n21.soundReset = n21.othersReset = true;
	n21.cpu[1].reset = true;
	namco21DspPower();
	namco21MainReset();
}
