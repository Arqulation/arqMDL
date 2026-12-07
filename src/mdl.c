/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "mdl.h"

#include "model1.h"
#include "model1snd.h"

#include <stdio.h>
#include <string.h>

uint32_t mdlVideo[MDL_VIDEO_WIDTH * MDL_VIDEO_HEIGHT];
int16_t mdlAudio[2 * 1024];
unsigned mdlAudioCount;
struct MdlGame mdlGame;

// The state saved: so far the frame count and the fraction of a sample the frames have left over when
// they are silent (the boards' own state isn't saved yet).
static struct {
	uint64_t frames;
	double audioCarry;
} state;

bool mdlLoad(const char* path, char* problem, size_t size) {
	mdlUnload();
	if (!mdlGameLoad(&mdlGame, path)) {
		snprintf(problem, size, "%s", mdlGame.problem);
		mdlGameFree(&mdlGame);
		return false;
	}
	snprintf(problem, size, "%s", mdlGame.problem);
	mdlPower();
	return true;
}

void mdlUnload(void) {
	mdlGameFree(&mdlGame);
}

void mdlPower(void) {
	memset(&state, 0, sizeof(state));
	memset(mdlVideo, 0, sizeof(mdlVideo));
	mdlAudioCount = 0;
	if (mdlGame.set && mdlGame.set->board == MDL_MODEL1) {
		model1Power();
	}
}

void mdlRunFrame(void) {
	bool sound = false;
	if (mdlGame.set && mdlGame.set->board == MDL_MODEL1) {
		model1RunFrame();
		sound = model1sndRunning();
	}
	state.frames++;
	if (sound) {
		// The sound board's samples up to where its 68000 has got to.
		mdlAudioCount = model1sndAudio(mdlAudio, sizeof(mdlAudio) / sizeof(mdlAudio[0]) / 2, MDL_AUDIO_RATE);
		return;
	}
	// Silence: a frame's samples, the fractions carried over so that every second has its 44100.
	state.audioCarry += MDL_AUDIO_RATE / MDL_FIELD_RATE;
	mdlAudioCount = (unsigned) state.audioCarry;
	state.audioCarry -= mdlAudioCount;
	memset(mdlAudio, 0, mdlAudioCount * 2 * sizeof(int16_t));
}

size_t mdlStateSize(void) {
	return sizeof(state);
}

void mdlStateSave(void* data) {
	memcpy(data, &state, sizeof(state));
}

bool mdlStateLoad(const void* data, size_t size) {
	if (size < sizeof(state)) {
		return false;
	}
	memcpy(&state, data, sizeof(state));
	return true;
}
