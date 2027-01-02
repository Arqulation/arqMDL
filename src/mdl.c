/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "mdl.h"
#include "driveboard.h"

#include "model1.h"
#include "model2.h"
#include "model3.h"
#include "model3real3d.h"
#include "namco21.h"
#include "model1io.h"
#include "model1snd.h"
#include "model2snd.h"

#include <stdio.h>
#include <string.h>

uint32_t mdlVideo[MDL_VIDEO_WIDTH * MDL_VIDEO_HEIGHT];
int16_t mdlAudio[2 * 1024];
unsigned mdlAudioCount;
struct MdlGame mdlGame;
struct MdlPad mdlPads[MDL_PADS];
struct MdlBinding mdlBindings[MDL_BINDINGS_MAX];
unsigned mdlBindingCount;

// The frontend's own state: the frame count, the fraction of a sample the frames have left over when
// they are silent, and a gearbox's gear (MAME's m_gearsel: 0 neutral, then 1 to 4) with the gear
// buttons held at the last frame.
static struct {
	uint64_t frames;
	double audioCarry;
	uint8_t gear, gearHeld;
} state;

// A save state: this header, the frontend's state, then the board's (model1StateSave). A state loads
// only into the build and the set that saved it.
enum { STATE_VERSION = 6 };
struct StateHeader {
	char magic[4];      // "AMDL"
	uint32_t version;   // STATE_VERSION
	uint32_t set;       // the set's name, as a CRC-32
	uint32_t ownSize;   // sizeof(state)
};

static bool model1(void) {
	return mdlGame.set && mdlGame.set->board == MDL_MODEL1;
}

static bool model2(void) {
	return mdlGame.set && (mdlGame.set->board == MDL_MODEL2O || mdlGame.set->board == MDL_MODEL2A ||
		mdlGame.set->board == MDL_MODEL2B || mdlGame.set->board == MDL_MODEL2C);
}

static bool model3(void) {
	return mdlGame.set && mdlGame.set->board >= MDL_MODEL3_10 && mdlGame.set->board <= MDL_MODEL3_21;
}

static bool namco21(void) {
	return mdlGame.set && mdlGame.set->board == MDL_NAMCO21;
}

// ---- What is kept with the power off

static uint8_t saveData[M1_NVRAM_BYTES > M3_NVRAM_BYTES ? M1_NVRAM_BYTES : M3_NVRAM_BYTES];
_Static_assert(sizeof(saveData) >= N21_NVRAM_BYTES, "System 21's EEPROM doesn't fit");
static bool saveIn;  // saveData goes into the board before the next frame

size_t mdlSaveSize(void) {
	return model1() ? M1_NVRAM_BYTES : model2() ? M2_NVRAM_BYTES : model3() ? M3_NVRAM_BYTES :
		namco21() ? N21_NVRAM_BYTES : 0;
}

uint8_t* mdlSaveData(void) {
	return model1() || model2() || model3() || namco21() ? saveData : NULL;
}

// ---- Controls

static const char* const buttonNames[] = {
	"Button 1", "Button 2", "Button 3", "Button 4", "Button 5", "Button 6", "Button 7", "Button 8",
	"Button 9", "Button 10", "Button 11", "Button 12", "Button 13", "Button 14", "Button 15", "Button 16",
};

static const struct MdlControl* controlsOf(const struct MdlSet* set) {
	return &mdlControls[set->firstControl];
}

