/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// arqMDL as a libretro core: a set's zip (MAME's split sets, with the parent's zip beside a clone's).

#include "mdl.h"
#include "mdlthread.h"
#include "files.h"
#include "libretro.h"
#include "options.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef ARQ_MDL_GPU
#include "gfx-gl.h"
#include "gfx-vulkan.h"
#include "gpu/m2gpu.h"
#include "gpu/m3gpu.h"
#include "model3real3d.h"
#include "model2video.h"
#endif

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
	{ "video", "Video", "Where Model 2's polygons are drawn, and at what resolution." },
	{ "input", "Input", "How the cabinet's steering wheel comes through to the pad." },
	{ NULL, NULL, NULL },
};

static struct retro_core_option_v2_definition optionDefinitions[] = {
	{ "arq_mdl_mode", "Mode", NULL,
		"Exact runs the boards clock for clock. Balanced and Fast run Model 2's main CPU on a recompiler (on 64-bit x86 "
		"and ARM) and its link to the sound board in batches: faster, with that link's timing a little different from the "
		"hardware's; and Model 3's floating point on the host's own arithmetic: nearly identical, its last bits at "
		"times a little different. So far Balanced and Fast are the same, and Model 1 runs the same in every mode. "
		"Saved states load in any mode.",
		NULL, "system", { { "Fast", NULL }, { "Balanced", NULL }, { "Exact", NULL }, { NULL, NULL } }, "Fast" },
	{ "arq_mdl_renderer", "Renderer", NULL,
		"Auto draws Model 2's and Model 3's polygons on the GPU with whatever the frontend draws with (Vulkan or OpenGL), "
		"else on the CPU. Software draws them on the CPU, as MAME does, pixel for pixel. Vulkan and OpenGL draw them on "
		"the GPU, at the Resolution below, and leave the CPU much more time; their edges, the last bits of a texture's "
		"position and blending can differ a little from the CPU's. Model 1 is drawn on the CPU either way. Applies when "
		"a game next starts.",
		NULL, "video", { { "Auto", NULL }, { "Software", NULL }, { "Vulkan", NULL }, { "OpenGL", NULL }, { NULL, NULL } }, "Auto" },
	{ "arq_mdl_resolution", "Resolution", NULL,
		"How many times the boards' resolution (496x384) the Vulkan and OpenGL renderers draw Model 2's and Model 3's polygons at. "
		"Applies when a game next starts.",
		NULL, "video", { { "1x", NULL }, { "2x", NULL }, { "3x", NULL }, { "4x", NULL }, { "5x", NULL }, { "6x", NULL },
			{ "7x", NULL }, { "8x", NULL }, { NULL, NULL } }, "1x" },
	{ "arq_mdl_edge_smoothing", "Edge Smoothing", NULL,
		"Softens the jagged edges of Model 3's polygons, as the board itself does. It takes a little more time: about 5 to "
		"7% on a handheld with the software renderer.",
		NULL, "video", { { "disabled", "Off" }, { "enabled", "On" }, { NULL, NULL } }, "disabled" },
	{ "arq_mdl_rumble", "Wheel Rumble", "Rumble",
		"On a set with a drive board, the first player's pad rumbles with the steering wheel's motor. Jolts follows how fast "
		"its force changes, as kicks; Torque follows the force itself, steady pushes included.",
		NULL, "input", { { "jolts", "Jolts" }, { "torque", "Torque" }, { "disabled", "Off" }, { NULL, NULL } }, "jolts" },
	{ NULL, NULL, NULL, NULL, NULL, NULL, { { NULL, NULL } }, NULL },
};
static struct retro_core_options_v2 options = { categories, optionDefinitions };

// ---- The GPU renderer: Arqulators' gfx on the frontend's Vulkan device or OpenGL context, Model 2's
// fields drawn there (src/gpu) straight into the frontend's picture

// How many times the boards' resolution the picture is (1 with the software renderer)
static int scale = 1;
#ifdef ARQ_MDL_GPU
static struct retro_hw_render_callback hw;
static const struct retro_hw_render_interface_vulkan* vulkan;
static GfxDevice* device;
static struct M2Gpu* gpu;
// Model 2's fields, as the board leaves them for the GPU (mdlScene), and whether the set gives them; the
// same for Model 3 (mdlScene3), with its renderer
static struct Model2Scene* scene;
static bool sceneOn;
static struct M3Gpu* gpu3;
static struct Model3Scene* scene3;
static bool scene3On;
// Compiled programs (GL program binaries, Vulkan pipelines) are kept in system/arqMDL/cache, so a game
// started again doesn't compile them again.
static char cacheDir[4096];

static void gfxSaid(void* user, const char* message) {
	(void) user;
	if (log_cb) {
		log_cb(RETRO_LOG_WARN, "arqMDL: gfx: %s\n", message);
	}
}

static void* glProc(const char* name) {
	return (void*) hw.get_proc_address(name);
}

