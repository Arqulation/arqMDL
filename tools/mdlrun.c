/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// mdlrun runs a set without a frontend:
//
//   mdlrun [-f frames] [-t trace] [-tio trace] [-ttgp trace] [-tsnd trace] [-ts frame] [-shot png] [-mame285] [-q]
//          [-wav file] [-statetest frame] [-input file] [-save file] [-drawthread] [-soundthread] [-frameline lines] [-pictures] [-picturelog file] [-state file]
//          [-from file]
//          [-mode exact|balanced|fast] [-gpu gl|vulkan] [-scale n] [-smooth] [-speed] [-fastcores] [-ahead n] [-aheadwrong] set.zip
//
// It loads the set as the core does (from its zip, with its parent's beside it), prints its board and
// each region with its size and CRC-32 (not with -q), runs the frames asked for (none by default) and
// prints a hash of the last frame's picture and of all the sound, and what the board did that isn't
// emulated yet. -t writes a trace of the main processor from the start of frame -ts (0 by default),
// one line per instruction, in the format tools/mametrace.lua has MAME write (tools/tracecmp.py
// compares the two). -tio does the same for the I/O board's Z80, -ttgp for the TGP, -tsnd for the sound board's 68000.
// -shot saves the last frame's picture as a PNG, -wav all the sound as a WAV file. -mame285 has the board do what MAME 0.285 does where it differs from 0.289,
// for comparing with traces from 0.285. -input plays the pads from a file, a line per change: the frame,
// the pad (0 or 1), its buttons in hex (bit 0 B, 2 Select, 3 Start, 4 Up ... as libretro numbers them)
// and optionally its left stick's x and y, its triggers' L2 and R2 and its right stick's x and y, held
// from that frame on (as retrorun's --input, with the triggers and the right stick). -save keeps what
// the boards keep with their power off (their battery-backed RAM and EEPROM) in a file: read before the
// first frame if it is there, written once the frames are run. -statetest saves a state before the frame given, and once the
// frames are run powers the board on again, runs a few frames, loads the state and runs the same frames
// again from it: the state saved again straight after the load, the picture and the sound from that
// frame on and the whole state at the end must be what they were (it exits with 1 if they aren't); with
// -gpu, so must the GPU's first picture from the state and its last.
// -picturelog writes each frame's picture's CRC to a file, a line a frame (with -gpu, the GPU's picture's).
// -ahead runs so many more frames after each one, then goes back to it with a save state, as a frontend's run-ahead does;
// with -aheadwrong those frames have other buttons held, as netplay's do where it guessed the other player's wrong. The
// pictures, the sound and the state at the end must be those of a run without it. Each line of -picturelog then has the
// last of those frames' picture too, which the frontend shows: without -aheadwrong, the one so many lines on.
// -speed prints how many frames a second it ran, and in the slowest 60 frames in a row, less the first 20.
// -fastcores keeps the threads off a CPU's slow cores, as the core does (mdlThreadFastCores).
// -drawthread draws each field on a thread of its own, as the core does, and with it a frame ends half a
// field after its field is drawn; -frameline sets where a frame ends without the thread (lines past the
// draw: 0 by default), or with it. -soundthread makes the sound chips' samples on a thread of their own,
// as the core does. -mode runs the boards in the core's Mode (mdlMode): exact by default. -gpu draws each frame on
// the GPU too (src/gpu: Model 2's polygons, from the board's scene), with Vulkan or GL (a GLES 3.0 context of EGL's
// own, no window), at -scale times the boards' resolution; -shot is then the GPU's picture, read back, and its
// CRC is printed (the frames' "picture" hash is then of Model 2's tile layers alone, the CPU's part). -pictures prints a hash of every frame's picture, one after another. -state writes
// the whole machine's save state to a file once the frames are run, and -from loads one before the first
// frame (of the same set, written by a build of the same state layout). -tdrive writes each change in a drive
// board's I/O to a file, with the frame, as tools' MAME script for it does; -mamedrive has the drive board
// read 0xff from its A/D converter, as MAME (with nothing wired to it) does, not the wheel's position.

#include "mdl.h"
#include "model1.h"
#include "model2.h"
#include "model3.h"
#include "model1io.h"
#include "model1snd.h"
#include "model2snd.h"
#include "model3real3d.h"
#include "model1video.h"
#include "driveboard.h"
#include "mdlthread.h"

#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES  // mdlrun has its own crc32
#include "miniz.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static uint32_t crc32(uint32_t crc, const void* data, size_t size);

#ifdef ARQ_MDL_GPU
#include "gfx-egl.h"
#include "gfx-vulkan.h"
#include "gpu/m2gpu.h"
#include "gpu/m3gpu.h"
#include "model2video.h"
#include "model3real3d.h"

