/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// mdlrun runs a set without a frontend:
//
//   mdlrun [-f frames] set.zip
//
// It loads the set as the core does (from its zip, with its parent's beside it), prints its board and
// each region with its size and CRC-32, runs the frames asked for (none by default) and prints a hash
// of the last frame's picture and of all the sound.

#include "mdl.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t table[256];

static uint32_t crc32(uint32_t crc, const void* data, size_t size) {
	if (!table[1]) {
		for (uint32_t i = 0; i < 256; i++) {
			uint32_t c = i;
			for (int k = 0; k < 8; k++) {
				c = c >> 1 ^ (0xEDB88320u & (0u - (c & 1)));
			}
			table[i] = c;
		}
	}
	const uint8_t* p = data;
	crc = ~crc;
	for (size_t i = 0; i < size; i++) {
		crc = crc >> 8 ^ table[(crc ^ p[i]) & 0xff];
	}
	return ~crc;
}

int main(int argc, char** argv) {
	long frames = 0;
	const char* path = NULL;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-f") && i + 1 < argc) {
			frames = strtol(argv[++i], NULL, 0);
		} else if (argv[i][0] != '-' && !path) {
			path = argv[i];
		} else {
			fprintf(stderr, "usage: mdlrun [-f frames] set.zip\n");
			return 2;
		}
	}
	if (!path) {
		fprintf(stderr, "usage: mdlrun [-f frames] set.zip\n");
		return 2;
	}
	char problem[512];
	if (!mdlLoad(path, problem, sizeof(problem))) {
		fprintf(stderr, "mdlrun: %s\n", problem);
		return 1;
	}
	printf("board: %s%s\n", mdlBoardName(mdlGame.set->board), mdlGame.set->parent ? ", a clone" : "");
	if (problem[0]) {
		printf("note: %s\n", problem);
	}
	if (mdlGame.badDumps) {
		printf("note: %d of its files are dumps MAME marks as bad\n", mdlGame.badDumps);
	}
	for (int r = 0; r < MDL_REGIONS; r++) {
		if (mdlGame.region[r].data) {
			printf("region %-16s 0x%07x bytes, crc %08x\n", mdlRegionTags[r], mdlGame.region[r].size,
				crc32(0, mdlGame.region[r].data, mdlGame.region[r].size));
		}
	}
	uint32_t sound = 0;
	for (long f = 0; f < frames; f++) {
		mdlRunFrame();
		sound = crc32(sound, mdlAudio, mdlAudioCount * 2 * sizeof(int16_t));
	}
	if (frames > 0) {
		printf("%ld frames: picture %08x, sound %08x\n", frames, crc32(0, mdlVideo, sizeof(mdlVideo)), sound);
	}
	mdlUnload();
	return 0;
}
