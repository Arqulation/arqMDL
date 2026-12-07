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

// The frontend's own state: the frame count and the fraction of a sample the frames have left over when
// they are silent.
static struct {
	uint64_t frames;
	double audioCarry;
} state;

// A save state: this header, the frontend's state, then the board's (model1StateSave). A state loads
// only into the build and the set that saved it.
enum { STATE_VERSION = 1 };
struct StateHeader {
	char magic[4];      // "AMDL"
	uint32_t version;   // STATE_VERSION
	uint32_t set;       // the set's name, as a CRC-32
	uint32_t ownSize;   // sizeof(state)
};

static bool model1(void) {
	return mdlGame.set && mdlGame.set->board == MDL_MODEL1;
}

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
	if (model1()) {
		model1Power();
	}
}

void mdlRunFrame(void) {
	bool sound = false;
	if (model1()) {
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
	return sizeof(struct StateHeader) + sizeof(state) + (model1() ? model1StateSize() : 0);
}

void mdlStateSave(void* data) {
	struct StateHeader const header = {
		.magic = {'A', 'M', 'D', 'L'},
		.version = STATE_VERSION,
		.set = mdlGame.set ? mdlGame.set->name : 0,
		.ownSize = sizeof(state),
	};
	uint8_t* p = data;
	memcpy(p, &header, sizeof(header));
	memcpy(p + sizeof(header), &state, sizeof(state));
	if (model1()) {
		model1StateSave(p + sizeof(header) + sizeof(state));
	}
}

bool mdlStateLoad(const void* data, size_t size) {
	struct StateHeader header;
	if (size < mdlStateSize()) {
		return false;
	}
	memcpy(&header, data, sizeof(header));
	if (memcmp(header.magic, "AMDL", 4) || header.version != STATE_VERSION || !mdlGame.set ||
		header.set != mdlGame.set->name || header.ownSize != sizeof(state)) {
		return false;
	}
	const uint8_t* p = (const uint8_t*) data + sizeof(header);
	if (model1() && !model1StateLoad(p + sizeof(state), size - sizeof(header) - sizeof(state))) {
		return false;
	}
	memcpy(&state, p, sizeof(state));
	return true;
}