// Puts each of the set's controls on the pads (mdl.h says where).
static void bindControls(void) {
	const struct MdlSet* set = mdlGame.set;
	const struct MdlControl* c = controlsOf(set);
	mdlBindingCount = set->controls < MDL_BINDINGS_MAX ? set->controls : MDL_BINDINGS_MAX;
	for (unsigned i = 0; i < mdlBindingCount; i++) {
		mdlBindings[i] = (struct MdlBinding) {MDL_UNBOUND, 0, NULL};
	}
	for (int pad = 0; pad < MDL_PADS; pad++) {
		// The buttons left to each player: the triggers less those a pedal has, and the face buttons when a
		// second stick (twin sticks' right one) is on them.
		uint8_t left[] = {MDL_PAD_B, MDL_PAD_A, MDL_PAD_Y, MDL_PAD_X, MDL_PAD_L, MDL_PAD_R, MDL_PAD_L2, MDL_PAD_R2};
		unsigned leftCount = 0;
		for (unsigned f = 0; f < sizeof(left); f++) {
			bool taken = false;
			for (unsigned i = 0; i < mdlBindingCount; i++) {
				taken |= c[i].player == pad + 1 && ((c[i].kind == MDL_CTL_PEDAL && left[f] == MDL_PAD_R2) ||
					(c[i].kind == MDL_CTL_PEDAL2 && left[f] == MDL_PAD_L2) ||
					(c[i].kind == MDL_CTL_GEAR_DOWN && left[f] == MDL_PAD_L) ||
					(c[i].kind == MDL_CTL_GEAR_UP && left[f] == MDL_PAD_R) ||
					(c[i].kind >= MDL_CTL_UP2 && c[i].kind <= MDL_CTL_RIGHT2 && f < 4));
			}
			if (!taken) {
				left[leftCount++] = left[f];
			}
		}
		// The player's buttons in MAME's order, on what is left.
		unsigned next = 0;
		for (unsigned number = 1; number <= 16; number++) {
			for (unsigned i = 0; i < mdlBindingCount; i++) {
				if (c[i].kind == MDL_CTL_BUTTON && c[i].player == pad + 1 && c[i].number == number) {
					mdlBindings[i] = (struct MdlBinding) {next < leftCount ? (uint8_t) pad : MDL_UNBOUND,
						next < leftCount ? left[next] : 0, c[i].name ? c[i].name : buttonNames[number - 1]};
					next++;
				}
			}
		}
		// A third pedal on the next of them, pushed all the way while it is held.
		for (unsigned i = 0; i < mdlBindingCount; i++) {
			if (c[i].kind == MDL_CTL_PEDAL3 && c[i].player == pad + 1) {
				mdlBindings[i] = (struct MdlBinding) {next < leftCount ? (uint8_t) pad : MDL_UNBOUND,
					next < leftCount ? left[next] : 0, c[i].name ? c[i].name : "Pedal 3"};
				next++;
			}
		}
	}
	for (unsigned i = 0; i < mdlBindingCount; i++) {
		struct MdlBinding* b = &mdlBindings[i];
		static const struct {
			uint8_t id;
			const char* name;
		} fixed[] = {
			[MDL_CTL_COIN] = {MDL_PAD_SELECT, "Coin"},
			[MDL_CTL_START] = {MDL_PAD_START, "Start"},
			[MDL_CTL_TEST] = {MDL_PAD_R3, "Test"},
			[MDL_CTL_SERVICE] = {MDL_PAD_L3, "Service"},
			[MDL_CTL_UP] = {MDL_PAD_UP, "Up"},
			[MDL_CTL_DOWN] = {MDL_PAD_DOWN, "Down"},
			[MDL_CTL_LEFT] = {MDL_PAD_LEFT, "Left"},
			[MDL_CTL_RIGHT] = {MDL_PAD_RIGHT, "Right"},
			[MDL_CTL_STICK_X] = {MDL_PAD_STICK_X, "Stick Left/Right"},
			[MDL_CTL_STICK_Y] = {MDL_PAD_STICK_Y, "Stick Up/Down"},
			[MDL_CTL_PADDLE] = {MDL_PAD_STICK_X, "Paddle"},
			[MDL_CTL_PEDAL] = {MDL_PAD_R2, "Pedal"},
			[MDL_CTL_PEDAL2] = {MDL_PAD_L2, "Pedal 2"},
			[MDL_CTL_GUN_X] = {MDL_PAD_STICK_X, "Gun Left/Right"},
			[MDL_CTL_GUN_Y] = {MDL_PAD_STICK_Y, "Gun Up/Down"},
			[MDL_CTL_GEAR_DOWN] = {MDL_PAD_L, "Gear Down"},
			[MDL_CTL_GEAR_UP] = {MDL_PAD_R, "Gear Up"},
			[MDL_CTL_UP2] = {MDL_PAD_X, "Right Stick Up"},
			[MDL_CTL_DOWN2] = {MDL_PAD_B, "Right Stick Down"},
			[MDL_CTL_LEFT2] = {MDL_PAD_Y, "Right Stick Left"},
			[MDL_CTL_RIGHT2] = {MDL_PAD_A, "Right Stick Right"},
			[MDL_CTL_PADDLE_V] = {MDL_PAD_RSTICK_Y, "Paddle Up/Down"},
		};
		if (c[i].kind == MDL_CTL_BUTTON || c[i].kind == MDL_CTL_PEDAL3) {
			continue;
		}
		unsigned const pad = c[i].kind == MDL_CTL_TEST ? 0 : c[i].player - 1u;
		*b = (struct MdlBinding) {pad < MDL_PADS ? (uint8_t) pad : MDL_UNBOUND, fixed[c[i].kind].id,
			c[i].name ? c[i].name : fixed[c[i].kind].name};
		// A paddle beside a stick (a rod's cabinet, whose joystick MAME has as two paddles) goes on the
		// right stick, as a vertical paddle does.
		if (c[i].kind == MDL_CTL_PADDLE) {
			for (unsigned j = 0; j < mdlBindingCount; j++) {
				if (c[j].kind == MDL_CTL_STICK_X && c[j].player == c[i].player) {
					b->id = MDL_PAD_RSTICK_X;
					b->name = c[i].name ? c[i].name : "Paddle Left/Right";
				}
			}
		}
	}
	// The headset's look, which MAME has as two analog controls of its own (not the I/O board's), on the
	// first pad's right stick.
	if ((set->features & MDL_TRACKER) && mdlBindingCount + 2 <= MDL_BINDINGS_MAX) {
		mdlBindings[mdlBindingCount++] = (struct MdlBinding) {0, MDL_PAD_RSTICK_X, "Look Left/Right"};
		mdlBindings[mdlBindingCount++] = (struct MdlBinding) {0, MDL_PAD_RSTICK_Y, "Look Up/Down"};
	}
}

