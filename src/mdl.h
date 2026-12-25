/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// arqMDL's machine: Sega's Model 1, Model 2 and Model 3 boards, the board picked by the set loaded.
// So far Model 1's boards run; Model 2 and Model 3 come next (docs/ROADMAP.md).

#ifndef ARQ_MDL_H
#define ARQ_MDL_H

#include "sets.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ARQ_MDL_VERSION "1.0"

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

// Draws each field on a thread of its own, where the machine has a second core, while the board runs on
// (for half a field on Model 1, up to the next vertical blank on Model 2): a frame then ends there, not
// as its field is drawn (model1SetDrawing and model2SetDrawing), with the same pictures and sound. The sound board's chips make their samples on
// another (model1sndThread). Off until asked for, and again after mdlUnload.
void mdlThreads(bool on);

// How closely the boards follow the hardware. Exact runs them clock for clock. Balanced and Fast run
// Model 2's i960 on its recompiler, where the build has one, and the serial link to its sound board in
// batches (model2SetBatched): faster, with timing a little different from the hardware's; and Model 3's
// floating point on the host's own arithmetic (model3SetFastFp): nearly identical. So far Balanced and
// Fast are the same, and Model 1 runs the same in every mode. Exact until asked for; kept over loads. Set between frames; saved
// states load in any mode.
enum MdlMode { MDL_EXACT, MDL_BALANCED, MDL_FAST };
void mdlMode(enum MdlMode mode);

// Model 3's polygons with their edges smoothed, as the board does. Off until asked for, as it takes a little
// time; kept over loads. Set between frames.
void mdlSmooth(bool on);

// For a GPU renderer: a Model 2 set's fields drawn into scene (model2video.h) after each frame, instead
// of into mdlVideo; NULL for pictures again. False for a Model 1 set, whose pictures stay in mdlVideo.
// Set after a load and between frames; mdlUnload sets it back.
struct Model2Scene;
bool mdlScene(struct Model2Scene* scene);
// The same for a Model 3 set (model3real3d.h's struct Model3Scene): false for the others.
struct Model3Scene;
bool mdlScene3(struct Model3Scene* scene);

// The players' pads, as the frontend reads them before each frame: libretro's RetroPad, its buttons as
// bits numbered as libretro numbers them (MDL_PAD_B is RETRO_DEVICE_ID_JOYPAD_B), its left stick (-32768
// to 32767, left and up negative), its analog triggers (0 to 32767) and its right stick (as the left).
// Left at zero, the cabinet's controls rest as MAME's do.
enum {
	MDL_PAD_B, MDL_PAD_Y, MDL_PAD_SELECT, MDL_PAD_START, MDL_PAD_UP, MDL_PAD_DOWN, MDL_PAD_LEFT, MDL_PAD_RIGHT,
	MDL_PAD_A, MDL_PAD_X, MDL_PAD_L, MDL_PAD_R, MDL_PAD_L2, MDL_PAD_R2, MDL_PAD_L3, MDL_PAD_R3,
	MDL_PAD_STICK_X, MDL_PAD_STICK_Y,    // in a binding: the left stick's axes
	MDL_PAD_RSTICK_X, MDL_PAD_RSTICK_Y,  // and the right stick's
};
enum { MDL_PADS = 2, MDL_BINDINGS_MAX = 32 };
struct MdlPad {
	uint16_t buttons;
	int16_t x, y;
	int16_t l2, r2;
	int16_t rx, ry;
};
extern struct MdlPad mdlPads[MDL_PADS];

// Where each of the set's controls is on the pads, worked out when it loads: the pad and the button or
// axis (MDL_PAD_*: a pedal is on a trigger, L2 or R2, which the digital button pushes all the way), with
// a name for the frontend to show. A player's pad has the coin on Select, the start on Start, the
// buttons on B, A, Y, X, L, R, L2 and R2 in MAME's order (less a trigger a pedal has), a joystick on
// the d-pad (twin sticks' right one on X, B, Y and A as up, down, left and right, or the right stick), an
// analog stick or a wheel on the left stick (or the d-pad, all the way; a vertical paddle, or a paddle
// beside a stick, on the right stick), and the first
// pad the test switch on R3 and the service coin on L3. The set with a headset has its look on the first
// pad's right stick.
// One for each of the set's controls, in mdlControls' order, then for a set with a headset its look's
// two axes (MDL_PAD_RSTICK_X and _Y); pad MDL_UNBOUND for one with no room.
struct MdlBinding {
	uint8_t pad, id;
	const char* name;
};
enum { MDL_UNBOUND = 0xff };
extern struct MdlBinding mdlBindings[MDL_BINDINGS_MAX];
extern unsigned mdlBindingCount;

// Loads the set at path; false with the reason in problem.
bool mdlLoad(const char* path, char* problem, size_t size);
void mdlUnload(void);
void mdlPower(void);
void mdlRunFrame(void);
// What the set's drive board does to the steering wheel, as the first player's rumble, once a frame: 0
// to 0xffff (0 for a set without one). With jolts, how fast the wheel's torque changes (its kicks);
// otherwise the torque itself, steady pushes included.
unsigned mdlRumble(bool jolts);

// What the set's boards keep with their power off (battery-backed RAM, EEPROMs), for the frontend to
// save between sessions and put back: mdlSaveSize bytes at mdlSaveData (0 and NULL for none), the
// board's after each frame. Written after a load or a power-on, they go into the board before its
// first frame (after a power-on, what was there before it stays: the battery keeps it), unless a state
// is loaded first.
size_t mdlSaveSize(void);
uint8_t* mdlSaveData(void);

// Save states, between frames: a header (the version and the set), the frame count and the board's
// whole state. Its size is fixed for a set. A state loads only into the set and the build that saved it
// (the build by its version and its structures' sizes): false, and nothing changed, if it doesn't.
size_t mdlStateSize(void);
void mdlStateSave(void* data);
bool mdlStateLoad(const void* data, size_t size);

#endif