static void gfxSaid(void* user, const char* message) {
	(void) user;
	fprintf(stderr, "mdlrun: gfx: %s\n", message);
}

static GfxDevice* device;
static struct GfxEgl* egl;
static struct M2Gpu* gpu;
static struct Model2Scene* scene;
static bool sceneOn;
static struct M3Gpu* gpu3;
static struct Model3Scene* scene3;
static bool scene3On;
static int gpuScale = 1;
static GfxTexture* gpuPicture;

// The frame's picture drawn on the GPU (a Model 2 set's scene, or Model 1's picture)
static void gpuFrame(void) {
	if (sceneOn) {
		m2gpuDraw(gpu, scene, gpuPicture);
	} else if (scene3On) {
		m3gpuDraw(gpu3, scene3, gpuPicture);
	} else {
		m2gpuPixels(gpu, mdlVideo, gpuPicture);
	}
	gfxFlush(device);
}

// The GPU's last picture as an RGB PNG, with its CRC-32 (of the RGB bytes) printed
static uint32_t crc32(uint32_t crc, const void* data, size_t size);

// The CRC-32 of the GPU's last picture (its RGBA bytes), for the state test
static uint32_t gpuCrc(void) {
	int const w = MDL_VIDEO_WIDTH * gpuScale, h = MDL_VIDEO_HEIGHT * gpuScale;
	GfxReadback* readback = gfxCreateReadback(device, (size_t) w * h * 4);
	uint32_t crc = 0;
	if (readback) {
		gfxReadTexture(device, readback, gpuPicture, 0, 0, w, h);
		const uint8_t* rgba = gfxReadbackWait(device, readback);
		crc = rgba ? crc32(0, rgba, (size_t) w * h * 4) : 0;
		gfxDestroyReadback(device, readback);
	}
	return crc;
}

static bool writeGpuShot(const char* path) {
	int const w = MDL_VIDEO_WIDTH * gpuScale, h = MDL_VIDEO_HEIGHT * gpuScale;
	GfxReadback* readback = gfxCreateReadback(device, (size_t) w * h * 4);
	const uint8_t* rgba = NULL;
	if (readback) {
		gfxReadTexture(device, readback, gpuPicture, 0, 0, w, h);
		rgba = gfxReadbackWait(device, readback);
	}
	uint8_t* rgb = rgba ? malloc((size_t) w * h * 3) : NULL;
	bool ok = false;
	if (rgb) {
		for (size_t i = 0; i < (size_t) w * h; i++) {
			memcpy(rgb + 3 * i, rgba + 4 * i, 3);
		}
		printf("GPU picture: %dx%d, crc %08x\n", w, h, crc32(0, rgb, (size_t) w * h * 3));
		size_t size = 0;
		void* png = path ? tdefl_write_image_to_png_file_in_memory_ex(rgb, w, h, 3, &size, 6, MZ_FALSE) : NULL;
		FILE* f = png ? fopen(path, "wb") : NULL;
		ok = !path || (f && fwrite(png, 1, size, f) == size);
		if (f && fclose(f)) {
			ok = false;
		}
		mz_free(png);
		free(rgb);
	}
	if (readback) {
		gfxDestroyReadback(device, readback);
	}
	return ok;
}
#endif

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

// The picture as an RGB PNG.
static bool writeShot(const char* path) {
	static uint8_t rgb[MDL_VIDEO_WIDTH * MDL_VIDEO_HEIGHT * 3];
	for (int i = 0; i < MDL_VIDEO_WIDTH * MDL_VIDEO_HEIGHT; i++) {
		rgb[3 * i] = (uint8_t) (mdlVideo[i] >> 16);
		rgb[3 * i + 1] = (uint8_t) (mdlVideo[i] >> 8);
		rgb[3 * i + 2] = (uint8_t) mdlVideo[i];
	}
	size_t size = 0;
	void* png = tdefl_write_image_to_png_file_in_memory_ex(rgb, MDL_VIDEO_WIDTH, MDL_VIDEO_HEIGHT, 3, &size, 6, MZ_FALSE);
	FILE* f = png ? fopen(path, "wb") : NULL;
	bool const ok = f && fwrite(png, 1, size, f) == size;
	if (f && fclose(f)) {
		return false;
	}
	mz_free(png);
	return ok;
}

