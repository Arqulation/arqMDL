/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// A thread of the machine's own that runs one job at a time while the caller goes on: the board hands it
// a field to draw and runs on, then waits for it at the frame's end.

#ifndef ARQ_MDL_THREAD_H
#define ARQ_MDL_THREAD_H

#include <stdbool.h>

// Starts the thread, where the machine has a second core to give it; whether it runs (it may already).
bool mdlThreadStart(void);
// Stops it, once its job is done.
void mdlThreadStop(void);
// Hands it a job (the last one handed over must have been waited for). Everything the caller wrote before
// is there for the job.
void mdlThreadRun(void (*job)(void));
// Returns once the job handed over is done (at once if there is none). Everything the job wrote is then
// there for the caller.
void mdlThreadWait(void);

#endif