// An analog control's value for a stick's axis (-32768 to 32767) or a trigger (0 to 32767), as MAME
// scales one: a stick's halves each side of its default, a pedal from the bottom of its range.
static uint8_t analogValue(const struct MdlControl* c, int32_t v) {
	int32_t const low = c->low, high = c->high, center = c->center;
	if (c->kind == MDL_CTL_PEDAL || c->kind == MDL_CTL_PEDAL2 || c->kind == MDL_CTL_PEDAL3) {
		int32_t const value = low + ((high - low) * v + 16383) / 32767;
		return (uint8_t) (c->reverse ? low + high - value : value);
	}
	if (c->reverse) {
		v = v == -32768 ? 32767 : -v;
	}
	return (uint8_t) (v < 0 ? center - ((center - low) * -v + 16384) / 32768 : center + ((high - center) * v + 16383) / 32767);
}

// A light gun's axis from a stick's (-32768 to 32767, the screen's edges for a light gun): straight
// across its range, as MAME's crosshair is, and MAME's default at rest.
static uint16_t gunValue(const struct MdlControl* c, int32_t v) {
	if (!v) {
		return c->center;
	}
	return (uint16_t) (c->low + ((int32_t) (c->high - c->low) * (v + 32768) + 32767) / 65535);
}

// MAME's gearbox read: the bits for neutral and gears 1 to 4.
static const uint8_t gearBits[5] = {0, 2, 1, 6, 5};

// The headset's look, each axis 0x00 to 0xff and 0x80 ahead, as MAME's stick controls for it (left and up
// low).
static const struct MdlControl headsetAxis = {.kind = MDL_CTL_STICK_X, .low = 0x00, .high = 0xff, .center = 0x80};

// Where an analog control's value goes.
static uint8_t* analogInput(struct Model1IoInputs* in, uint8_t input) {
	return input >= MDL_INPUT_DIGITAL ? &in->digital[input - MDL_INPUT_DIGITAL] :
		input == MDL_INPUT_THROTTLE ? &in->throttle : &in->analog[input];
}

