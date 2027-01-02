/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// Checks System 21's board without a game: small programs made here run on its two 68000s, and the rest is
// read and written as they would.

#include "mdl.h"
#include "namco21.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(what) ((what) ? (void) 0 : (void) (failures++, printf("line %d: %s\n", __LINE__, #what)))
#define RD(sub, a) namco21Read(sub, a, 0xffff)
#define WR(sub, a, v) namco21Write(sub, a, v, 0xffff)

static uint8_t mainRom[0x10000], subRom[0x10000], points[0x1000];

static void words(uint8_t* rom, unsigned at, const uint16_t* w, unsigned n) {
	for (unsigned i = 0; i < n; i++) {
		rom[at + 2 * i] = (uint8_t) (w[i] >> 8);
		rom[at + 2 * i + 1] = (uint8_t) w[i];
	}
}
#define WORDS(rom, at, ...) words(rom, at, (const uint16_t[]) {__VA_ARGS__}, sizeof((const uint16_t[]) {__VA_ARGS__}) / 2)

static void interrupts(void) {
	struct C148 c;
	c148Reset(&c);
	c148Ask(&c, C148_VBLANK);
	CHECK(c148Level(&c) == 0);  // no level given yet: off
	c148Write(&c, 0x0e000, 5);  // giving one takes back what was asked
	CHECK(c148Level(&c) == 0);
	c148Ask(&c, C148_VBLANK);
	CHECK(c148Level(&c) == 5 && c148Read(&c, 0x0e000, 0) == 5);
	c148Write(&c, 0x06000, 0xfa);  // three bits are kept
	c148Ask(&c, C148_CPU);
	CHECK(c148Level(&c) == 5 && c148Read(&c, 0x06000, 0) == 2);
	c148Write(&c, 0x1e000, 0);
	CHECK(c148Level(&c) == 2);
	c148Read(&c, 0x16000, 0);  // a read takes it back too
	CHECK(c148Level(&c) == 0);
	for (unsigned i = 0; i < C148_IRQS; i++) {
		c148Reset(&c);
		c148Write(&c, 0x06000 + i * 0x2000, 3);
		c148Ask(&c, (enum C148Irq) i);
		CHECK(c148Level(&c) == 3);
		c148Write(&c, 0x16000 + ((i + 1) % C148_IRQS) * 0x2000, 0);  // another's
		CHECK(c148Level(&c) == 3);
		c148Write(&c, 0x16000 + i * 0x2000, 0);
		CHECK(c148Level(&c) == 0);
	}
	CHECK(c148Write(&c, 0x10000, 0) == C148_OTHER && c148Write(&c, 0x22000, 9) == C148_OUT1 && c148Write(&c, 0x24000, 6) == C148_OUT2);
	CHECK(c.out[0] == 1 && c.out[1] == 6 && c148Read(&c, 0x20000, 5) == 5);
	c148Write(&c, 0x04000, 2);
	CHECK(c148Read(&c, 0x04000, 0) == 2);
}

static void memory(void) {
	WR(false, 0x100000, 0x1234);
	WR(true, 0x100000, 0x5678);
	CHECK(RD(false, 0x100000) == 0x1234 && RD(true, 0x100000) == 0x5678);  // each has its own
	WR(true, 0x13fffe, 0x9abc);
	CHECK(RD(true, 0x13fffe) == 0x9abc);
	static const uint32_t shared[] = {0x200000, 0x20fffe, 0x700000, 0x71fffe, 0x720006, 0x740000, 0x75fffe, 0x900000, 0x90fffe, 0xb00000, 0xb03ffe};
	for (unsigned i = 0; i < sizeof(shared) / sizeof(shared[0]); i++) {
		WR(i & 1, shared[i], 0xa5c3);
		CHECK(RD(!(i & 1), shared[i]) == 0xa5c3);
		namco21Write(i & 1, shared[i], 0x1122, 0xff00);
		CHECK(RD(false, shared[i]) == 0x11c3);
		namco21Write(i & 1, shared[i], 0x3344, 0x00ff);
		CHECK(RD(true, shared[i]) == 0x1144);
	}
	WR(false, 0xa00ffe, 0xff42);  // the low byte only
	CHECK((RD(true, 0xa00ffe) & 0xff) == 0x42 && n21.dpram[0x7ff] == 0x42);
	WR(false, 0x183ffe, 0x77);
	CHECK((RD(false, 0x183ffe) & 0xff) == 0x77 && n21.nvram[0x1fff] == 0x77);
	WR(true, 0x180000, 0x12);  // the slave has none
	CHECK(n21.nvram[0] != 0x12);
	WR(false, 0x400000, 0);
	WR(false, 0x440000, 0x11);
	WR(false, 0x440000, 0x22);
	CHECK(n21.dsp.points[0] == 0x11 && n21.dsp.points[1] == 0x22 && n21.dsp.pointAt == 2);
	WR(false, 0x400000, 0x20);
	CHECK(n21.dsp.pointAt == 0 && RD(false, 0x440000) == 0x11);
	WR(false, 0x480002, 0x33);
	WR(false, 0x400000, 0);
	WR(false, 0x480002, 0x44);
	CHECK(n21.dsp.cue[1][1] == 0x33 && n21.dsp.cue[0][1] == 0x44 && RD(false, 0x480002) == 0x44);
	// Writes to ROM change nothing.
	uint16_t const before = RD(false, 0x1000);
	WR(false, 0x1000, (uint16_t) ~before);
	CHECK(RD(false, 0x1000) == before);
}

