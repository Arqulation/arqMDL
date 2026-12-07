/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// MPEG-1 audio layer II, decoded as MAME 0.289's mpeg_audio.cpp decodes it (BSD-3-Clause, Olivier
// Galibert; see LICENSES/BSD-3-Clause-MAME.txt), for the digital sound board: a bare bitstream, read most
// significant bit first, with no alignment after a frame. One call decodes one frame, 1152 samples a
// channel, as doubles worked the same way as MAME's.

#ifndef ARQ_MDL_MPEG_H
#define ARQ_MDL_MPEG_H

#include <stdbool.h>
#include <stdint.h>

enum { MPEG_FRAME_SAMPLES = 1152 };

// The decoder's state: no pointers, so that a save state is a copy of it. The synthesis filter's history
// (audioBuffer) runs on from frame to frame; the rest is a frame's own.
struct MpegAudio {
	int32_t samplingRate, lastFrameNumber, paramIndex;
	int32_t channelCount, totalBands, jointBands;
	int32_t bandParam[2][32];
	int32_t scfsi[2][32];
	int32_t scf[2][3][32];
	double ampValues[2][3][32];
	double bdata[2][3][32];
	double subbuffer[2][32];
	double audioBuffer[2][32 * 32];
	int32_t audioBufferPos[2];
	int32_t currentPos, currentLimit;
};

// A decoder as MAME's constructor leaves it.
void mpegInit(struct MpegAudio* m);

// Decodes the frame whose sync mark is the first at or after bit *pos of data (size bytes), reading no
// further than bit limit. True with the next bit after the frame in *pos, its samples interleaved in
// output (*samples a channel, at *rate, *channels of them); false if no whole frame fits.
bool mpegDecode(struct MpegAudio* m, const uint8_t* data, uint32_t size, int32_t* pos, int32_t limit, int16_t* output,
	int32_t* samples, int32_t* rate, int32_t* channels);

#endif
