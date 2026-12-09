/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// Sega's 315-5881, as MAME 0.289's 315-5881_crypt.cpp has it (BSD-3-Clause; Andreas Naive, Olivier
// Galibert, David Haywood; see LICENSES/BSD-3-Clause-MAME.txt): its tables are theirs, from their
// analysis of the chip.

#include "crypt5881.h"

#include <string.h>

#define BIT(x, n) (((x) >> (n)) & 1)

enum { BUFFER_SIZE = CRYPT5881_BUFFER, LINE_SIZE = CRYPT5881_LINE, FLAG_COMPRESSED = 0x20000, FN1GK = 38, FN2GK = 32 };

struct Sbox {
	uint8_t table[64];
	int inputs[6];   // positions of the inputs bits, -1 means no input except from key
	int outputs[2];  // positions of the output bits
};

static const struct Sbox fn1_sboxes[4][4] = {
	{   // 1st round
		{
			{
				0,3,2,2,1,3,1,2,3,2,1,2,1,2,3,1,3,2,2,0,2,1,3,0,0,3,2,3,2,1,2,0,
				2,3,1,1,2,2,1,1,1,0,2,3,3,0,2,1,1,1,1,1,3,0,3,2,1,0,1,2,0,3,1,3,
			},
			{3,4,5,7,-1,-1},
			{0,4}
		},

		{
			{
				2,2,2,0,3,3,0,1,2,2,3,2,3,0,2,2,1,1,0,3,3,2,0,2,0,1,0,1,2,3,1,1,
				0,1,3,3,1,3,3,1,2,3,2,0,0,0,2,2,0,3,1,3,0,3,2,2,0,3,0,3,1,1,0,2,
			},
			{0,1,2,5,6,7},
			{1,6}
		},

		{
			{
				0,1,3,0,3,1,1,1,1,2,3,1,3,0,2,3,3,2,0,2,1,1,2,1,1,3,1,0,0,2,0,1,
				1,3,1,0,0,3,2,3,2,0,3,3,0,0,0,0,1,2,3,3,2,0,3,2,1,0,0,0,2,2,3,3,
			},
			{0,2,5,6,7,-1},
			{2,3}
		},

		{
			{
				3,2,1,2,1,2,3,2,0,3,2,2,3,1,3,3,0,2,3,0,3,3,2,1,1,1,2,0,2,2,0,1,
				1,3,3,0,0,3,0,3,0,2,1,3,2,1,0,0,0,1,1,2,0,1,0,0,0,1,3,3,2,0,3,3,
			},
			{1,2,3,4,6,7},
			{5,7}
		},
	},
	{   // 2nd round
		{
			{
				3,3,1,2,0,0,2,2,2,1,2,1,3,1,1,3,3,0,0,3,0,3,3,2,1,1,3,2,3,2,1,3,
				2,3,0,1,3,2,0,1,2,1,3,1,2,2,3,3,3,1,2,2,0,3,1,2,2,1,3,0,3,0,1,3,
			},
			{0,1,3,4,5,7},
			{0,4}
		},

		{
			{
				2,0,1,0,0,3,2,0,3,3,1,2,1,3,0,2,0,2,0,0,0,2,3,1,3,1,1,2,3,0,3,0,
				3,0,2,0,0,2,2,1,0,2,3,3,1,3,1,0,1,3,3,0,0,1,3,1,0,2,0,3,2,1,0,1,
			},
			{0,1,3,4,6,-1},
			{1,5}
		},

		{
			{
				2,2,2,3,1,1,0,1,3,3,1,1,2,2,2,0,0,3,2,3,3,0,2,1,2,2,3,0,1,3,0,0,
				3,2,0,3,2,0,1,0,0,1,2,2,3,3,0,2,2,1,3,1,1,1,1,2,0,3,1,0,0,2,3,2,
			},
			{1,2,5,6,7,6},
			{2,7}
		},

		{
			{
				0,1,3,3,3,1,3,3,1,0,2,0,2,0,0,3,1,2,1,3,1,2,3,2,2,0,1,3,0,3,3,3,
				0,0,0,2,1,1,2,3,2,2,3,1,1,2,0,2,0,2,1,3,1,1,3,3,1,1,3,0,2,3,0,0,
			},
			{2,3,4,5,6,7},
			{3,6}
		},
	},
	{   // 3rd round
		{
			{
				0,0,1,0,1,0,0,3,2,0,0,3,0,1,0,2,0,3,0,0,2,0,3,2,2,1,3,2,2,1,1,2,
				0,0,0,3,0,1,1,0,0,2,1,0,3,1,2,2,2,0,3,1,3,0,1,2,2,1,1,1,0,2,3,1,
			},
			{1,2,3,4,5,7},
			{0,5}
		},

		{
			{
				1,2,1,0,3,1,1,2,0,0,2,3,2,3,1,3,2,0,3,2,2,3,1,1,1,1,0,3,2,0,0,1,
				1,0,0,1,3,1,2,3,0,0,2,3,3,0,1,0,0,2,3,0,1,2,0,1,3,3,3,1,2,0,2,1,
			},
			{0,2,4,5,6,7},
			{1,6}
		},

		{
			{
				0,3,0,2,1,2,0,0,1,1,0,0,3,1,1,0,0,3,0,0,2,3,3,2,3,1,2,0,0,2,3,0,
				// unused?
				255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,
			},
			{0,2,4,6,7,-1},
			{2,3}
		},

		{
			{
				0,0,1,0,0,1,0,2,3,3,0,3,3,2,3,0,2,2,2,0,3,2,0,3,1,0,0,3,3,0,0,0,
				2,2,1,0,2,0,3,2,0,0,3,1,3,3,0,0,2,1,1,2,1,0,1,1,0,3,1,2,0,2,0,3,
			},
			{0,1,2,3,6,-1},
			{4,7}
		},
	},
	{   // 4th round
		{
			{
				0,3,3,3,3,3,2,0,0,1,2,0,2,2,2,2,1,1,0,2,2,1,3,2,3,2,0,1,2,3,2,1,
				3,2,2,3,1,0,1,0,0,2,0,1,2,1,2,3,1,2,1,1,2,2,1,0,1,3,2,3,2,0,3,1,
			},
			{0,1,3,4,5,6},
			{0,5}
		},

		{
			{
				0,3,0,0,2,0,3,1,1,1,2,2,2,1,3,1,2,2,1,3,2,2,3,3,0,3,1,0,3,2,0,1,
				3,0,2,0,1,0,2,1,3,3,1,2,2,0,2,3,3,2,3,0,1,1,3,3,0,2,1,3,0,2,2,3,
			},
			{0,1,2,3,5,7},
			{1,7}
		},

		{
			{
				0,1,2,3,3,3,3,1,2,0,2,3,2,1,0,1,2,2,1,2,0,3,2,0,1,1,0,1,3,1,3,1,
				3,1,0,0,1,0,0,0,0,1,2,2,1,1,3,3,1,2,3,3,3,2,3,0,2,2,1,3,3,0,2,0,
			},
			{2,3,4,5,6,7},
			{2,3}
		},

		{
			{
				0,2,1,1,3,2,0,3,1,0,1,0,3,2,1,1,2,2,0,3,1,0,1,2,2,2,3,3,0,0,0,0,
				1,2,1,0,2,1,2,2,2,3,2,3,0,1,3,0,0,1,3,0,0,1,1,0,1,0,0,0,0,2,0,1,
			},
			{0,1,2,4,6,7},
			{4,6}
		},
	},
};


