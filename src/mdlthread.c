/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#define _GNU_SOURCE  // (sched_setaffinity)
#include "mdlthread.h"

#include <pthread.h>
#ifdef __linux__
#include <sched.h>
#include <stdio.h>
#endif
#include <stdatomic.h>
#include <stddef.h>
#include <unistd.h>

// A thread's job and state, under its mutex (busy also atomic, for mdlThreadIdle's look). A thread sleeps
// between jobs: they come a frame or a millisecond apart, so a wake-up's few microseconds don't count, and
// an idle thread leaves its core to the frontend.
static struct MdlThread {
	pthread_t thread;
	pthread_mutex_t mutex;
	pthread_cond_t handed;  // a job, or the stop
	pthread_cond_t done;    // the job done
	void (*job)(void);
	atomic_bool busy;
	bool stopping, started;
} threads[MDL_THREADS] = {
	{.mutex = PTHREAD_MUTEX_INITIALIZER, .handed = PTHREAD_COND_INITIALIZER, .done = PTHREAD_COND_INITIALIZER},
	{.mutex = PTHREAD_MUTEX_INITIALIZER, .handed = PTHREAD_COND_INITIALIZER, .done = PTHREAD_COND_INITIALIZER},
};

static void* threadMain(void* argument) {
	struct MdlThread* const t = argument;
	pthread_mutex_lock(&t->mutex);
	for (;;) {
		while (!t->job && !t->stopping) {
			pthread_cond_wait(&t->handed, &t->mutex);
		}
		if (t->stopping) {
			break;
		}
		void (*const run)(void) = t->job;
		pthread_mutex_unlock(&t->mutex);
		run();
		pthread_mutex_lock(&t->mutex);
		t->job = NULL;
		atomic_store_explicit(&t->busy, false, memory_order_release);
		pthread_cond_signal(&t->done);
	}
	pthread_mutex_unlock(&t->mutex);
	return NULL;
}

bool mdlThreadStart(int i) {
	struct MdlThread* const t = &threads[i];
	if (t->started) {
		return true;
	}
	if (sysconf(_SC_NPROCESSORS_ONLN) < 2) {
		return false;
	}
	t->stopping = false;
	t->job = NULL;
	atomic_store(&t->busy, false);
	t->started = !pthread_create(&t->thread, NULL, threadMain, t);
	return t->started;
}

void mdlThreadStop(int i) {
	struct MdlThread* const t = &threads[i];
	if (!t->started) {
		return;
	}
	mdlThreadWait(i);
	pthread_mutex_lock(&t->mutex);
	t->stopping = true;
	pthread_cond_signal(&t->handed);
	pthread_mutex_unlock(&t->mutex);
	pthread_join(t->thread, NULL);
	t->started = false;
}

void mdlThreadRun(int i, void (*run)(void)) {
	struct MdlThread* const t = &threads[i];
	pthread_mutex_lock(&t->mutex);
	t->job = run;
	atomic_store(&t->busy, true);
	pthread_cond_signal(&t->handed);
	pthread_mutex_unlock(&t->mutex);
}

void mdlThreadWait(int i) {
	struct MdlThread* const t = &threads[i];
	if (!t->started) {
		return;
	}
	pthread_mutex_lock(&t->mutex);
	while (atomic_load(&t->busy)) {
		pthread_cond_wait(&t->done, &t->mutex);
	}
	pthread_mutex_unlock(&t->mutex);
}

bool mdlThreadIdle(int i) {
	return !atomic_load_explicit(&threads[i].busy, memory_order_acquire);
}

#ifdef __linux__
// A core's speed: its capacity as the kernel's scheduler has it, or without that its highest clock (0: not known)
static long coreSpeed(int core) {
	static const char* const files[] = {"cpu_capacity", "cpufreq/cpuinfo_max_freq"};
	long speed = 0;
	for (int i = 0; i < 2 && speed <= 0; i++) {
		char path[96];
		snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/%s", core, files[i]);
		FILE* const f = fopen(path, "r");
		if (f) {
			if (fscanf(f, "%ld", &speed) != 1) {
				speed = 0;
			}
			fclose(f);
		}
	}
	return speed;
}

void mdlThreadFastCores(bool on) {
	enum { CORES = 64, FEWEST = 4 };
	static cpu_set_t before;
	static bool placed;
	if (on == placed) {
		return;
	}
	if (!on) {
		sched_setaffinity(0, sizeof(before), &before);
		placed = false;
		return;
	}
	if (sched_getaffinity(0, sizeof(before), &before)) {
		return;
	}
	long speed[CORES] = {0}, top = 0;
	for (int i = 0; i < CORES; i++) {
		if (CPU_ISSET(i, &before)) {
			speed[i] = coreSpeed(i);
			top = speed[i] > top ? speed[i] : top;
		}
	}
	// (slow: less than two thirds of the fastest)
	cpu_set_t fast;
	CPU_ZERO(&fast);
	for (int i = 0; i < CORES; i++) {
		if (speed[i] * 3 >= top * 2 && speed[i] > 0) {
			CPU_SET(i, &fast);
		}
	}
	if (CPU_COUNT(&fast) >= FEWEST && CPU_COUNT(&fast) < CPU_COUNT(&before)) {
		placed = !sched_setaffinity(0, sizeof(fast), &fast);
	}
}
#else
void mdlThreadFastCores(bool on) {
	(void) on;
}
#endif
