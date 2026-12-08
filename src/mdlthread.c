/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "mdlthread.h"

#include <pthread.h>
#include <stddef.h>
#include <unistd.h>

// The job and the thread's state, all under the mutex. The thread sleeps between jobs: they come a frame
// apart, so a wake-up's few microseconds don't count, and an idle thread leaves its core to the frontend.
static pthread_t thread;
static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t handed = PTHREAD_COND_INITIALIZER;  // a job, or the stop
static pthread_cond_t done = PTHREAD_COND_INITIALIZER;    // the job done
static void (*job)(void);
static bool busy, stopping, started;

static void* threadMain(void* argument) {
	(void) argument;
	pthread_mutex_lock(&mutex);
	for (;;) {
		while (!job && !stopping) {
			pthread_cond_wait(&handed, &mutex);
		}
		if (stopping) {
			break;
		}
		void (*const run)(void) = job;
		pthread_mutex_unlock(&mutex);
		run();
		pthread_mutex_lock(&mutex);
		job = NULL;
		busy = false;
		pthread_cond_signal(&done);
	}
	pthread_mutex_unlock(&mutex);
	return NULL;
}

bool mdlThreadStart(void) {
	if (started) {
		return true;
	}
	if (sysconf(_SC_NPROCESSORS_ONLN) < 2) {
		return false;
	}
	stopping = false;
	busy = false;
	job = NULL;
	started = !pthread_create(&thread, NULL, threadMain, NULL);
	return started;
}

void mdlThreadStop(void) {
	if (!started) {
		return;
	}
	mdlThreadWait();
	pthread_mutex_lock(&mutex);
	stopping = true;
	pthread_cond_signal(&handed);
	pthread_mutex_unlock(&mutex);
	pthread_join(thread, NULL);
	started = false;
}

void mdlThreadRun(void (*run)(void)) {
	pthread_mutex_lock(&mutex);
	job = run;
	busy = true;
	pthread_cond_signal(&handed);
	pthread_mutex_unlock(&mutex);
}

void mdlThreadWait(void) {
	if (!started) {
		return;
	}
	pthread_mutex_lock(&mutex);
	while (busy) {
		pthread_cond_wait(&done, &mutex);
	}
	pthread_mutex_unlock(&mutex);
}