static const struct Sbox fn2_sboxes[4][4] = {
	{   // 1st round
		{
			{
				3,3,0,1,0,1,0,0,0,3,0,0,1,3,1,2,0,3,3,3,2,1,0,1,1,1,2,2,2,3,2,2,
				2,1,3,3,1,3,1,1,0,0,1,2,0,2,2,1,1,2,3,1,2,1,3,1,2,2,0,1,3,0,2,2,
			},
			{1,3,4,5,6,7},
			{0,7}
		},

		{
			{
				0,1,3,0,1,1,2,3,2,0,0,3,2,1,3,1,3,3,0,0,1,0,0,3,0,3,3,2,3,2,0,1,
				3,2,3,2,2,1,3,1,1,1,0,3,3,2,2,1,1,2,0,2,0,1,1,0,1,0,1,1,2,0,3,0,
			},
			{0,3,5,6,5,0},
			{1,2}
		},

		{
			{
				0,2,2,1,0,1,2,1,2,0,1,2,3,3,0,1,3,1,1,2,1,2,1,3,3,2,3,3,2,1,0,1,
				0,1,0,2,0,1,1,3,2,0,3,2,1,1,1,3,2,3,0,2,3,0,2,2,1,3,0,1,1,2,2,2,
			},
			{0,2,3,4,7,-1},
			{3,4}
		},

		{
			{
				2,3,1,3,2,0,1,2,0,0,3,3,3,3,3,1,2,0,2,1,2,3,0,2,0,1,0,3,0,2,1,0,
				2,3,0,1,3,0,3,2,3,1,2,0,3,1,1,2,0,3,0,0,2,0,2,1,2,2,3,2,1,2,3,1,
			},
			{1,2,5,6,-1,-1},
			{5,6}
		},
	},
	{   // 2nd round
		{
			{
				2,3,1,3,1,0,3,3,3,2,3,3,2,0,0,3,2,3,0,3,1,1,2,3,1,1,2,2,0,1,0,0,
				2,1,0,1,2,0,1,2,0,3,1,1,2,3,1,2,0,2,0,1,3,0,1,0,2,2,3,0,3,2,3,0,
			},
			{0,1,4,5,6,7},
			{0,7}
		},

		{
			{
				0,2,2,0,2,2,0,3,2,3,2,1,3,2,3,3,1,1,0,0,3,0,2,1,1,3,3,2,3,2,0,1,
				1,2,3,0,1,0,3,0,3,1,0,2,1,2,0,3,2,3,1,2,2,0,3,2,3,0,0,1,2,3,3,3,
			},
			{0,2,3,6,7,-1},
			{1,5}
		},

		{
			{
				1,0,3,0,0,1,2,1,0,0,1,0,0,0,2,3,2,2,0,2,0,1,3,0,2,0,1,3,2,3,0,1,
				1,2,2,2,1,3,0,3,0,1,1,0,3,2,3,3,2,0,0,3,1,2,1,3,3,2,1,0,2,1,2,3,
			},
			{2,3,4,6,7,2},
			{2,3}
		},

		{
			{
				2,3,1,3,1,1,2,3,3,1,1,0,1,0,2,3,2,1,0,0,2,2,0,1,0,2,2,2,0,2,1,0,
				3,1,2,3,1,3,0,2,1,0,1,0,0,1,2,2,3,2,3,1,3,2,1,1,2,0,2,1,3,3,1,0,
			},
			{1,2,3,4,5,6},
			{4,6}
		},
	},
	{   // 3rd round
		{
			{
				0,3,0,1,3,0,0,2,1,0,1,3,2,2,2,0,3,3,3,0,2,2,0,3,0,0,2,3,0,3,2,1,
				3,3,0,3,0,2,3,3,1,1,1,0,2,2,1,1,3,0,3,1,2,0,2,0,0,0,3,2,1,1,0,0,
			},
			{1,4,5,6,7,5},
			{0,5}
		},

		{
			{
				0,3,0,1,3,0,3,1,3,2,2,2,3,0,3,2,2,1,2,2,0,3,2,2,0,0,2,1,1,3,2,3,
				2,3,3,1,2,0,1,2,2,1,0,0,0,0,2,3,1,2,0,3,1,3,1,2,3,2,1,0,3,0,0,2,
			},
			{0,2,3,4,6,7},
			{1,7}
		},

		{
			{
				2,2,0,3,0,3,1,0,1,1,2,3,2,3,1,0,0,0,3,2,2,0,2,3,1,3,2,0,3,3,1,3,
				// unused?
				255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,
			},
			{1,2,4,7,2,-1},
			{2,4}
		},

		{
			{
				0,2,3,1,3,1,1,0,0,1,3,0,2,1,3,3,2,0,2,1,1,2,3,3,0,0,0,2,0,2,3,0,
				3,3,3,3,2,3,3,2,3,0,1,0,2,3,3,2,0,1,3,1,0,1,2,3,3,0,2,0,3,0,3,3,
			},
			{0,1,2,3,5,7},
			{3,6}
		},
	},
	{   // 4th round
		{
			{
				0,1,1,0,0,1,0,2,3,3,0,1,2,3,0,2,1,0,3,3,2,0,3,0,0,2,1,0,1,0,1,3,
				0,3,3,1,2,0,3,0,1,3,2,0,3,3,1,3,0,2,3,3,2,1,1,2,2,1,2,1,2,0,1,1,
			},
			{0,1,2,4,7,-1},
			{0,5}
		},

		{
			{
				2,0,0,2,3,0,2,3,3,1,1,1,2,1,1,0,0,2,1,0,0,3,1,0,0,3,3,0,1,0,1,2,
				0,2,0,2,0,1,2,3,2,1,1,0,3,3,3,3,3,3,1,0,3,0,0,2,0,3,2,0,2,2,0,1,
			},
			{0,1,3,5,6,-1},
			{1,3}
		},

		{
			{
				0,1,1,2,1,3,1,1,0,0,3,1,1,1,2,0,3,2,0,1,1,2,3,3,3,0,3,0,0,2,0,3,
				3,2,0,0,3,2,3,1,2,3,0,3,2,0,1,2,2,2,0,2,0,1,2,2,3,1,2,2,1,1,1,1,
			},
			{0,2,3,4,5,7},
			{2,7}
		},

		{
			{
				0,1,2,0,3,3,0,3,2,1,3,3,0,3,1,1,3,2,3,2,3,0,0,0,3,0,2,2,3,2,2,3,
				2,2,3,1,2,3,1,2,0,3,0,2,3,1,0,0,3,2,1,2,1,2,1,3,1,0,2,3,3,1,3,2,
			},
			{2,3,4,5,6,7},
			{4,6}
		},
	},
};

