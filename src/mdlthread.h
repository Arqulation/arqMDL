/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// Threads of the machine's own, each running one job at a time while the caller goes on: the board hands
// one a field to draw and runs on, then waits for it at the frame's end; the sound board hands the other
// the sound chips' samples to make. A third draws every other row of Model 2's polygons
// (model2VideoBands), and with a fourth, bands of Model 3's rows.

#ifndef ARQ_MDL_THREAD_H
#define ARQ_MDL_THREAD_H

#include <stdbool.h>

enum { MDL_THREAD_DRAW, MDL_THREAD_SOUND, MDL_THREAD_DRAW2, MDL_THREAD_DRAW3, MDL_THREADS };

// Starts a thread, where the machine has a second core to give it; whether it runs (it may already).
bool mdlThreadStart(int t);
// Stops it, once its job is done.
void mdlThreadStop(int t);
// Hands it a job (the last one handed over must be done). Everything the caller wrote before is there for
// the job.
void mdlThreadRun(int t, void (*job)(void));
// Returns once the job handed over is done (at once if there is none). Everything the job wrote is then
// there for the caller.
void mdlThreadWait(int t);
// Whether the job handed over is done, without waiting (then as mdlThreadWait).
bool mdlThreadIdle(int t);

// Keeps the calling thread, and those started from it after, off the slow cores of a CPU with fast and slow
// ones, where four fast ones or more are left: a frame waits for each of its threads, so one on a slow core
// holds up them all. Off: where it could run before.
void mdlThreadFastCores(bool on);

#endif
