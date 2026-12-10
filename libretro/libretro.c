/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// arqMDL as a libretro core: a set's zip (MAME's split sets, with the parent's zip beside a clone's).

#include "mdl.h"
#include "files.h"
#include "libretro.h"
#include "options.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static retro_environment_t environ_cb;
static retro_video_refresh_t video_cb;
static retro_audio_sample_batch_t audio_batch_cb;
static retro_input_poll_t input_poll_cb;
static retro_input_state_t input_state_cb;
static retro_log_printf_t log_cb;

static bool loaded;
static bool bitmasks;  // the frontend gives the pad's buttons in one call
static unsigned portDevice[MDL_PADS];  // RETRO_DEVICE_JOYPAD or RETRO_DEVICE_LIGHTGUN
static struct retro_rumble_interface rumble;
static unsigned rumbling;  // the strength the first pad was last given

// ---- Options (arqulators/docs/OPTIONS.md's sections)

static struct retro_core_option_v2_category categories[] = {
	{ "system", "System", "How closely the boards follow the hardware." },
	{ "input", "Input", "How the cabinet's steering wheel comes through to the pad." },
	{ NULL, NULL, NULL },
};

static struct retro_core_option_v2_definition optionDefinitions[] = {
	{ "arq_mdl_mode", "Mode", NULL,
		"Exact runs the boards clock for clock. Balanced and Fast run Model 2's main CPU on a recompiler (on 64-bit x86 "
		"and ARM) and its link to the sound board in batches: faster, with that link's timing a little different from the "
		"hardware's. So far Balanced and Fast are the same, and Model 1 runs the same in every mode. Saved states load "
		"in any mode.",
		NULL, "system", { { "Fast", NULL }, { "Balanced", NULL }, { "Exact", NULL }, { NULL, NULL } }, "Fast" },
	{ "arq_mdl_rumble", "Wheel Rumble", "Rumble",
		"On a set with a drive board, the first player's pad rumbles with the steering wheel's motor. Jolts follows how fast "
		"its force changes, as kicks; Torque follows the force itself, steady pushes included.",
		NULL, "input", { { "jolts", "Jolts" }, { "torque", "Torque" }, { "disabled", "Off" }, { NULL, NULL } }, "jolts" },
	{ NULL, NULL, NULL, NULL, NULL, NULL, { { NULL, NULL } }, NULL },
};
static struct retro_core_options_v2 options = { categories, optionDefinitions };

// The Mode option, as the board runs (mdlMode).
static void readMode(void) {
	mdlMode(optionIs(environ_cb, "arq_mdl_mode", "Exact") ? MDL_EXACT
		: optionIs(environ_cb, "arq_mdl_mode", "Balanced") ? MDL_BALANCED : MDL_FAST);
}

// The first pad's rumble: the drive board's torque on the wheel, while the option is on.
static void updateRumble(void) {
	unsigned const strength = optionIs(environ_cb, "arq_mdl_rumble", "disabled") ? (mdlRumble(true), 0)
		: mdlRumble(!optionIs(environ_cb, "arq_mdl_rumble", "torque"));
	if (strength != rumbling && rumble.set_rumble_state) {
		rumble.set_rumble_state(0, RETRO_RUMBLE_STRONG, (uint16_t) strength);
		rumble.set_rumble_state(0, RETRO_RUMBLE_WEAK, (uint16_t) strength);
	}
	rumbling = strength;
}

// Whether one of the set's controls is this button of this pad.
static bool padBinds(unsigned pad, unsigned id) {
	for (unsigned i = 0; i < mdlBindingCount; i++) {
		if (mdlBindings[i].pad == pad && mdlBindings[i].id == id) {
			return true;
		}
	}
	return false;
}