// The board's fields for the GPU while there's a renderer and a set, its pictures otherwise
static void sceneUse(void) {
	sceneOn = loaded && gpu && scene && mdlScene(scene);
	if (loaded && gpu3 && !scene3 && mdlScene3(NULL)) {
		scene3 = calloc(1, sizeof(*scene3));  // (only for a Model 3 set: it holds a copy of the texture RAM)
	}
	scene3On = loaded && gpu3 && scene3 && mdlScene3(scene3);
}

static void gpuStop(void) {
	if (loaded) {
		mdlScene(NULL);
		mdlScene3(NULL);
	}
	sceneOn = scene3On = false;
	m2gpuDestroy(gpu);
	gpu = NULL;
	m3gpuDestroy(gpu3);
	gpu3 = NULL;
	if (device) {
		gfxDestroy(device);
	}
	device = NULL;
}

// The renderer on the device the frontend's context gave, or why there's none (the CPU draws then)
static void gpuStart(GfxDevice* made, const char* error) {
	char why[256] = "";
	device = made;
	if (!scene) {
		scene = calloc(1, sizeof(*scene));
	}
	gpu = made && scene ? m2gpuCreate(made, scale, why, sizeof(why)) : NULL;
	gpu3 = gpu ? m3gpuCreate(made, scale, why, sizeof(why)) : NULL;
	if (!gpu3) {
		m2gpuDestroy(gpu);
		gpu = NULL;
	}
	if (!gpu) {
		if (log_cb) {
			log_cb(RETRO_LOG_ERROR, "arqMDL: GPU renderer: %s; the CPU draws\n", made ? why : error);
		}
		return;
	}
	if (log_cb) {
		log_cb(RETRO_LOG_INFO, "arqMDL: GPU renderer on %s, at %dx\n", gfxCaps(made)->renderer, scale);
	}
	sceneUse();
}

static void glReset(void) {
	char error[256] = "";
	gpuStop();
	const struct GfxGlOptions options = { .getProcAddress = glProc, .log = gfxSaid, .cacheDirectory = cacheDir[0] ? cacheDir : NULL, .zeroToOne = true };
	gpuStart(gfxGlCreate(&options, error, sizeof(error)), error);
}

static void vulkanReset(void) {
	char error[256] = "the frontend's Vulkan interface is missing or of another version";
	gpuStop();
	vulkan = NULL;
	if (!environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, (void*) &vulkan) || !vulkan ||
		vulkan->interface_type != RETRO_HW_RENDER_INTERFACE_VULKAN || vulkan->interface_version != RETRO_HW_RENDER_INTERFACE_VULKAN_VERSION) {
		vulkan = NULL;
		gpuStart(NULL, error);
		return;
	}
	const struct GfxVkOptions options = { .log = gfxSaid, .cacheDirectory = cacheDir[0] ? cacheDir : NULL };
	gpuStart(gfxVkCreateLibretro(vulkan, &options, error, sizeof(error)), error);
}

static void contextDestroy(void) {
	gpuStop();
	vulkan = NULL;
}

// The app's cache folder for compiled programs, or system/arqMDL/cache under other frontends.
static void cacheFolder(void) {
	const char* const folder = arqCacheDirectory(environ_cb, "arqMDL");
	snprintf(cacheDir, sizeof(cacheDir), "%s", folder ? folder : "");
}

// A context like the frontend's: GLES 3.0, or a 3.3 core profile (both run gfx's GLSL)
static bool askContext(void) {
	cacheFolder();
	unsigned preferred = RETRO_HW_CONTEXT_NONE;
	environ_cb(RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER, &preferred);
	bool core = preferred == RETRO_HW_CONTEXT_OPENGL_CORE || preferred == RETRO_HW_CONTEXT_OPENGL;
	hw = (struct retro_hw_render_callback) { 0 };
	hw.context_type = core ? RETRO_HW_CONTEXT_OPENGL_CORE : RETRO_HW_CONTEXT_OPENGLES3;
	hw.version_major = 3;
	hw.version_minor = core ? 3 : 0;
	hw.context_reset = glReset;
	hw.context_destroy = contextDestroy;
	hw.bottom_left_origin = true;
	if (environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER, &hw)) {
		return true;
	}
	hw.context_type = core ? RETRO_HW_CONTEXT_OPENGLES3 : RETRO_HW_CONTEXT_OPENGL_CORE;
	hw.version_minor = core ? 0 : 3;
	if (environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER, &hw)) {
		return true;
	}
	hw.context_type = RETRO_HW_CONTEXT_NONE;
	return false;
}

// The frontend's Vulkan device. Where the frontend lets the core have a say in making it, gfx asks for
// what it draws better with.
static bool askVulkan(void) {
	cacheFolder();
	hw = (struct retro_hw_render_callback) { 0 };
	hw.context_type = RETRO_HW_CONTEXT_VULKAN;
	hw.version_major = VK_API_VERSION_1_0;
	hw.context_reset = vulkanReset;
	hw.context_destroy = contextDestroy;
	if (!environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER, &hw)) {
		hw.context_type = RETRO_HW_CONTEXT_NONE;
		return false;
	}
	struct retro_hw_render_context_negotiation_interface support = { RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN, 0 };
	if (environ_cb(RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT, &support) && support.interface_version >= 2) {
		static const VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "arqMDL", 1, "arqMDL", 1, VK_API_VERSION_1_1 };
		environ_cb(RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE, (void*) gfxVkNegotiation(&app));
	}
	return true;
}