// The pads, read into what the I/O board reads.
static void applyPads(void) {
	const struct MdlSet* set = mdlGame.set;
	const struct MdlControl* c = controlsOf(set);
	struct Model1IoInputs* in = &model1ioInputs;
	memcpy(in->digital, set->digital, sizeof(in->digital));
	memcpy(in->analog, set->analog, sizeof(in->analog));
	uint8_t gearHeld = 0;
	for (unsigned i = 0; i < set->controls; i++) {
		if (c[i].input == MDL_INPUT_THROTTLE) {
			in->throttle = c[i].center;
		}
		if (c[i].kind == MDL_CTL_GUN_X || c[i].kind == MDL_CTL_GUN_Y) {
			in->gun[c[i].input] = c[i].center;
			in->gunLow[c[i].input] = c[i].low;
			in->gunHigh[c[i].input] = c[i].high;
		}
	}
	model1Headset[0] = model1Headset[1] = headsetAxis.center;
	for (unsigned i = 0; i < mdlBindingCount; i++) {
		struct MdlBinding const* b = &mdlBindings[i];
		if (b->pad == MDL_UNBOUND) {
			continue;
		}
		struct MdlPad const* pad = &mdlPads[b->pad];
		if (i >= set->controls && (b->id == MDL_PAD_RSTICK_X || b->id == MDL_PAD_RSTICK_Y)) {
			// The headset's (after the set's controls: no entry in c).
			bool const x = b->id == MDL_PAD_RSTICK_X;
			model1Headset[x ? 0 : 1] = analogValue(&headsetAxis, x ? pad->rx : pad->ry);
			continue;
		}
		int32_t v;
		if (c[i].kind == MDL_CTL_GUN_X || c[i].kind == MDL_CTL_GUN_Y) {
			in->gun[c[i].input] = gunValue(&c[i], b->id == MDL_PAD_STICK_X ? pad->x : pad->y);
			continue;
		}
		if (c[i].kind == MDL_CTL_PEDAL3) {
			*analogInput(in, c[i].input) = analogValue(&c[i], pad->buttons >> b->id & 1 ? 32767 : 0);
			continue;
		}
		if (c[i].kind == MDL_CTL_GEAR_DOWN || c[i].kind == MDL_CTL_GEAR_UP) {
			gearHeld |= (uint8_t) ((pad->buttons >> b->id & 1) << (c[i].kind == MDL_CTL_GEAR_UP));
			continue;
		}
		switch (b->id) {
		case MDL_PAD_STICK_X:
		case MDL_PAD_STICK_Y: {
			// The d-pad pushes the stick all the way where the stick is at rest.
			bool const x = b->id == MDL_PAD_STICK_X;
			v = x ? pad->x : pad->y;
			if (!v && pad->buttons >> (x ? MDL_PAD_LEFT : MDL_PAD_UP) & 1) {
				v = -32768;
			} else if (!v && pad->buttons >> (x ? MDL_PAD_RIGHT : MDL_PAD_DOWN) & 1) {
				v = 32767;
			}
			*analogInput(in, c[i].input) = analogValue(&c[i], v);
			continue;
		}
		case MDL_PAD_RSTICK_X:
		case MDL_PAD_RSTICK_Y:
			// A control on the right stick (a vertical paddle).
			*analogInput(in, c[i].input) = analogValue(&c[i], b->id == MDL_PAD_RSTICK_X ? pad->rx : pad->ry);
			continue;
		case MDL_PAD_L2:
		case MDL_PAD_R2:
			if (c[i].kind == MDL_CTL_PEDAL || c[i].kind == MDL_CTL_PEDAL2) {
				v = b->id == MDL_PAD_L2 ? pad->l2 : pad->r2;
				if (!v && pad->buttons >> b->id & 1) {
					v = 32767;
				}
				*analogInput(in, c[i].input) = analogValue(&c[i], v < 0 ? 0 : v);
				continue;
			}
			break;
		}
		// A second stick's direction: its face button, or the right analog stick pushed past half way.
		bool pressed = pad->buttons >> b->id & 1;
		switch (c[i].kind) {
		case MDL_CTL_UP2:
			pressed |= pad->ry < -16384;
			break;
		case MDL_CTL_DOWN2:
			pressed |= pad->ry > 16384;
			break;
		case MDL_CTL_LEFT2:
			pressed |= pad->rx < -16384;
			break;
		case MDL_CTL_RIGHT2:
			pressed |= pad->rx > 16384;
			break;
		}
		if (pressed) {
			uint8_t const mask = (uint8_t) (1u << c[i].bit);
			in->digital[c[i].input] = (uint8_t) ((in->digital[c[i].input] & ~mask) | (c[i].on ? mask : 0));
		}
	}
	// A gearbox: a press of Gear Up or Gear Down moves a gear (neutral is below the first), and its bits
	// go where MAME's gearbox read puts them.
	for (unsigned i = 0; i < set->controls; i++) {
		if (c[i].kind == MDL_CTL_GEAR_UP) {
			uint8_t const pressed = gearHeld & (uint8_t) ~state.gearHeld;
			if ((pressed & 2) && state.gear < 4) {
				state.gear++;
			}
			if ((pressed & 1) && state.gear > 0) {
				state.gear--;
			}
			uint8_t const mask = (uint8_t) (7u << c[i].bit);
			in->digital[c[i].input] = (uint8_t) ((in->digital[c[i].input] & ~mask) | gearBits[state.gear] << c[i].bit);
			break;
		}
	}
	state.gearHeld = gearHeld;
	// A drive board reads where the wheel is, here where the player steers it.
	for (unsigned i = 0; i < set->controls; i++) {
		if (c[i].kind == MDL_CTL_PADDLE) {
			driveWheel(*analogInput(in, c[i].input));
			break;
		}
	}
}