static const int fn1_game_key_scheduling[38][2] = {
	{1,29},  {1,71},  {2,4},   {2,54},  {3,8},   {4,56},  {4,73},  {5,11},
	{6,51},  {7,92},  {8,89},  {9,9},   {9,39},  {9,58},  {10,90}, {11,6},
	{12,64}, {13,49}, {14,44}, {15,40}, {16,69}, {17,15}, {18,23}, {18,43},
	{19,82}, {20,81}, {21,32}, {22,5},  {23,66}, {24,13}, {24,45}, {25,12},
	{25,35}, {26,61}, {27,10}, {27,59}, {28,25}, {29,86}
};

static const int fn2_game_key_scheduling[32][2] = {
	{0,0},   {1,3},   {2,11},  {3,20},  {4,22},  {5,23},  {6,29},  {7,38},
	{8,39},  {9,55},  {9,86},  {9,87},  {10,50}, {11,57}, {12,59}, {13,61},
	{14,63}, {15,67}, {16,72}, {17,83}, {18,88}, {19,94}, {20,35}, {21,17},
	{22,6},  {23,85}, {24,16}, {25,25}, {26,92}, {27,47}, {28,28}, {29,90}
};

static const int fn1_sequence_key_scheduling[20][2] = {
	{0,52},  {1,34},  {2,17},  {3,36}, {4,84},  {4,88},  {5,57},  {6,48},
	{6,68},  {7,76},  {8,83},  {9,30}, {10,22}, {10,41}, {11,38}, {12,55},
	{13,74}, {14,19}, {14,80}, {15,26}
};