// Tells the frontend what each of the set's controls is, where mdl.c has put it: RetroArch's Controls
// menu remaps only what is named here.
static void describeControls(void) {
	static struct retro_input_descriptor d[MDL_BINDINGS_MAX * 3 + 4];
	static char ends[MDL_BINDINGS_MAX][2][64];
	unsigned n = 0;
	for (unsigned i = 0; i < mdlBindingCount; i++) {
		struct MdlBinding const* b = &mdlBindings[i];
		if (b->pad == MDL_UNBOUND) {
			continue;
		}
		if (b->id == MDL_PAD_STICK_X || b->id == MDL_PAD_STICK_Y) {
			bool const x = b->id == MDL_PAD_STICK_X;
			d[n++] = (struct retro_input_descriptor) {b->pad, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT,
				x ? RETRO_DEVICE_ID_ANALOG_X : RETRO_DEVICE_ID_ANALOG_Y, b->name};
			// The d-pad pushes the stick too (mdl.c's applyPads): named so, unless one of the set's own
			// controls is there.
			unsigned const id[2] = {x ? MDL_PAD_LEFT : MDL_PAD_UP, x ? MDL_PAD_RIGHT : MDL_PAD_DOWN};
			static const char* const way[2][2] = {{"Up", "Down"}, {"Left", "Right"}};
			for (int e = 0; e < 2; e++) {
				if (!padBinds(b->pad, id[e])) {
					snprintf(ends[i][e], sizeof(ends[i][e]), "%s (%s)", b->name, way[x][e]);
					d[n++] = (struct retro_input_descriptor) {b->pad, RETRO_DEVICE_JOYPAD, 0, id[e], ends[i][e]};
				}
			}
		} else if (b->id == MDL_PAD_RSTICK_X || b->id == MDL_PAD_RSTICK_Y) {
			d[n++] = (struct retro_input_descriptor) {b->pad, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT,
				b->id == MDL_PAD_RSTICK_X ? RETRO_DEVICE_ID_ANALOG_X : RETRO_DEVICE_ID_ANALOG_Y, b->name};
		} else {
			d[n++] = (struct retro_input_descriptor) {b->pad, RETRO_DEVICE_JOYPAD, 0, b->id, b->name};
		}
	}
	d[n] = (struct retro_input_descriptor) {0};
	environ_cb(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS, d);
}

// A light gun, as a pad: its trigger is B (a player's first button), its start and select the pad's,
// and where it points the left stick (the screen's edges its ends); off the screen, or with reload
// pressed, it points past an edge and reload pulls the trigger (a shot off the screen reloads).
static void readGun(unsigned p, struct MdlPad* pad) {
	bool const reload = input_state_cb(p, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_RELOAD);
	bool const off = reload || input_state_cb(p, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_IS_OFFSCREEN);
	bool const trigger = reload || input_state_cb(p, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_TRIGGER);
	*pad = (struct MdlPad) {0};
	pad->buttons = (uint16_t) ((trigger ? 1u << MDL_PAD_B : 0) |
		(input_state_cb(p, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_START) ? 1u << MDL_PAD_START : 0) |
		(input_state_cb(p, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_SELECT) ? 1u << MDL_PAD_SELECT : 0));
	pad->x = off ? -32768 : (int16_t) input_state_cb(p, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_SCREEN_X);
	pad->y = off ? -32768 : (int16_t) input_state_cb(p, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_SCREEN_Y);
}

// The pads, before each frame.
static void readPads(void) {
	for (unsigned p = 0; p < MDL_PADS; p++) {
		struct MdlPad* pad = &mdlPads[p];
		if (portDevice[p] == RETRO_DEVICE_LIGHTGUN) {
			readGun(p, pad);
			continue;
		}
		if (bitmasks) {
			pad->buttons = (uint16_t) input_state_cb(p, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_MASK);
		} else {
			pad->buttons = 0;
			for (unsigned id = 0; id < 16; id++) {
				pad->buttons |= (uint16_t) ((input_state_cb(p, RETRO_DEVICE_JOYPAD, 0, id) ? 1u : 0u) << id);
			}
		}
		pad->x = input_state_cb(p, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X);
		pad->y = input_state_cb(p, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y);
		pad->l2 = input_state_cb(p, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_BUTTON, RETRO_DEVICE_ID_JOYPAD_L2);
		pad->r2 = input_state_cb(p, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_BUTTON, RETRO_DEVICE_ID_JOYPAD_R2);
		pad->rx = input_state_cb(p, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X);
		pad->ry = input_state_cb(p, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_Y);
	}
}

void retro_set_environment(retro_environment_t cb) {
	environ_cb = cb;
	struct retro_log_callback log;
	if (cb(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &log)) {
		log_cb = log.log;
	}
	bool noGame = false;
	cb(RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME, &noGame);
	bitmasks = cb(RETRO_ENVIRONMENT_GET_INPUT_BITMASKS, NULL);
	// Each player's pad, or a light gun for a set with one.
	static const struct retro_controller_description kinds[] = {
		{"RetroPad", RETRO_DEVICE_JOYPAD},
		{"Light Gun", RETRO_DEVICE_LIGHTGUN},
	};
	static const struct retro_controller_info ports[MDL_PADS + 1] = {
		{kinds, 2},
		{kinds, 2},
		{NULL, 0},
	};
	cb(RETRO_ENVIRONMENT_SET_CONTROLLER_INFO, (void*) ports);
	optionsGive(cb, &options);
}

void retro_set_video_refresh(retro_video_refresh_t cb) {
	video_cb = cb;
}

void retro_set_audio_sample(retro_audio_sample_t cb) {
	(void) cb;
}

void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) {
	audio_batch_cb = cb;
}

void retro_set_input_poll(retro_input_poll_t cb) {
	input_poll_cb = cb;
}

void retro_set_input_state(retro_input_state_t cb) {
	input_state_cb = cb;
}