unsigned mdlRumble(bool jolts) {
	// Jolts: the wheel's torque changing, 16 steps in a frame for the full strength (a ramp moves it
	// about two); otherwise the torque itself.
	unsigned const moved = driveJolts();
	if (jolts) {
		return moved >= 16 ? 0xffff : moved * 0xffffu / 16;
	}
	return driveTorque() * 0xffffu / 63;
}

bool mdlLoad(const char* path, char* problem, size_t size) {
	mdlUnload();
	if (!mdlGameLoad(&mdlGame, path)) {
		snprintf(problem, size, "%s", mdlGame.problem);
		mdlGameFree(&mdlGame);
		return false;
	}
	snprintf(problem, size, "%s", mdlGame.problem);
	bindControls();
	mdlPower();
	if (model1()) {
		model1NvramSave(saveData);  // the set's defaults, until the frontend puts its own there
	}
	if (namco21() && !*problem) {
		snprintf(problem, size, "Namco System 21 isn't finished: there is no picture, sound or control yet.");
	}
	return true;
}

void mdlThreads(bool on) {
	if (model1()) {
		model1SetDrawing(on ? M1_DRAW_LINES : 0, on);
	} else if (model2()) {
		model2SetDrawing(on ? M2_DRAW_LINES : 0, on);
	} else if (model3()) {
		model3SetDrawing(on);
	}
	model1sndThread(on);
}

bool mdlScene(struct Model2Scene* scene) {
	if (!model2()) {
		return false;
	}
	model2SetScene(scene);
	return true;
}

bool mdlScene3(struct Model3Scene* scene) {
	if (!model3()) {
		return false;
	}
	model3SetScene(scene);
	return true;
}

void mdlMode(enum MdlMode mode) {
	model2SetBatched(mode != MDL_EXACT);
	model3SetFastFp(mode != MDL_EXACT);
	model3SetLinkExact(mode == MDL_EXACT);
	model3Real3dExact(mode == MDL_EXACT);
}

void mdlSmooth(bool on) {
	model3Real3dSmooth(on);
}

void mdlUnload(void) {
	mdlThreads(false);
	model2SetScene(NULL);
	model3SetScene(NULL);
	model2Unload();
	model3Unload();
	mdlGameFree(&mdlGame);
	mdlBindingCount = 0;
}

void mdlPower(void) {
	memset(&state, 0, sizeof(state));
	memset(mdlVideo, 0, sizeof(mdlVideo));
	mdlAudioCount = 0;
	drivePower(M2_UNIT_HZ);  // (none on Model 1: this only clears it)
	if (model1()) {
		model3Active = false;
		model1Power();
		saveIn = true;
	} else if (model2()) {
		model3Active = false;
		model2Power();
		model2NvramSave(saveData);
		saveIn = true;
	} else if (model3()) {
		model2Active = false;
		model3Power();
		model3NvramSave(saveData);
		saveIn = true;
	} else if (namco21()) {
		model2Active = model3Active = false;
		namco21Power();
		memcpy(saveData, n21.nvram, N21_NVRAM_BYTES);
		saveIn = true;
	}
}