// A WAV file's header for 16-bit stereo at the core's rate, with bytes of samples after it.
static void writeWavHeader(FILE* f, uint32_t bytes) {
	uint8_t h[44];
	uint32_t const rate = MDL_AUDIO_RATE;
	memcpy(h, "RIFF", 4);
	uint32_t v = 36 + bytes;
	memcpy(h + 4, (uint8_t[]) {(uint8_t) v, (uint8_t) (v >> 8), (uint8_t) (v >> 16), (uint8_t) (v >> 24)}, 4);
	memcpy(h + 8, "WAVEfmt ", 8);
	memcpy(h + 16, (uint8_t[]) {16, 0, 0, 0, 1, 0, 2, 0}, 8);
	memcpy(h + 24, (uint8_t[]) {(uint8_t) rate, (uint8_t) (rate >> 8), (uint8_t) (rate >> 16), 0}, 4);
	v = rate * 4;
	memcpy(h + 28, (uint8_t[]) {(uint8_t) v, (uint8_t) (v >> 8), (uint8_t) (v >> 16), (uint8_t) (v >> 24)}, 4);
	memcpy(h + 32, (uint8_t[]) {4, 0, 16, 0}, 4);
	memcpy(h + 36, "data", 4);
	memcpy(h + 40, (uint8_t[]) {(uint8_t) bytes, (uint8_t) (bytes >> 8), (uint8_t) (bytes >> 16), (uint8_t) (bytes >> 24)}, 4);
	fwrite(h, 1, sizeof(h), f);
}

static double seconds(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (double) t.tv_sec + ((double) t.tv_nsec / 1e9);
}