static const int fn2_sequence_key_scheduling[16] = {77,34,8,42,36,27,69,66,13,9,79,31,49,7,24,64};

static const int fn2_middle_result_scheduling[16] = {1,10,44,68,74,78,81,95,2,4,30,40,41,51,53,58};

static const uint8_t trees[9][2][32] = {
	{
		{0x01,0x10,0x0f,0x05,0xc4,0x13,0x87,0x0a,0xcc,0x81,0xce,0x0c,0x86,0x0e,0x84,0xc2,
			0x11,0xc1,0xc3,0xcf,0x15,0xc8,0xcd,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,},
		{0xc7,0x02,0x03,0x04,0x80,0x06,0x07,0x08,0x09,0xc9,0x0b,0x0d,0x82,0x83,0x85,0xc0,
			0x12,0xc6,0xc5,0x14,0x16,0xca,0xcb,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,},
	},
	{
		{0x02,0x80,0x05,0x04,0x81,0x10,0x15,0x82,0x09,0x83,0x0b,0x0c,0x0d,0xdc,0x0f,0xde,
			0x1c,0xcf,0xc5,0xdd,0x86,0x16,0x87,0x18,0x19,0x1a,0xda,0xca,0xc9,0x1e,0xce,0xff,},
		{0x01,0x17,0x03,0x0a,0x08,0x06,0x07,0xc2,0xd9,0xc4,0xd8,0xc8,0x0e,0x84,0xcb,0x85,
			0x11,0x12,0x13,0x14,0xcd,0x1b,0xdb,0xc7,0xc0,0xc1,0x1d,0xdf,0xc3,0xc6,0xcc,0xff,},
	},
	{
		{0xc6,0x80,0x03,0x0b,0x05,0x07,0x82,0x08,0x15,0xdc,0xdd,0x0c,0xd9,0xc2,0x14,0x10,
			0x85,0x86,0x18,0x16,0xc5,0xc4,0xc8,0xc9,0xc0,0xcc,0xff,0xff,0xff,0xff,0xff,0xff,},
		{0x01,0x02,0x12,0x04,0x81,0x06,0x83,0xc3,0x09,0x0a,0x84,0x11,0x0d,0x0e,0x0f,0x19,
			0xca,0xc1,0x13,0xd8,0xda,0xdb,0x17,0xde,0xcd,0xcb,0xff,0xff,0xff,0xff,0xff,0xff,},
	},
	{
		{0x01,0x80,0x0d,0x04,0x05,0x15,0x83,0x08,0xd9,0x10,0x0b,0x0c,0x84,0x0e,0xc0,0x14,
			0x12,0xcb,0x13,0xca,0xc8,0xc2,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,},
		{0xc5,0x02,0x03,0x07,0x81,0x06,0x82,0xcc,0x09,0x0a,0xc9,0x11,0xc4,0x0f,0x85,0xd8,
			0xda,0xdb,0xc3,0xdc,0xdd,0xc1,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,},
	},
	{
		{0x01,0x80,0x06,0x0c,0x05,0x81,0xd8,0x84,0x09,0xdc,0x0b,0x0f,0x0d,0x0e,0x10,0xdb,
			0x11,0xca,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,},
		{0xc4,0x02,0x03,0x04,0xcb,0x0a,0x07,0x08,0xd9,0x82,0xc8,0x83,0xc0,0xc1,0xda,0xc2,
			0xc9,0xc3,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,},
	},
	{
		{0x01,0x02,0x06,0x0a,0x83,0x0b,0x07,0x08,0x09,0x82,0xd8,0x0c,0xd9,0xda,0xff,0xff,
			0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,},
		{0xc3,0x80,0x03,0x04,0x05,0x81,0xca,0xc8,0xdb,0xc9,0xc0,0xc1,0x0d,0xc2,0xff,0xff,
			0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,},
	},
	{
		{0x01,0x02,0x03,0x04,0x81,0x07,0x08,0xd8,0xda,0xd9,0xff,0xff,0xff,0xff,0xff,0xff,
			0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,},
		{0xc2,0x80,0x05,0xc9,0xc8,0x06,0x82,0xc0,0x09,0xc1,0xff,0xff,0xff,0xff,0xff,0xff,
			0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,},
	},
	{
		{0x01,0x80,0x04,0xc8,0xc0,0xd9,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
			0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,},
		{0xc1,0x02,0x03,0x81,0x05,0xd8,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
			0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,},
	},
	{
		{0x01,0xd8,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
			0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,},
		{0xc0,0x80,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,
			0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,},
	},
};