void mdlRunFrame(void) {
	bool sound = false;
	if (model1()) {
		if (saveIn) {
			model1NvramLoad(saveData);
			saveIn = false;
		}
		applyPads();
		model1RunFrame();
		model1NvramSave(saveData);
		sound = model1sndRunning() && !model1Stopped();
	} else if (model2()) {
		if (saveIn) {
			model2NvramLoad(saveData);
			saveIn = false;
		}
		applyPads();
		model2RunFrame();
		model2NvramSave(saveData);
		sound = (model1sndRunning() || model2sndRunning()) && !model2Stopped();
	} else if (model3()) {
		if (saveIn) {
			model3NvramLoad(saveData);
			saveIn = false;
		}
		applyPads();
		model3RunFrame();
		model3NvramSave(saveData);
		sound = model2sndRunning() && !model3Stopped();
	} else if (namco21()) {
		if (saveIn) {
			memcpy(n21.nvram, saveData, N21_NVRAM_BYTES);
			saveIn = false;
		}
		namco21RunFrame();
		memcpy(saveData, n21.nvram, N21_NVRAM_BYTES);
	}
	state.frames++;
	if (sound) {
		// The sound board's samples up to where its 68000 has got to.
		unsigned const max = sizeof(mdlAudio) / sizeof(mdlAudio[0]) / 2;
		if (model3()) {
			mdlAudioCount = model2sndAudio(mdlAudio, max, MDL_AUDIO_RATE);
			return;
		}
		if (model1sndRunning() && model2sndRunning()) {
			// Both boards (one set's): the second's samples added to the first's, as MAME mixes its
			// speakers (the rest of them come with the next frame's).
			static int16_t other[sizeof(mdlAudio) / sizeof(mdlAudio[0])];
			mdlAudioCount = model2sndAudio(mdlAudio, max, MDL_AUDIO_RATE);
			unsigned const n = model1sndAudio(other, mdlAudioCount, MDL_AUDIO_RATE);
			for (unsigned i = 0; i < n * 2; i++) {
				int32_t const v = mdlAudio[i] + other[i];
				mdlAudio[i] = (int16_t) (v < -32768 ? -32768 : v > 32767 ? 32767 : v);
			}
			return;
		}
		mdlAudioCount = model2sndRunning() ? model2sndAudio(mdlAudio, max, MDL_AUDIO_RATE) : model1sndAudio(mdlAudio, max, MDL_AUDIO_RATE);
		return;
	}
	// Silence: a frame's samples, the fractions carried over so that every second has its 44100.
	state.audioCarry += MDL_AUDIO_RATE / MDL_FIELD_RATE;
	mdlAudioCount = (unsigned) state.audioCarry;
	state.audioCarry -= mdlAudioCount;
	memset(mdlAudio, 0, mdlAudioCount * 2 * sizeof(int16_t));
}

size_t mdlStateSize(void) {
	return sizeof(struct StateHeader) + sizeof(state) + (model1() ? model1StateSize() : model2() ? model2StateSize() :
		model3() ? model3StateSize() : namco21() ? sizeof(n21) : 0);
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
	} else if (model2()) {
		model2StateSave(p + sizeof(header) + sizeof(state));
	} else if (model3()) {
		model3StateSave(p + sizeof(header) + sizeof(state));
	} else if (namco21()) {
		memcpy(p + sizeof(header) + sizeof(state), &n21, sizeof(n21));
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
	if (model2() && !model2StateLoad(p + sizeof(state), size - sizeof(header) - sizeof(state))) {
		return false;
	}
	if (model3() && !model3StateLoad(p + sizeof(state), size - sizeof(header) - sizeof(state))) {
		return false;
	}
	if (namco21() && !namco21StateLoad(p + sizeof(state))) {
		return false;
	}
	memcpy(&state, p, sizeof(state));
	saveIn = false;  // the state's memory stands
	return true;
}
