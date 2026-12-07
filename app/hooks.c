/* Copyright (c) 2026 Magnominus
 * SPDX-License-Identifier: GPL-2.0-or-later */

// What arqMDL adds to the shared app (app-hooks.h has what each hook is for).

#include "app-hooks.h"
#include "rc_consoles.h"

// Every set is an arcade board's, which RetroAchievements files under Arcade.
static uint32_t cheevosConsole(const uint8_t* data, size_t size) {
	(void) data;
	(void) size;
	return RC_CONSOLE_ARCADE;
}

const struct AppHooks appHooks = {
	.cheevosConsole = cheevosConsole,
};