static int bitswap16(int v, const int b[16]) {
	int r = 0;
	for (int i = 0; i < 16; i++) {
		r |= BIT(v, b[i]) << (15 - i);
	}
	return r;
}

static int feistel(int input, const struct Sbox* sboxes, uint32_t subkeys) {
	int result = 0;
	for (int m = 0; m < 4; ++m) {
		int aux = 0;
		for (int k = 0; k < 6; ++k) {
			if (sboxes[m].inputs[k] != -1) {
				aux |= BIT(input, sboxes[m].inputs[k]) << k;
			}
		}
		aux = sboxes[m].table[(aux ^ subkeys) & 0x3f];
		for (int k = 0; k < 2; ++k) {
			result |= BIT(aux, k) << sboxes[m].outputs[k];
		}
		subkeys >>= 6;
	}
	return result;
}

static void schedule(uint32_t* subkeys, int position) {
	subkeys[position / 24] ^= 1u << (position % 24);
}

static uint16_t blockDecrypt(uint32_t gameKey, uint16_t sequenceKey, uint16_t counter, uint16_t data) {
	uint32_t fn1[4] = {0}, fn2[4] = {0};
	for (int j = 0; j < FN1GK; ++j) {
		if (BIT(gameKey, fn1_game_key_scheduling[j][0])) {
			schedule(fn1, fn1_game_key_scheduling[j][1]);
		}
	}
	for (int j = 0; j < FN2GK; ++j) {
		if (BIT(gameKey, fn2_game_key_scheduling[j][0])) {
			schedule(fn2, fn2_game_key_scheduling[j][1]);
		}
	}
	for (int j = 0; j < 20; ++j) {
		if (BIT(sequenceKey, fn1_sequence_key_scheduling[j][0])) {
			schedule(fn1, fn1_sequence_key_scheduling[j][1]);
		}
	}
	for (int j = 0; j < 16; ++j) {
		if (BIT(sequenceKey, j)) {
			schedule(fn2, fn2_sequence_key_scheduling[j]);
		}
	}
	static const int swapCounter[16] = {5, 12, 14, 13, 9, 3, 6, 4, 8, 1, 15, 11, 0, 7, 10, 2};
	static const int swapData[16] = {14, 3, 8, 12, 13, 7, 15, 4, 6, 2, 9, 5, 11, 0, 1, 10};
	static const int swapOut[16] = {15, 7, 6, 14, 13, 12, 5, 4, 3, 2, 11, 10, 9, 1, 0, 8};
	int aux = bitswap16(counter, swapCounter);
	int B = aux >> 8;
	int A = (aux & 0xff) ^ feistel(B, fn1_sboxes[0], fn1[0]);
	B ^= feistel(A, fn1_sboxes[1], fn1[1]);
	A ^= feistel(B, fn1_sboxes[2], fn1[2]);
	B ^= feistel(A, fn1_sboxes[3], fn1[3]);
	int const middle = (B << 8) | A;
	for (int j = 0; j < 16; ++j) {
		if (BIT(middle, j)) {
			schedule(fn2, fn2_middle_result_scheduling[j]);
		}
	}
	aux = bitswap16(data, swapData);
	B = aux >> 8;
	A = (aux & 0xff) ^ feistel(B, fn2_sboxes[0], fn2[0]);
	B ^= feistel(A, fn2_sboxes[1], fn2[1]);
	A ^= feistel(B, fn2_sboxes[2], fn2[2]);
	B ^= feistel(A, fn2_sboxes[3], fn2[3]);
	return (uint16_t) bitswap16((B << 8) | A, swapOut);
}