static uint16_t queued(int slave, unsigned at) {
	const struct Namco21Slave* s = &n21.dsp.slave[slave];
	return s->queue[(s->first + at) % N21_QUEUE];
}

static void lists(void) {
	for (int i = 0; i < N21_SLAVES; i++) {
		n21.dsp.slave[i].count = 0;
	}
	// A frame: a header of two words for all four, two models, then a jump to itself.
	static const uint16_t list[] = {2, 0xaaaa, 0xbbbb, 4, 1, 0x1111, 4, 1, 0x2222, 0xffff, 0x8109};
	for (unsigned i = 0; i < sizeof(list) / 2; i++) {
		WR(false, 0x200200 + i * 2, list[i]);
	}
	// The point ROM: model 4's parts are at 10h; one part at 20h of 3 words, and one too short to be sent.
	static const uint32_t rom[][2] = {{4, 0x10}, {0x10, 0x20}, {0x11, 0x30}, {0x12, 0xffffff}, {0x20, 3}, {0x21, 0x010001}, {0x22, 2}, {0x23, 3}, {0x30, 2}};
	for (unsigned i = 0; i < sizeof(rom) / sizeof(rom[0]); i++) {
		points[rom[i][0] * 4 + 1] = (uint8_t) (rom[i][1] >> 16);
		points[rom[i][0] * 4 + 2] = (uint8_t) (rom[i][1] >> 8);
		points[rom[i][0] * 4 + 3] = (uint8_t) rom[i][1];
	}
	struct Tms25Bus const* bus = namco21MasterBus();
	n21.dsp.next = 0;
	bus->out(NULL, 2, 0x8100);
	CHECK(n21.dsp.slave[0].count == 3 + 3 + 5 && n21.dsp.slave[1].count == 3 + 3 + 5 && n21.dsp.slave[2].count == 3);
	CHECK(queued(2, 0) == 3 && queued(2, 1) == 0xaaaa && queued(2, 2) == 0xbbbb);
	static const uint16_t first[] = {0, 2, 0x1111, 0, 4, 1, 2, 3};
	for (unsigned i = 0; i < 8; i++) {
		CHECK(queued(0, 3 + i) == first[i]);
	}
	CHECK(queued(1, 5) == 0x2222 && n21.dsp.list == 0x8109);
	// It waits at the jump until the word after it is written, by either side.
	WR(false, 0x200240, 4);
	WR(false, 0x200242, 0);
	WR(false, 0x200244, 0xffff);
	WR(false, 0x200246, 0x8122);
	CHECK(n21.dsp.slave[2].count == 3);
	WR(true, 0x200214, 0x8120);
	CHECK(n21.dsp.slave[2].count == 3 + 2 + 5 && n21.dsp.list == 0x8122);
	// Words as they are.
	WR(false, 0x200280, 1);
	WR(false, 0x200282, 0x7777);
	WR(false, 0x200284, 0xffff);
	bus->out(NULL, 2, 0x0140);
	CHECK(n21.dsp.slave[3].count == 3 + 2 && queued(3, 3) == 1 && queued(3, 4) == 0x7777 && n21.dsp.list == 0);
	// The point ROM's ports: the place in two writes, the low word, then the high byte once.
	bus->out(NULL, 3, 0);
	bus->out(NULL, 3, 0x21);
	CHECK(bus->in(NULL, 0) == 1 && bus->in(NULL, 1) == 1 && bus->in(NULL, 1) == 0x8000 && bus->in(NULL, 0) == 2);
}

