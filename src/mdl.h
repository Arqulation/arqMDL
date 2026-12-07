/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// arqMDL's machine: Sega's Model 1, Model 2 and Model 3 boards, the board picked by the set loaded.
// So far a set is loaded and checked, and a frame is black and silent: the boards come next, Model 1
// first (docs/ROADMAP.md).

#ifndef ARQ_MDL_H
#define ARQ_MDL_H

#include "sets.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ARQ_MDL_VERSION "0.1"

// Model 1 and 2's picture: 496x384 of a 656x424 field at a 16 MHz pixel clock (MAME's figures).
enum {
	MDL_VIDEO_WIDTH = 496,
	MDL_VIDEO_HEIGHT = 384,
	MDL_AUDIO_RATE = 44100,
};
#define MDL_FIELD_RATE (16000000.0 / (656.0 * 424.0))

extern uint32_t mdlVideo[MDL_VIDEO_WIDTH * MDL_VIDEO_HEIGHT];  // XRGB8888
extern int16_t mdlAudio[2 * 1024];  // stereo pairs
extern unsigned mdlAudioCount;      // pairs in mdlAudio this frame

extern struct MdlGame mdlGame;

// Loads the set at path; false with the reason in problem.
bool mdlLoad(const char* path, char* problem, size_t size);
void mdlUnload(void);
void mdlPower(void);
void mdlRunFrame(void);

// Save states, between frames: a header (the version and the set), the frame count and the board's
// whole state. Its size is fixed for a set. A state loads only into the set and the build that saved it
// (the build by its version and its structures' sizes): false, and nothing changed, if it doesn't.
size_t mdlStateSize(void);
void mdlStateSave(void* data);
bool mdlStateLoad(const void* data, size_t size);

#endif