static uint16_t getDecrypted16(struct Crypt5881* c, uint32_t key, Crypt5881Read read) {
	uint16_t const enc = read(c->address);
	uint16_t const dec = blockDecrypt(key, c->subkey, (uint16_t) c->address, enc);
	uint16_t const res = (uint16_t) ((dec & 3) | (c->decHist & 0xfffc));
	c->decHist = dec;
	c->address++;
	return res;
}

static void encStart(struct Crypt5881* c, uint32_t key, Crypt5881Read read) {
	c->blockPos = 0;
	c->doneCompression = 0;
	c->bufferPos = BUFFER_SIZE;
	if (c->bufferBit2 < 14) {
		// (MAME: remaining bits in the decompression buffer are used before the next word)
		c->decHeader = (uint32_t) (c->buffer2a & 0x0003) << 16;
	} else {
		c->decHist = 0;
		c->decHeader = (uint32_t) getDecrypted16(c, key, read) << 16;
	}
	c->decHeader |= getDecrypted16(c, key, read);
	// The header's low bits are two values whose product is the block's length; bit 17 marks a
	// compressed one, whose lines are the first value long.
	c->blockNumLines = (int32_t) (c->decHeader & 0xff) + 1;
	int32_t const blocky = (int32_t) ((c->decHeader & 0x1ff00) >> 8) + 1;
	c->blockSize = c->blockNumLines * blocky;
	if (c->decHeader & FLAG_COMPRESSED) {
		c->lineSize = blocky;
		c->linePos = c->lineSize;
		c->bufferBit = 7;
		c->bufferBit2 = 15;
	}
	c->ready = true;
}

static void encFill(struct Crypt5881* c, uint32_t key, Crypt5881Read read) {
	for (int i = 0; i != BUFFER_SIZE; i += 2) {
		uint16_t const val = getDecrypted16(c, key, read);
		c->buffer[i] = (uint8_t) val;
		c->buffer[i + 1] = (uint8_t) (val >> 8);
		c->blockPos += 2;
		if (!(c->decHeader & FLAG_COMPRESSED) && c->blockPos == c->blockSize) {
			encStart(c, key, read);
		}
	}
	c->bufferPos = 0;
}