static void programs(void) {
	// The master: gives its vertical blank level 4 and the other's line level 1, lets the slave go, counts
	// blanks in D7 to shared memory, and interrupts the slave at each.
	WORDS(mainRom, 0, 0x0011, 0x0000, 0x0000, 0x1000);
	WORDS(mainRom, 0x70, 0x0000, 0x1100);
	WORDS(mainRom, 0x1000, 0x33fc, 4, 0x001c, 0xe000, 0x33fc, 1, 0x001e, 0x4000, 0x7e00, 0x46fc, 0x2000, 0x60fe);
	WORDS(mainRom, 0x1100, 0x5247, 0x33c7, 0x0090, 0x0000, 0x4279, 0x001d, 0xe000, 0x4279, 0x001d, 0x0000, 0x4e73);
	// The slave: the other's line at level 3, then it sleeps; each time it counts in D6 to shared memory.
	WORDS(subRom, 0, 0x0014, 0x0000, 0x0000, 0x1000);
	WORDS(subRom, 0x6c, 0x0000, 0x1100);
	WORDS(subRom, 0x1000, 0x7c00, 0x33fc, 3, 0x001c, 0x6000, 0x4e72, 0x2000, 0x60fa);
	WORDS(subRom, 0x1100, 0x5246, 0x33c6, 0x0090, 0x0002, 0x4279, 0x001d, 0x6000, 0x4e73);
	namco21Power();
	CHECK(n21.cpu[1].reset);
	for (int i = 0; i < 60; i++) {
		namco21RunFrame();
	}
	CHECK(!n21.cpu[1].reset && RD(false, 0x900000) == 60 && RD(false, 0x900002) == 60);
	CHECK(n21.cpu[1].intc.asked >> C148_VBLANK & 1);  // the slave has the blank too, and never took it back
	// 60 frames of 616 * 525 of 19.38461 MHz, in 12.288 MHz clocks.
	CHECK(n21.frameStart == (int64_t) (60 * 616. * 525 / 19384610 * 12288000));
	// A state put back runs on the same; a damaged one is refused and changes nothing.
	static struct Namco21 saved, after;
	memcpy(&saved, &n21, sizeof(n21));
	for (int i = 0; i < 20; i++) {
		namco21RunFrame();
	}
	memcpy(&after, &n21, sizeof(n21));
	CHECK(namco21StateLoad(&saved));
	for (int i = 0; i < 20; i++) {
		namco21RunFrame();
	}
	CHECK(!memcmp(&after, &n21, sizeof(n21)));
	saved.dsp.slave[2].first = N21_QUEUE;
	CHECK(!namco21StateLoad(&saved) && !memcmp(&after, &n21, sizeof(n21)));
	saved.dsp.slave[2].first = 0;
	saved.cpu[1].clock = -1;
	CHECK(!namco21StateLoad(&saved) && !memcmp(&after, &n21, sizeof(n21)));
	// Taken back into reset, the slave and the signal processors stop, and its C148 forgets its levels.
	WR(false, 0x1e4000, 0);
	CHECK(n21.cpu[1].reset && n21.dsp.reset && !n21.cpu[1].intc.level[C148_CPU]);
	namco21RunFrame();
	CHECK(RD(false, 0x900000) == 81 && RD(false, 0x900002) == 80);
}

int main(void) {
	mdlGame.region[MDL_REGION_MAINCPU] = (struct MdlRegionData) {mainRom, sizeof(mainRom)};
	mdlGame.region[MDL_REGION_SLAVE] = (struct MdlRegionData) {subRom, sizeof(subRom)};
	mdlGame.region[MDL_REGION_NAMCOS21DSP_C67_POINT24] = (struct MdlRegionData) {points, sizeof(points)};
	interrupts();
	programs();
	namco21Power();
	memory();
	lists();
	printf(failures ? "%d failed\n" : "all right\n", failures);
	return failures != 0;
}
