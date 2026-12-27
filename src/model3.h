/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The Model 3 board, Steps 1.0 to 2.1: its PowerPC (src/cpu/ppc), memory map, MPC105 or MPC106 bridge,
// interrupts, 315-5649 I/O chip with its EEPROM, RTC-72421, the Real3D's JTAG port and DMA, the 53C810
// some Steps have, the 315-5881 some sets have, and the tile generator (model3video.c). As MAME 0.289's
// model3.cpp, model3_m.cpp and model3_v.cpp have the board (BSD-3-Clause; see
// LICENSES/BSD-3-Clause-MAME.txt), with its sound board (model2snd.c, with a second SCSP) and digital
// sound boards (dsb.c, dsb2.c) on its serial link, and the Real3D's drawing (model3real3d.c). Not yet: the
// comm board's 68000 (docs/ROADMAP.md).

#ifndef ARQ_MDL_MODEL3_H
#define ARQ_MDL_MODEL3_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

enum {
	M3_LINE_PIXELS = 656,   // 16 MHz pixels a line
	M3_LINES = 424,
	M3_VBLANK_LINE = 384,
	M3_DRAW_LINES = 212,    // with the drawing thread, a frame ends this many lines after its field
	M3_NVRAM_BYTES = 0x20000 + 128,  // the backup RAM, then the EEPROM
};

void model3Power(void);
// Balanced and Fast run the PowerPC through its recompiler (cpu/ppc/jit.h), where it is built.
// The recompiler's memory, given back when a set is unloaded.
void model3Unload(void);
void model3RunFrame(void);
// Fields made into scene (model3real3d.h), for a GPU renderer, instead of pictures (NULL: pictures again).
struct Model3Scene;
void model3SetScene(struct Model3Scene* scene);
// The PowerPC's floating point on the host's own arithmetic where it can (Balanced and Fast): nearly
// identical, with single precision's multiply-adds at times a unit off in their last place and the
// FPSCR's inexact and exception bits not kept. Off until asked for; kept over loads.
void model3SetFastFp(bool on);
// Whether the PowerPC sees the sound boards' replies on the serial link as they come (else, while it looks
// only for room to send, a frame late at most).
void model3SetLinkExact(bool on);
// The 3D drawn on a thread of its own, where the machine has a second core, while the board runs on: a
// frame then ends M3_DRAW_LINES after its field (the tile layers drawn at the vertical blank, the 3D
// laid between them there), not just after it, with the same pictures and sound. Off until asked for;
// kept over loads.
void model3SetDrawing(bool thread);
bool model3Stopped(void);
void model3NvramSave(uint8_t* data);
void model3NvramLoad(const uint8_t* data);
size_t model3StateSize(void);
void model3StateSave(void* data);
bool model3StateLoad(const void* data, size_t size);
// A trace of the PowerPC, one line per instruction: "P", its PC, MSR, CR, LR, CTR, XER, R0 to R31 and
// its cycles since power-on.
void model3Trace(FILE* file);

// The sound board's TxD, the line the board's 8251 listens to.
void model3Rxd(int state);

// The board running now (set by model3Power).
extern bool model3Active;

struct Model3Counts {
	uint64_t instructions;
	uint32_t pc;               // the PowerPC's at the end of the last frame
	uint64_t unmapped;         // accesses to nothing
	uint32_t unmappedAt;       // the last of them
	uint64_t scsiUnknown;      // what the 53C810 stopped on
	uint32_t scsiUnknownAt;
	uint64_t dmaWords;         // words moved to the Real3D
	uint64_t textureUploads;   // textures the Real3D was sent
	uint64_t displayLists;     // display lists ended (each drawn)
	uint64_t uartBytes;        // bytes written to the sound board's serial link
	uint64_t commAccesses;     // the comm board's (its 68000 isn't run)
};
extern struct Model3Counts model3Counts;
// How often the PowerPC caught the sound board's thread up (model3SetDrawing).
extern uint64_t model3SoundSyncs;

#endif