static int compressedBit(struct Crypt5881* c, uint32_t key, Crypt5881Read read) {
	if (c->bufferBit2 == 15) {
		c->bufferBit2 = 0;
		c->buffer2a = getDecrypted16(c, key, read);
		c->buffer2[0] = (uint8_t) c->buffer2a;
		c->buffer2[1] = (uint8_t) (c->buffer2a >> 8);
		c->bufferPos = 0;
	} else {
		c->bufferBit2++;
	}
	int const res = (c->buffer2[(c->bufferPos & 1) ^ 1] >> c->bufferBit) & 1;
	if (--c->bufferBit == -1) {
		c->bufferBit = 7;
		c->bufferPos++;
	}
	return res;
}

static void lineFill(struct Crypt5881* c, uint32_t key, Crypt5881Read read) {
	uint8_t* lp = c->line[c->lineCur];
	uint8_t* lc = c->line[c->lineCur ^ 1];
	c->lineCur ^= 1;
	c->linePos = 0;
	int32_t const size = c->lineSize;
	for (int32_t i = 0; i != size;) {
		// vlc 0: start of line; 1: interior of line; 2-9: 7-1 bytes from end of line
		int const slot = i ? i < size - 7 ? 1 : (i & 7) + 1 : 0;
		uint32_t tmp = 0;
		while (!(tmp & 0x80)) {
			tmp = trees[slot][compressedBit(c, key, read)][tmp];
		}
		if (tmp != 0xff) {
			int const count = (tmp & 7) + 1;
			if (tmp & 0x40) {
				// Copied from the previous line
				static const int offsets[4] = {0, 1, 0, -1};
				int const offset = offsets[(tmp & 0x18) >> 3];
				for (int j = 0; j != count; j++) {
					lc[i ^ 1] = lp[((i + offset) % size) ^ 1];
					i++;
				}
			} else {
				// A byte from the stream, count times
				uint8_t byte = 0;
				for (int b = 0; b < 8; b++) {
					byte = (uint8_t) (byte << 1 | compressedBit(c, key, read));
				}
				for (int j = 0; j != count; j++) {
					lc[(i++) ^ 1] = byte;
				}
			}
		}
	}
	c->blockPos++;
	if (c->blockNumLines == c->blockPos) {
		c->doneCompression = 1;
	}
}

static uint16_t doDecrypt(struct Crypt5881* c, uint32_t key, Crypt5881Read read) {
	if (!c->ready) {
		encStart(c, key, read);
	}
	const uint8_t* base;
	if (c->decHeader & FLAG_COMPRESSED) {
		if (c->linePos == c->lineSize) {
			if (c->doneCompression == 1) {
				encStart(c, key, read);
			}
			lineFill(c, key, read);
		}
		base = c->line[c->lineCur] + c->linePos;
		c->linePos += 2;
	} else {
		if (c->bufferPos == BUFFER_SIZE) {
			encFill(c, key, read);
		}
		base = c->buffer + c->bufferPos;
		c->bufferPos += 2;
	}
	return (uint16_t) (base[0] << 8 | base[1]);
}

void crypt5881Reset(struct Crypt5881* c) {
	memset(c, 0, sizeof(*c));
}

void crypt5881Write(struct Crypt5881* c, int offset, uint16_t data) {
	switch (offset) {
	case 0x8:  // the address's low half
		c->address = (c->address & 0xffff0000) | data;
		c->ready = false;
		c->firstRead = true;
		break;
	case 0xa:  // its high half: MAME takes it as 0, always
		c->address &= 0x0000ffff;
		c->ready = false;
		c->bufferBit = 7;
		c->bufferBit2 = 15;
		c->firstRead = true;
		break;
	case 0xc:  // the subkey
		c->subkey = data;
		c->ready = false;
		break;
	}
}

uint16_t crypt5881Read(struct Crypt5881* c, int offset, uint32_t key, Crypt5881Read read) {
	if (offset != 0xe) {
		return 0;  // the status: never busy
	}
	uint16_t v = 0;
	if (c->firstRead) {
		c->firstRead = false;  // (MAME: a dummy word before the stream, 0)
	} else {
		v = doDecrypt(c, key, read);
	}
	return (uint16_t) (v >> 8 | v << 8);  // for a little-endian processor
}