void retro_init(void) {
}

void retro_deinit(void) {
	mdlUnload();
}

unsigned retro_api_version(void) {
	return RETRO_API_VERSION;
}

void retro_get_system_info(struct retro_system_info* info) {
	memset(info, 0, sizeof(*info));
	info->library_name = "arqMDL";
	info->library_version = ARQ_MDL_VERSION;
	info->valid_extensions = "zip";
	info->need_fullpath = true;
	info->block_extract = true;
}

void retro_get_system_av_info(struct retro_system_av_info* info) {
	memset(info, 0, sizeof(*info));
	info->geometry.base_width = MDL_VIDEO_WIDTH;
	info->geometry.base_height = MDL_VIDEO_HEIGHT;
	info->geometry.max_width = MDL_VIDEO_WIDTH;
	info->geometry.max_height = MDL_VIDEO_HEIGHT;
	info->geometry.aspect_ratio = 4.0f / 3.0f;
	info->timing.fps = MDL_FIELD_RATE;
	info->timing.sample_rate = MDL_AUDIO_RATE;
}

void retro_set_controller_port_device(unsigned port, unsigned device) {
	if (port < MDL_PADS) {
		portDevice[port] = device == RETRO_DEVICE_LIGHTGUN ? RETRO_DEVICE_LIGHTGUN : RETRO_DEVICE_JOYPAD;
	}
}

void retro_reset(void) {
	if (loaded) {
		mdlPower();
	}
}

bool retro_load_game(const struct retro_game_info* game) {
	if (!game || !game->path) {
		return false;
	}
	enum retro_pixel_format format = RETRO_PIXEL_FORMAT_XRGB8888;
	if (!environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &format)) {
		return false;
	}
	char problem[512];
	readMode();
	if (!mdlLoad(game->path, problem, sizeof(problem))) {
		arqLoadError(environ_cb, log_cb, "arqMDL", "%s", problem);
		return false;
	}
	loaded = true;
	mdlThreads(true);
	if (!environ_cb(RETRO_ENVIRONMENT_GET_RUMBLE_INTERFACE, &rumble)) {
		rumble.set_rumble_state = NULL;
	}
	rumbling = 0;
	if (log_cb) {
		log_cb(RETRO_LOG_INFO, "arqMDL: a %s set%s%s%s\n", mdlBoardName(mdlGame.set->board), mdlGame.set->parent ? " (a clone)" : "",
			problem[0] ? "; " : "", problem);
		if (mdlGame.badDumps) {
			log_cb(RETRO_LOG_WARN, "arqMDL: %d of its files are dumps MAME marks as bad\n", mdlGame.badDumps);
		}
	}
	describeControls();
	return true;
}

bool retro_load_game_special(unsigned type, const struct retro_game_info* info, size_t num) {
	(void) type;
	(void) info;
	(void) num;
	return false;
}

void retro_unload_game(void) {
	if (rumbling && rumble.set_rumble_state) {
		rumble.set_rumble_state(0, RETRO_RUMBLE_STRONG, 0);
		rumble.set_rumble_state(0, RETRO_RUMBLE_WEAK, 0);
	}
	rumbling = 0;
	loaded = false;
	memset(mdlPads, 0, sizeof(mdlPads));
	mdlUnload();
}

unsigned retro_get_region(void) {
	return RETRO_REGION_NTSC;
}

void retro_run(void) {
	optionsRefresh(environ_cb);
	readMode();
	input_poll_cb();
	readPads();
	mdlRunFrame();
	updateRumble();
	video_cb(mdlVideo, MDL_VIDEO_WIDTH, MDL_VIDEO_HEIGHT, MDL_VIDEO_WIDTH * sizeof(uint32_t));
	if (mdlAudioCount) {
		audio_batch_cb(mdlAudio, mdlAudioCount);
	}
}

size_t retro_serialize_size(void) {
	return mdlStateSize();
}

bool retro_serialize(void* data, size_t size) {
	if (!loaded || size < mdlStateSize()) {
		return false;
	}
	mdlStateSave(data);
	return true;
}

bool retro_unserialize(const void* data, size_t size) {
	return loaded && mdlStateLoad(data, size);
}

void retro_cheat_reset(void) {
}

void retro_cheat_set(unsigned index, bool enabled, const char* code) {
	(void) index;
	(void) enabled;
	(void) code;
}

// Save RAM: the boards' battery-backed RAM and EEPROM (mdl.h).
void* retro_get_memory_data(unsigned id) {
	return loaded && id == RETRO_MEMORY_SAVE_RAM ? mdlSaveData() : NULL;
}

size_t retro_get_memory_size(unsigned id) {
	return loaded && id == RETRO_MEMORY_SAVE_RAM ? mdlSaveSize() : 0;
}