// The frontend's picture for this frame, w by h: with GL its frame buffer, drawn bottom row first as GL
// shows it; with Vulkan the image set_image hands over (pictureGiven)
static GfxTexture* pictureTarget(int w, int h) {
	if (!gpu) {
		return NULL;
	}
	if (hw.context_type == RETRO_HW_CONTEXT_VULKAN) {
		return gfxVkPicture(device, w, h, GFX_FORMAT_RGBA8);
	}
	return gfxGlScreen(device, (unsigned) hw.get_current_framebuffer(), w, h);
}

static void pictureGiven(GfxTexture* picture) {
	if (hw.context_type == RETRO_HW_CONTEXT_VULKAN) {
		gfxVkShow(device, picture);
	} else {
		gfxGlPresent(device);
	}
}

// The renderer the options ask for, at its resolution, if the frontend gives it a context
static void askRenderer(void) {
	scale = 1;
	hw.context_type = RETRO_HW_CONTEXT_NONE;
	bool wantVulkan = optionIs(environ_cb, "arq_mdl_renderer", "Vulkan"), wantGl = optionIs(environ_cb, "arq_mdl_renderer", "OpenGL");
	if (!wantVulkan && !wantGl && !optionIs(environ_cb, "arq_mdl_renderer", "Software")) {
		// Auto (or no answer): the frontend's own kind of context, OpenGL unless it draws with Vulkan
		unsigned preferred = RETRO_HW_CONTEXT_NONE;
		environ_cb(RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER, &preferred);
		wantVulkan = preferred == RETRO_HW_CONTEXT_VULKAN;
		wantGl = !wantVulkan;
	}
	if (!wantVulkan && !wantGl) {
		return;
	}
	const char* resolution = optionValue(environ_cb, "arq_mdl_resolution");
	int asked = resolution ? atoi(resolution) : 1;
	asked = asked < 1 ? 1 : asked > 8 ? 8 : asked;
	if ((wantVulkan && askVulkan()) || (wantGl && askContext()) || (wantVulkan && askContext())) {
		scale = asked;
	} else if (log_cb) {
		log_cb(RETRO_LOG_WARN, "arqMDL: the frontend gives no %s context; the CPU draws\n", wantVulkan ? "Vulkan" : "OpenGL");
	}
}
#else
static void askRenderer(void) {
	scale = 1;
}
#endif

// The Mode option, as the board runs (mdlMode), and Edge Smoothing.
static void readMode(void) {
	mdlMode(optionIs(environ_cb, "arq_mdl_mode", "Exact") ? MDL_EXACT
		: optionIs(environ_cb, "arq_mdl_mode", "Balanced") ? MDL_BALANCED : MDL_FAST);
	mdlSmooth(optionIs(environ_cb, "arq_mdl_edge_smoothing", "enabled"));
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
	info->geometry.max_width = MDL_VIDEO_WIDTH * (unsigned) scale;
	info->geometry.max_height = MDL_VIDEO_HEIGHT * (unsigned) scale;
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
	mdlThreadFastCores(true);
	mdlThreads(true);
	askRenderer();
#ifdef ARQ_MDL_GPU
	sceneUse();  // (where the context came before the set)
#endif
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
	mdlThreadFastCores(false);
#ifdef ARQ_MDL_GPU
	sceneOn = scene3On = false;
#endif
}

unsigned retro_get_region(void) {
	return RETRO_REGION_NTSC;
}

void retro_run(void) {
#ifdef ARQ_MDL_GPU
	if (gpu && hw.context_type != RETRO_HW_CONTEXT_VULKAN) {
		gfxGlForget(device);  // (the frontend draws in the same context between frames)
	}
#endif
	optionsRefresh(environ_cb);
	readMode();
	input_poll_cb();
	readPads();
	mdlRunFrame();
	updateRumble();
#ifdef ARQ_MDL_GPU
	if (gpu) {
		unsigned const w = MDL_VIDEO_WIDTH * (unsigned) scale, h = MDL_VIDEO_HEIGHT * (unsigned) scale;
		GfxTexture* const target = pictureTarget((int) w, (int) h);
		if (target) {
			if (!(sceneOn ? m2gpuDraw(gpu, scene, target) : scene3On ? m3gpuDraw(gpu3, scene3, target)
					: m2gpuPixels(gpu, mdlVideo, target))) {
				gfxClearTexture(device, target, (const float[4]) { 0, 0, 0, 1 });
			}
			pictureGiven(target);
			video_cb(RETRO_HW_FRAME_BUFFER_VALID, w, h, 0);
		} else {
			video_cb(NULL, w, h, 0);  // (the last picture again)
		}
	} else
#endif
	{
		video_cb(mdlVideo, MDL_VIDEO_WIDTH, MDL_VIDEO_HEIGHT, MDL_VIDEO_WIDTH * sizeof(uint32_t));
	}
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