int main(int argc, char** argv) {
	static const char usage[] = "usage: mdlrun [-f frames] [-t trace] [-tio trace] [-ttgp trace] [-tsnd trace] [-ts frame] "
		"[-shot png] [-mame285] [-q] [-wav file] [-statetest frame] [-input file] [-save file] [-state file] [-from file] [-drawthread] [-soundthread] "
		"[-frameline lines] [-pictures] [-picturelog file] [-tdrive trace] [-mamedrive] [-mode exact|balanced|fast] [-gpu gl|vulkan] [-scale n] [-smooth] [-speed] [-fastcores] [-ahead n] [-aheadwrong] set.zip\n";
	long frames = 0, traceStart = 0, stateFrame = -1;
	const char* path = NULL;
	const char* tracePath = NULL;
	const char* ioTracePath = NULL;
	const char* tgpTracePath = NULL;
	const char* sndTracePath = NULL;
	const char* wavPath = NULL;
	FILE* pictureLog = NULL;
	long ahead = 0;
	bool aheadWrong = false;
	uint8_t* aheadState = NULL;
	const char* shotPath = NULL;
	const char* gpuName = NULL;
	int scaleAsked = 1;
	const char* inputPath = NULL;
	const char* savePath = NULL;
	const char* statePath = NULL;
	const char* fromPath = NULL;
	bool quiet = false, drawThread = false, soundThread = false, pictures = false, speed = false, fastCores = false;
	long frameLines = -1;
	enum MdlMode mode = MDL_EXACT;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-f") && i + 1 < argc) {
			frames = strtol(argv[++i], NULL, 0);
		} else if (!strcmp(argv[i], "-t") && i + 1 < argc) {
			tracePath = argv[++i];
		} else if (!strcmp(argv[i], "-tio") && i + 1 < argc) {
			ioTracePath = argv[++i];
		} else if (!strcmp(argv[i], "-ttgp") && i + 1 < argc) {
			tgpTracePath = argv[++i];
		} else if (!strcmp(argv[i], "-tsnd") && i + 1 < argc) {
			sndTracePath = argv[++i];
		} else if (!strcmp(argv[i], "-wav") && i + 1 < argc) {
			wavPath = argv[++i];
		} else if (!strcmp(argv[i], "-shot") && i + 1 < argc) {
			shotPath = argv[++i];
		} else if (!strcmp(argv[i], "-ts") && i + 1 < argc) {
			traceStart = strtol(argv[++i], NULL, 0);
		} else if (!strcmp(argv[i], "-save") && i + 1 < argc) {
			savePath = argv[++i];
		} else if (!strcmp(argv[i], "-from") && i + 1 < argc) {
			fromPath = argv[++i];
		} else if (!strcmp(argv[i], "-state") && i + 1 < argc) {
			statePath = argv[++i];
		} else if (!strcmp(argv[i], "-input") && i + 1 < argc) {
			inputPath = argv[++i];
		} else if (!strcmp(argv[i], "-statetest") && i + 1 < argc) {
			stateFrame = strtol(argv[++i], NULL, 0);
		} else if (!strcmp(argv[i], "-q")) {
			quiet = true;
		} else if (!strcmp(argv[i], "-ahead") && i + 1 < argc) {
			ahead = strtol(argv[++i], NULL, 10);
		} else if (!strcmp(argv[i], "-aheadwrong")) {
			aheadWrong = true;
		} else if (!strcmp(argv[i], "-fastcores")) {
			fastCores = true;
		} else if (!strcmp(argv[i], "-speed")) {
			speed = true;
		} else if (!strcmp(argv[i], "-drawthread")) {
			drawThread = true;
		} else if (!strcmp(argv[i], "-soundthread")) {
			soundThread = true;
		} else if (!strcmp(argv[i], "-frameline") && i + 1 < argc) {
			frameLines = strtol(argv[++i], NULL, 0);
		} else if (!strcmp(argv[i], "-gpu") && i + 1 < argc) {
			gpuName = argv[++i];
		} else if (!strcmp(argv[i], "-scale") && i + 1 < argc) {
			scaleAsked = atoi(argv[++i]);
		} else if (!strcmp(argv[i], "-pictures")) {
			pictures = true;
		} else if (!strcmp(argv[i], "-picturelog") && i + 1 < argc) {
			if (!(pictureLog = fopen(argv[++i], "w"))) {
				fprintf(stderr, "mdlrun: %s couldn't be written\n", argv[i]);
				return 1;
			}
		} else if (!strcmp(argv[i], "-mode") && i + 1 < argc && (!strcmp(argv[i + 1], "exact") || !strcmp(argv[i + 1], "balanced") ||
			!strcmp(argv[i + 1], "fast"))) {
			i++;
			mode = !strcmp(argv[i], "fast") ? MDL_FAST : !strcmp(argv[i], "balanced") ? MDL_BALANCED : MDL_EXACT;
		} else if (!strcmp(argv[i], "-smooth")) {
			mdlSmooth(true);
		} else if (!strcmp(argv[i], "-mame285")) {
			model1Mame285 = true;
		} else if (!strcmp(argv[i], "-mamedrive")) {
			driveMameAdc = true;
		} else if (!strcmp(argv[i], "-tdrive") && i + 1 < argc) {
			driveTrace = fopen(argv[++i], "w");
			if (!driveTrace) {
				fprintf(stderr, "mdlrun: can't write %s\n", argv[i]);
				return 1;
			}
		} else if (argv[i][0] != '-' && !path) {
			path = argv[i];
		} else {
			fprintf(stderr, "%s", usage);
			return 2;
		}
	}
	if (!path || (stateFrame >= 0 && stateFrame >= frames)) {
		fprintf(stderr, "%s", usage);
		return 2;
	}
	FILE* trace = NULL;
	FILE* ioTrace = NULL;
	FILE* tgpTrace = NULL;
	FILE* sndTrace = NULL;
	FILE* wav = NULL;
	if (tracePath && !(trace = fopen(tracePath, "w"))) {
		fprintf(stderr, "mdlrun: %s couldn't be written\n", tracePath);
		return 1;
	}
	if (ioTracePath && !(ioTrace = fopen(ioTracePath, "w"))) {
		fprintf(stderr, "mdlrun: %s couldn't be written\n", ioTracePath);
		return 1;
	}
	if (tgpTracePath && !(tgpTrace = fopen(tgpTracePath, "w"))) {
		fprintf(stderr, "mdlrun: %s couldn't be written\n", tgpTracePath);
		return 1;
	}
	if (sndTracePath && !(sndTrace = fopen(sndTracePath, "w"))) {
		fprintf(stderr, "mdlrun: %s couldn't be written\n", sndTracePath);
		return 1;
	}
	if (wavPath && !(wav = fopen(wavPath, "wb"))) {
		fprintf(stderr, "mdlrun: %s couldn't be written\n", wavPath);
		return 1;
	}
	enum { EVENTS_MAX = 4096 };
	static struct {
		long frame;
		int pad;
		struct MdlPad state;
	} events[EVENTS_MAX];
	int eventCount = 0;
	if (inputPath) {
		FILE* f = fopen(inputPath, "r");
		if (!f) {
			fprintf(stderr, "mdlrun: %s couldn't be read\n", inputPath);
			return 1;
		}
		char line[256];
		while (fgets(line, sizeof(line), f) && eventCount < EVENTS_MAX) {
			unsigned buttons;
			int x = 0, y = 0, l2 = 0, r2 = 0, rx = 0, ry = 0;
			if (sscanf(line, "%ld %d %x %d %d %d %d %d %d", &events[eventCount].frame, &events[eventCount].pad, &buttons, &x, &y, &l2, &r2,
					&rx, &ry) >= 3 &&
				events[eventCount].pad >= 0 && events[eventCount].pad < MDL_PADS) {
				events[eventCount].state = (struct MdlPad) {(uint16_t) buttons, (int16_t) x, (int16_t) y, (int16_t) l2, (int16_t) r2,
					(int16_t) rx, (int16_t) ry};
				eventCount++;
			}
		}
		fclose(f);
	}
	uint32_t wavBytes = 0;
	if (wav) {
		writeWavHeader(wav, 0);
	}
	char problem[512];
	mdlMode(mode);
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
	if (gpuName) {
#ifdef ARQ_MDL_GPU
		char error[512] = "";
		gpuScale = scaleAsked < 1 ? 1 : scaleAsked > 8 ? 8 : scaleAsked;
		if (!strcmp(gpuName, "vulkan")) {
			device = gfxVkCreate(&(struct GfxVkOptions) { .application = "mdlrun", .log = gfxSaid }, error, sizeof(error));
		} else if (!strcmp(gpuName, "gl")) {
			egl = gfxEglCreate(false, error, sizeof(error));
			device = egl ? gfxEglDevice(egl, &(struct GfxGlOptions) { .log = gfxSaid, .zeroToOne = true }, error, sizeof(error)) : NULL;
		} else {
			snprintf(error, sizeof(error), "-gpu takes vulkan or gl");
		}
		scene = calloc(1, sizeof(*scene));
		gpu = device && scene ? m2gpuCreate(device, gpuScale, error, sizeof(error)) : NULL;
		gpu3 = gpu ? m3gpuCreate(device, gpuScale, error, sizeof(error)) : NULL;
		gpuPicture = gpu && gpu3 ? gfxCreateTexture(device, &(struct GfxTextureInfo) { MDL_VIDEO_WIDTH * gpuScale, MDL_VIDEO_HEIGHT * gpuScale,
			GFX_FORMAT_RGBA8, GFX_TEXTURE_TARGET, 1 }) : NULL;
		if (!gpuPicture) {
			fprintf(stderr, "mdlrun: no GPU renderer: %s\n", error[0] ? error : gfxError(device));
			return 1;
		}
		sceneOn = mdlScene(scene);
		scene3 = sceneOn || !mdlScene3(NULL) ? NULL : calloc(1, sizeof(*scene3));
		scene3On = scene3 && mdlScene3(scene3);
		printf("GPU: %s, at %dx%s\n", gfxCaps(device)->renderer, gpuScale, sceneOn || scene3On ? "" : " (Model 1: the CPU's pictures)");
#else
		fprintf(stderr, "mdlrun: built without the GPU renderer (ARQ_MDL_GPU)\n");
		return 1;
#endif
	}
	for (int r = 0; r < MDL_REGIONS && !quiet; r++) {
		if (mdlGame.region[r].data) {
			printf("region %-16s 0x%07x bytes, crc %08x\n", mdlRegionTags[r], mdlGame.region[r].size,
				crc32(0, mdlGame.region[r].data, mdlGame.region[r].size));
		}
	}
	if (savePath && mdlSaveSize()) {
		FILE* f = fopen(savePath, "rb");
		if (f) {
			size_t const got = fread(mdlSaveData(), 1, mdlSaveSize(), f);
			fclose(f);
			printf("save: %zu bytes read from %s\n", got, savePath);
		}
	}
	if (fromPath) {
		size_t const size = mdlStateSize();
		uint8_t* const from = malloc(size);
		FILE* f = from ? fopen(fromPath, "rb") : NULL;
		bool const read = f && fread(from, 1, size, f) == size;
		if (f) {
			fclose(f);
		}
		if (!read || !mdlStateLoad(from, size)) {
			fprintf(stderr, "mdlrun: %s isn't a state of this set\n", fromPath);
			return 1;
		}
		free(from);
	}
	if (fastCores) {
		mdlThreadFastCores(true);
	}
	if ((drawThread || frameLines >= 0) && model2Active) {
		model2SetDrawing(frameLines >= 0 ? (int) frameLines : drawThread ? M2_DRAW_LINES : 0, drawThread);
	} else if (model3Active) {
		model3SetDrawing(drawThread);
	} else if (drawThread || frameLines >= 0) {
		model1SetDrawing(frameLines >= 0 ? (int) frameLines : drawThread ? M1_DRAW_LINES : 0, drawThread);
	}
	model1sndThread(soundThread);
	uint32_t sound = 0, soundFromState = 0, everyPicture = 0;
	uint32_t gpuFirst = 0, gpuEnd = 0;  // (the GPU's pictures at the state's frame and the last, for the state test)
	uint8_t* state = NULL;
	size_t stateSize = 0;
	struct MdlPad padsAtState[MDL_PADS];
	enum { SPEED_RUN = 60, SPEED_SKIP = 20 };
	double starts[SPEED_RUN] = {0}, speedStart = 0, slowest = 0;
	long slowestAt = 0;  // (-speed: the last frames' starts, in seconds)
	for (long f = 0; f < frames; f++) {
		if (speed) {
			double const now = seconds();
			if (f == SPEED_SKIP) {
				speedStart = now;
			}
			if (f >= SPEED_SKIP + SPEED_RUN && now - starts[f % SPEED_RUN] > slowest) {
				slowest = now - starts[f % SPEED_RUN];
				slowestAt = f - SPEED_RUN;
			}
			starts[f % SPEED_RUN] = now;
		}
		if (f == stateFrame) {
			stateSize = mdlStateSize();
			if (!(state = malloc(stateSize))) {
				fprintf(stderr, "mdlrun: out of memory\n");
				return 1;
			}
			mdlStateSave(state);
			memcpy(padsAtState, mdlPads, sizeof(mdlPads));
		}
		for (int e = 0; e < eventCount; e++) {
			if (events[e].frame == f) {
				mdlPads[events[e].pad] = events[e].state;
			}
		}
		if (f == traceStart) {
			model1Trace(trace);
			model2Trace(trace);
			model3Trace(trace);
			model1ioTrace(ioTrace);
			model1TraceTgp(tgpTrace);
			model2TraceTgp(tgpTrace);
			model1sndTrace(sndTrace);
			model2sndTrace(sndTrace);
		}
		driveTraceFrame = (uint32_t) f;
		mdlRunFrame();
#ifdef ARQ_MDL_GPU
		if (gpu) {
			gpuFrame();
			if (f == stateFrame) {
				gpuFirst = gpuCrc();
			}
		}
#endif
		sound = crc32(sound, mdlAudio, mdlAudioCount * 2 * sizeof(int16_t));
		if (pictures) {
			everyPicture = crc32(everyPicture, mdlVideo, sizeof(mdlVideo));
		}
		if (pictureLog) {
#ifdef ARQ_MDL_GPU
			fprintf(pictureLog, "%08x%s", gpu ? gpuCrc() : crc32(0, mdlVideo, sizeof(mdlVideo)), ahead > 0 ? " " : "\n");
#else
			fprintf(pictureLog, "%08x%s", crc32(0, mdlVideo, sizeof(mdlVideo)), ahead > 0 ? " " : "\n");
#endif
		}
		// ARQMDL_SHOTS=<every>[,<first>]: a picture every so many frames, shot-<frame>.png
		{
			static long every = -1, first;
			if (every < 0) {
				const char* e = getenv("ARQMDL_SHOTS");
				every = e ? strtol(e, NULL, 10) : 0;
				first = e && strchr(e, ',') ? strtol(strchr(e, ',') + 1, NULL, 10) : 0;
			}
			if (every > 0 && f + 1 >= first && (f + 1 - first) % every == 0) {
				char name[32];
				snprintf(name, sizeof(name), "shot-%05ld.png", (long) f + 1);
				writeShot(name);
			}
		}
		if (state) {
			soundFromState = crc32(soundFromState, mdlAudio, mdlAudioCount * 2 * sizeof(int16_t));
		}
		if (wav) {
			// Little-endian samples, as the machines this runs on store them.
			wavBytes += (uint32_t) fwrite(mdlAudio, 2 * sizeof(int16_t), mdlAudioCount, wav) * 2 * sizeof(int16_t);
		}
		if (ahead > 0) {
			size_t const size = mdlStateSize();
			struct MdlPad pads[MDL_PADS];
			memcpy(pads, mdlPads, sizeof(pads));
			if (!aheadState && !(aheadState = malloc(size))) {
				fprintf(stderr, "mdlrun: out of memory\n");
				return 1;
			}
			mdlStateSave(aheadState);
			if (aheadWrong) {
				mdlPads[0].buttons ^= 0x1ff;  // (B, Y, Select, Start, the d-pad and A)
			}
			for (long a = 0; a < ahead; a++) {
				mdlRunFrame();
#ifdef ARQ_MDL_GPU
				if (gpu) {
					gpuFrame();
				}
#endif
			}
			if (pictureLog) {
#ifdef ARQ_MDL_GPU
				fprintf(pictureLog, "%08x\n", gpu ? gpuCrc() : crc32(0, mdlVideo, sizeof(mdlVideo)));
#else
				fprintf(pictureLog, "%08x\n", crc32(0, mdlVideo, sizeof(mdlVideo)));
#endif
			}
			if (!mdlStateLoad(aheadState, size)) {
				fprintf(stderr, "mdlrun: the state from before the frames ahead wasn't taken\n");
				return 1;
			}
			memcpy(mdlPads, pads, sizeof(pads));
		}
	}
	if (frames > 0) {
		printf("%ld frames: picture %08x, sound %08x\n", frames, crc32(0, mdlVideo, sizeof(mdlVideo)), sound);
		if (pictures) {
			printf("every picture: %08x\n", everyPicture);
		}
		if (model2Active) {
			const struct Model2Counts* c = &model2Counts;
			printf("i960: at %08x; TGP FIFO: %llu empty reads, %llu full writes, %llu words lost; %llu bytes to the "
				"sound board, %llu words to the geometrizer; %llu unmapped accesses (last %08x)\n", c->pc,
				(unsigned long long) c->fifoEmptyReads, (unsigned long long) c->fifoFullWrites,
				(unsigned long long) c->fifoLost,
				(unsigned long long) c->soundBytes, (unsigned long long) c->geoWords, (unsigned long long) c->unmapped,
				c->unmappedAt);
			printf("TGP: %llu cycles run, %llu halted; i960 halted %llu cycles\n", (unsigned long long) c->tgpCycles,
				(unsigned long long) c->tgpHalted, (unsigned long long) c->i960Halted);
			printf("I/O board: %llu Z80 instructions\n", (unsigned long long) model1ioInstructions);
			printf("sound board: %llu 68000 instructions\n", (unsigned long long) (model1sndInstructions + model2sndInstructions));
			if (c->fatal || *c->fatalText) {
				printf("i960 stopped: %s\n", c->fatalText);
			}
		}
		if (model3Active) {
			model3Real3dWait();
			const struct Model3Counts* m = &model3Counts;
			printf("PowerPC: %llu instructions, at %08x%s; %llu unmapped accesses (last %08x)\n",
				(unsigned long long) m->instructions, m->pc, model3Stopped() ? " (checkstopped)" : "",
				(unsigned long long) m->unmapped, m->unmappedAt);
			printf("Real3D: %llu display lists, %llu textures, %llu words by DMA, %llu triangles; 53C810: %llu "
				"unknown (last %08x); %llu bytes to the sound board, its 68000 %llu instructions; %llu comm board "
				"accesses\n",
				(unsigned long long) m->displayLists, (unsigned long long) m->textureUploads,
				(unsigned long long) m->dmaWords, (unsigned long long) model3Real3dTriangles, (unsigned long long) m->scsiUnknown, m->scsiUnknownAt,
				(unsigned long long) m->uartBytes, (unsigned long long) model2sndInstructions,
				(unsigned long long) m->commAccesses);
			if (model3SoundSyncs) {
				printf("Sound board thread: caught up %llu times\n", (unsigned long long) model3SoundSyncs);
			}
		}
		const struct Model1Counts* c = &model1Counts;
		if (!model2Active && !model3Active) {
		printf("V60: %llu instructions, at %08x; coprocessor FIFO: %llu empty reads, %llu full writes; %llu bytes "
			"to the sound board\n", (unsigned long long) c->instructions, c->pc, (unsigned long long) c->fifoEmptyReads,
			(unsigned long long) c->fifoFullWrites, (unsigned long long) c->soundBytes);
		printf("TGP: %llu cycles run, %llu halted; V60 halted %llu ticks\n", (unsigned long long) c->tgpCycles,
			(unsigned long long) c->tgpHalted, (unsigned long long) c->v60Halted);
		printf("I/O board: %llu Z80 instructions\n", (unsigned long long) model1ioInstructions);
		printf("sound board: %llu 68000 instructions\n", (unsigned long long) model1sndInstructions);
		const struct Model1VideoCounts* v = &model1VideoCounts;
		printf("video: at most %u quads and %u points a field, %llu dropped; %llu bad addresses, %llu lists cut; "
			"polygon RAM used to word %#x\n", v->quadsMost, v->pointsMost, (unsigned long long) v->dropped,
			(unsigned long long) v->badAddresses, (unsigned long long) v->listsCut, v->polyRamMost);
		if (c->fatal) {
			printf("V60 stopped: %s", c->fatalText);
		}
		}
#ifdef ARQ_MDL_GPU
		if (gpu && !writeGpuShot(shotPath)) {
			fprintf(stderr, "mdlrun: no picture from the GPU%s\n", shotPath ? ", or it couldn't be written" : "");
			return 1;
		}
		if (gpu) {
			shotPath = NULL;
		}
#endif
		if (shotPath && !writeShot(shotPath)) {
			fprintf(stderr, "mdlrun: %s couldn't be written\n", shotPath);
			return 1;
		}
	}
	if (speed && slowest > 0) {
		printf("speed: %.1f frames a second, %.1f in the slowest %d, from frame %ld\n",
			(double) (frames - SPEED_SKIP) / (seconds() - speedStart), SPEED_RUN / slowest, SPEED_RUN, slowestAt);
	}
	model1Trace(NULL);
	model2Trace(NULL);
	model3Trace(NULL);
	model1ioTrace(NULL);
	model1TraceTgp(NULL);
	model2TraceTgp(NULL);
	model1sndTrace(NULL);
	model2sndTrace(NULL);
	if (savePath && mdlSaveSize()) {
		FILE* f = fopen(savePath, "wb");
		if (!f || fwrite(mdlSaveData(), 1, mdlSaveSize(), f) != mdlSaveSize()) {
			fprintf(stderr, "mdlrun: %s couldn't be written\n", savePath);
			return 1;
		}
		fclose(f);
	}
	if (statePath) {
		size_t const size = mdlStateSize();
		void* data = malloc(size);
		FILE* f = fopen(statePath, "wb");
		if (data) {
			mdlStateSave(data);
		}
		if (!data || !f || fwrite(data, 1, size, f) != size) {
			fprintf(stderr, "mdlrun: %s couldn't be written\n", statePath);
			return 1;
		}
		fclose(f);
		free(data);
	}
	int status = 0;
	if (state) {
		uint32_t const picture = crc32(0, mdlVideo, sizeof(mdlVideo));
		uint32_t gpuFirst2 = 0, gpuEnd2 = 0;
#ifdef ARQ_MDL_GPU
		gpuEnd = gpu ? gpuCrc() : 0;
#endif
		uint8_t* end = malloc(stateSize);
		uint8_t* again = malloc(stateSize);
		if (!end || !again) {
			fprintf(stderr, "mdlrun: out of memory\n");
			return 1;
		}
		mdlStateSave(end);
		mdlPower();
		for (int f = 0; f < 5; f++) {
			mdlRunFrame();
		}
		bool const shortRefused = !mdlStateLoad(state, stateSize - 1);
		bool const loaded = mdlStateLoad(state, stateSize);
		mdlStateSave(again);
		bool const sameState = !memcmp(again, state, stateSize);
		uint32_t sound2 = 0;
		memcpy(mdlPads, padsAtState, sizeof(mdlPads));
		for (long f = stateFrame; f < frames; f++) {
			for (int e = 0; e < eventCount; e++) {
				if (events[e].frame == f) {
					mdlPads[events[e].pad] = events[e].state;
				}
			}
			mdlRunFrame();
#ifdef ARQ_MDL_GPU
			if (gpu) {
				gpuFrame();
				if (f == stateFrame) {
					gpuFirst2 = gpuCrc();
				}
			}
#endif
			sound2 = crc32(sound2, mdlAudio, mdlAudioCount * 2 * sizeof(int16_t));
		}
#ifdef ARQ_MDL_GPU
		gpuEnd2 = gpu ? gpuCrc() : 0;
#endif
		uint32_t const picture2 = crc32(0, mdlVideo, sizeof(mdlVideo));
		mdlStateSave(again);
		size_t differ = 0;
		for (size_t i = 0; i < stateSize; i++) {
			differ += again[i] != end[i];
		}
		bool const good = shortRefused && loaded && sameState && picture2 == picture && sound2 == soundFromState &&
			!differ && gpuFirst2 == gpuFirst && gpuEnd2 == gpuEnd;
		printf("state test: %zu bytes saved before frame %ld; %s; from it, picture %08x and sound %08x (%08x "
			"before), %zu bytes of the end's state different: %s\n", stateSize, stateFrame, !loaded ? "not loaded" :
			!shortRefused ? "a short one loaded" : sameState ? "saved again the same" : "saved again different",
			picture2, sound2, soundFromState, differ, good ? "the same" : "DIFFERENT");
#ifdef ARQ_MDL_GPU
		if (gpu) {
			printf("state test, GPU: from it, the first picture %08x (%08x before), the last %08x (%08x before)\n",
				gpuFirst2, gpuFirst, gpuEnd2, gpuEnd);
		}
#endif
		status = good ? 0 : 1;
		free(again);
		free(end);
		free(state);
	}
	if (sndTrace) {
		fclose(sndTrace);
	}
	if (wav) {
		fseek(wav, 0, SEEK_SET);
		writeWavHeader(wav, wavBytes);
		fclose(wav);
	}
	if (tgpTrace) {
		fclose(tgpTrace);
	}
	if (trace) {
		fclose(trace);
	}
	if (ioTrace) {
		fclose(ioTrace);
	}
#ifdef ARQ_MDL_GPU
	if (gpu) {
		mdlScene(NULL);
		mdlScene3(NULL);
		gfxDestroyTexture(device, gpuPicture);
		m2gpuDestroy(gpu);
		m3gpuDestroy(gpu3);
		gfxDestroy(device);
		gfxEglDestroy(egl);
	}
#endif
	mdlUnload();
	return status;
}
