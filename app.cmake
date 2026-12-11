# What the standalone app (Arqulators' app/) is for this core: its names, Android package, look and the
# games it opens. CMake writes them into app-info.h for the C code.
set(APP_ID arq_mdl)
set(APP_NAME arqMDL)
set(APP_WORDMARK ARQMDL)
set(APP_ACCENT Magenta)
set(APP_JAVA_PACKAGE org.arq_mdl.app)
set(APP_JAVA_CLASS Arq_mdl)
# Its version, and how it's built: the CMake option that turns it on, and its target.
set(APP_VERSION 0.1)
set(APP_BUILD_OPTION ARQ_MDL_APP)
set(APP_BUILD_TARGET arq_mdl-app)
# For the desktop: what it is, and the files it opens.
set(APP_COMMENT "Sega Model 1, Model 2 and Model 3 arcade emulator")
set(APP_MIME application/zip)
# The boards' screen: the window is a multiple of it.
set(APP_WINDOW 496 384)
# The game list's files: each set is a zip.
set(APP_EXTENSIONS zip)
set(APP_ARCHIVED)
# The systems: each one's key (its folder setting is <key>_folder), name, and the folder names it's
# found by in the Games folder (its key and these, any case). model2 and model3 are ROCKNIX's and
# ES-DE's folders; Model 1 sets have no folder of their own there.
set(APP_SYSTEMS model1 model2 model3)
set(APP_SYSTEM_model1 "Sega Model 1" "model 1" "sega model 1")
set(APP_SYSTEM_model2 "Sega Model 2" "model 2" "sega model 2")
set(APP_SYSTEM_model3 "Sega Model 3" "model 3" "sega model 3")
# The keyboard's default keys, as SDL names them (NONE for none), in libretro's order: B, Y, Select,
# Start, Up, Down, Left, Right, A, X, L, R, L2, R2, L3, R3. APP_BUTTON_NAMES names them in the menus,
# and APP_BUTTON_ORDER lists them by libretro's numbers. The cabinets' controls aren't mapped yet:
# these are the libretro pad's own names.
set(APP_KEYS X Z BACKSPACE RETURN UP DOWN LEFT RIGHT C S Q W A D E R)
set(APP_BUTTON_NAMES B Y Coin Start "D-Pad Up" "D-Pad Down" "D-Pad Left" "D-Pad Right" A X L R L2 R2 L3 R3)
set(APP_BUTTON_ORDER 8 0 9 1 3 2 4 5 6 7 10 11 12 13 14 15)
