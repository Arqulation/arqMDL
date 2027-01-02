# Copyright (c) 2026 Magnominus
#
# SPDX-License-Identifier: GPL-2.0-or-later

cmake_minimum_required(VERSION 3.16)
project(arqMDL C)
if(NOT CMAKE_BUILD_TYPE)
	set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

set(ARQULATORS_TOOLS ON)
add_subdirectory(arqulators)

# The machine: a set's loading (src/sets.c, with the table tools/mksets.py makes in src/sets.inc) and
# the boards. miniz reads the zips (Arqulators builds it with libchdr) and zlib inflates their files
# (Arqulators' ZLIB::ZLIB); the I/O board's and the digital sound board's Z80s, the sound boards'
# 68000s, Model 1's YM3438 and 2A-CRX's SCSP are Arqulators' (cpu/z80, cpu/m68k, snd/opn, snd/scsp).
add_library(arq_mdl STATIC src/mdl.c src/sets.c src/model1.c src/model2.c src/model1io.c src/model1video.c src/model2video.c
	src/model1snd.c src/model2snd.c src/eeprom93c46.c src/crypt5881.c src/dsb.c src/dsb2.c src/driveboard.c src/m3drive.c src/m3comm.c src/skiboard.c src/mpeg.c src/i8251.c src/multipcm.c src/mdlthread.c
	src/model3.c src/model3video.c src/model3real3d.c src/lsi53c810.c src/rtc72421.c
	src/namco21.c src/namco21main.c src/namco21sub.c src/namco21dsp.c src/c148.c src/cpu/tms320c25/tms320c25.c)
# The i960's recompiler (src/cpu/i960/jit.h), laid out as arqGBA's, with backends for x86-64 and
# AArch64; other hosts get src/cpu/i960/nojit.c, which leaves the board to the exact CPU. It runs Model 2
# in the Balanced and Fast modes (mdlMode); ARQMDL_JIT=0 in the environment turns it off, and
# ARQMDL_JIT=1 has it run in Exact too (where it does just what the exact CPU does), for checking.
option(ARQMDL_JIT "Build the i960 recompiler, where there is a backend for the host" ON)
if(ARQMDL_JIT)
	if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
		target_sources(arq_mdl PRIVATE src/cpu/i960/jit.c src/cpu/i960/decode.c src/cpu/i960/x64/backend.c)
	elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
		target_sources(arq_mdl PRIVATE src/cpu/i960/jit.c src/cpu/i960/decode.c src/cpu/i960/a64/backend.c)
	else()
		target_sources(arq_mdl PRIVATE src/cpu/i960/nojit.c)
	endif()
	target_compile_definitions(arq_mdl PRIVATE ARQMDL_JIT)
endif()
# The PowerPC's recompiler (src/cpu/ppc/jit.h, docs/PPC-RECOMPILER-PLAN.md), laid out as arqGBA's, with
# backends for x86-64 and AArch64; other hosts get src/cpu/ppc/nojit.c. It does just what
# the interpreter does, so it runs in every mode; ARQMDL_PPC_JIT=0 in the environment turns it off.
option(ARQMDL_PPC_JIT "Build the PowerPC recompiler, where there is a backend for the host" ON)
if(ARQMDL_PPC_JIT)
	if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
		target_sources(arq_mdl PRIVATE src/cpu/ppc/jit.c src/cpu/ppc/decode.c src/cpu/ppc/x64/backend.c)
	elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
		target_sources(arq_mdl PRIVATE src/cpu/ppc/jit.c src/cpu/ppc/decode.c src/cpu/ppc/a64/backend.c)
	else()
		target_sources(arq_mdl PRIVATE src/cpu/ppc/nojit.c)
	endif()
	target_compile_definitions(arq_mdl PRIVATE ARQMDL_PPC_JIT)
endif()
# The video's integers wrap as on the x86 MAME runs on (src/model1video.c).
set_source_files_properties(src/model1video.c src/model2video.c PROPERTIES COMPILE_OPTIONS -fwrapv)
target_include_directories(arq_mdl PUBLIC src src/cpu/tms320c25
	PRIVATE arqulators/common arqulators/deps/libchdr/deps/miniz-3.1.1)
# The drawing's own thread (src/mdlthread.c) is a POSIX thread, as Arqulators' are.
find_package(Threads REQUIRED)
target_link_libraries(arq_mdl PUBLIC miniz ZLIB::ZLIB m Threads::Threads PRIVATE arqulators-z80 arqulators-m68k arqulators-opn arqulators-scsp)
# -ffp-contract=off keeps the V60's floating point the same on x86-64 and AArch64 (src/cpu/v60/v60.inc),
# and with it -O3 and link-time optimization (below) give the same results as -O2, faster.
target_compile_options(arq_mdl PRIVATE -O3 -Wall -Wextra -Wno-unused-function -ffp-contract=off)

# The NEC V60, Model 1's main processor: a port of MAME's (src/cpu/v60), built with the board's bus.
# v60test runs it on its own, on programs written from NEC's manual.
add_executable(v60test tests/v60test.c)
target_include_directories(v60test PRIVATE src/cpu/v60)
target_link_libraries(v60test PRIVATE m)
target_compile_options(v60test PRIVATE -O2 -Wall -Wextra -Wno-unused-function -ffp-contract=off)
enable_testing()
add_test(NAME v60test COMMAND v60test)
# v60fuzz makes random tests and runs them on it, for tools/v60fuzz.py to compare with MAME's V60;
# v60fuzz-mame has MAME 0.285's few instructions where the port does otherwise (tools/v60fuzz-mame.inc).
foreach(fuzz v60fuzz v60fuzz-mame)
	add_executable(${fuzz} tools/v60fuzz.c)
	target_include_directories(${fuzz} PRIVATE src/cpu/v60)
	target_link_libraries(${fuzz} PRIVATE m)
	target_compile_options(${fuzz} PRIVATE -O2 -Wall -Wextra -Wno-unused-function -ffp-contract=off)
	target_compile_definitions(${fuzz} PRIVATE NDEBUG)  # as MAME's builds: MAME's asserts are off
endforeach()
target_compile_definitions(v60fuzz-mame PRIVATE V60FUZZ_MAME)

# The Fujitsu MB86233, the geometry processor (the TGP): a port of MAME's (src/cpu/mb86233). mb86233test
# runs it on its own, on small programs whose results were worked out from MAME's.
add_executable(mb86233test tests/mb86233test.c)
target_include_directories(mb86233test PRIVATE src/cpu/mb86233)
target_link_libraries(mb86233test PRIVATE m)
target_compile_options(mb86233test PRIVATE -O2 -Wall -Wextra -Wno-unused-function -ffp-contract=off)
add_test(NAME mb86233test COMMAND mb86233test)

# The Analog Devices ADSP-21062 SHARC, Model 2B-CRX's geometry processor: a port of MAME's interpreter
# (src/cpu/sharc). sharctest runs it on its own, on small programs whose results were worked out from MAME's.
add_executable(sharctest tests/sharctest.c)
target_include_directories(sharctest PRIVATE src/cpu/sharc)
target_link_libraries(sharctest PRIVATE m)
target_compile_options(sharctest PRIVATE -O2 -Wall -Wextra -Wno-unused-function -ffp-contract=off)
add_test(NAME sharctest COMMAND sharctest)
# sharcfuzz checks it against MAME 0.289's own interpreter, in lockstep, on random code (tools/sharcfuzz.cpp).
# It compiles MAME's source, so it is built only when told where that is:
#   cmake -DARQMDL_SHARCFUZZ=<MAME 0.289>/src/devices/cpu/sharc
set(ARQMDL_SHARCFUZZ "" CACHE PATH "MAME 0.289's src/devices/cpu/sharc, to build sharcfuzz against")
if(ARQMDL_SHARCFUZZ)
	enable_language(CXX)
	file(READ tools/sharcfuzz/functions SHARCFUZZ_FUNCTIONS)
	string(STRIP "${SHARCFUZZ_FUNCTIONS}" SHARCFUZZ_FUNCTIONS)
	set(SHARCFUZZ_DIR ${CMAKE_CURRENT_BINARY_DIR}/sharcfuzz-mame)
	file(MAKE_DIRECTORY ${SHARCFUZZ_DIR})
	add_custom_command(OUTPUT ${SHARCFUZZ_DIR}/sharcfuzz-mame.ipp
		COMMAND awk -v "names=${SHARCFUZZ_FUNCTIONS}" -v "out=${SHARCFUZZ_DIR}/sharcfuzz-mame.ipp"
			-f ${CMAKE_CURRENT_SOURCE_DIR}/tools/sharcfuzz/extract.awk ${ARQMDL_SHARCFUZZ}/sharc.cpp
		DEPENDS ${ARQMDL_SHARCFUZZ}/sharc.cpp tools/sharcfuzz/extract.awk tools/sharcfuzz/functions
		VERBATIM)
	add_executable(sharcfuzz tools/sharcfuzz.cpp tools/sharcfuzz-arq.c)
	set_source_files_properties(tools/sharcfuzz.cpp PROPERTIES
		OBJECT_DEPENDS ${SHARCFUZZ_DIR}/sharcfuzz-mame.ipp
		INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/tools/sharcfuzz;${ARQMDL_SHARCFUZZ};${SHARCFUZZ_DIR}"
		COMPILE_OPTIONS "-std=c++20;-fno-strict-aliasing;-Wno-unused-parameter;-Wno-sign-compare")
	set_source_files_properties(tools/sharcfuzz-arq.c PROPERTIES
		INCLUDE_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/src/cpu/sharc)
	target_link_libraries(sharcfuzz PRIVATE m)
	target_compile_options(sharcfuzz PRIVATE -O3 -Wall -Wextra -Wno-unused-function -ffp-contract=off)
	set_target_properties(sharcfuzz PROPERTIES LINKER_LANGUAGE CXX)
endif()

# The Fujitsu MB86235 "TGPx4", Model 2C-CRX's geometry processor: a port of MAME's interpreter
# (src/cpu/mb86235). mb86235test runs it on its own, on small programs whose results were worked out
# from MAME's.
add_executable(mb86235test tests/mb86235test.c)
target_include_directories(mb86235test PRIVATE src/cpu/mb86235)
target_link_libraries(mb86235test PRIVATE m)
target_compile_options(mb86235test PRIVATE -O2 -Wall -Wextra -Wno-unused-function -ffp-contract=off)
add_test(NAME mb86235test COMMAND mb86235test)
# mb86235fuzz checks it against MAME 0.289's own interpreter, in lockstep, on random code
# (tools/mb86235fuzz.cpp). It compiles MAME's source, so it is built only when told where that is:
#   cmake -DARQMDL_MB86235FUZZ=<MAME 0.289>/src/devices/cpu/mb86235
set(ARQMDL_MB86235FUZZ "" CACHE PATH "MAME 0.289's src/devices/cpu/mb86235, to build mb86235fuzz against")
if(ARQMDL_MB86235FUZZ)
	enable_language(CXX)
	file(READ tools/mb86235fuzz/functions MB86235FUZZ_FUNCTIONS)
	string(STRIP "${MB86235FUZZ_FUNCTIONS}" MB86235FUZZ_FUNCTIONS)
	set(MB86235FUZZ_DIR ${CMAKE_CURRENT_BINARY_DIR}/mb86235fuzz-mame)
	file(MAKE_DIRECTORY ${MB86235FUZZ_DIR})
	add_custom_command(OUTPUT ${MB86235FUZZ_DIR}/mb86235fuzz-mame.ipp
		COMMAND awk -v "names=${MB86235FUZZ_FUNCTIONS}" -v "out=${MB86235FUZZ_DIR}/mb86235fuzz-mame.ipp"
			-f ${CMAKE_CURRENT_SOURCE_DIR}/tools/mb86235fuzz/extract.awk ${ARQMDL_MB86235FUZZ}/mb86235.cpp
		DEPENDS ${ARQMDL_MB86235FUZZ}/mb86235.cpp tools/mb86235fuzz/extract.awk tools/mb86235fuzz/functions
		VERBATIM)
	add_executable(mb86235fuzz tools/mb86235fuzz.cpp tools/mb86235fuzz-arq.c)
	set_source_files_properties(tools/mb86235fuzz.cpp PROPERTIES
		OBJECT_DEPENDS ${MB86235FUZZ_DIR}/mb86235fuzz-mame.ipp
		INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/tools/mb86235fuzz;${ARQMDL_MB86235FUZZ};${MB86235FUZZ_DIR}"
		COMPILE_OPTIONS "-std=c++20;-fno-strict-aliasing;-Wno-unused-parameter;-Wno-sign-compare")
	set_source_files_properties(tools/mb86235fuzz-arq.c PROPERTIES
		INCLUDE_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/src/cpu/mb86235)
	target_link_libraries(mb86235fuzz PRIVATE m)
	target_compile_options(mb86235fuzz PRIVATE -O3 -Wall -Wextra -Wno-unused-function -ffp-contract=off)
	set_target_properties(mb86235fuzz PROPERTIES LINKER_LANGUAGE CXX)
endif()

# The PowerPC 603e, Model 3's main processor, written from Motorola's manuals (src/cpu/ppc). ppcfuzz
# checks it against qemu-ppc on random code (it writes a Linux program for qemu-ppc to run, then runs the
# same program itself and compares: tools/ppcfuzz.c).
add_executable(ppcfuzz tools/ppcfuzz.c)
target_include_directories(ppcfuzz PRIVATE src/cpu/ppc)
target_link_libraries(ppcfuzz PRIVATE m)
target_compile_options(ppcfuzz PRIVATE -O2 -Wall -Wextra -Wno-unused-function -ffp-contract=off)
# Where there is a recompiler, "ppcfuzz jit OUT.elf" runs the program through it and the interpreter.
if(ARQMDL_PPC_JIT AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
	target_sources(ppcfuzz PRIVATE src/cpu/ppc/jit.c src/cpu/ppc/decode.c src/cpu/ppc/x64/backend.c)
	target_compile_definitions(ppcfuzz PRIVATE ARQMDL_PPC_JIT)
elseif(ARQMDL_PPC_JIT AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
	target_sources(ppcfuzz PRIVATE src/cpu/ppc/jit.c src/cpu/ppc/decode.c src/cpu/ppc/a64/backend.c)
	target_compile_definitions(ppcfuzz PRIVATE ARQMDL_PPC_JIT)
endif()
# ppctest runs it on its own, for what qemu-ppc can't check (exceptions, translation, the decrementer).
add_executable(ppctest tests/ppctest.c)
target_include_directories(ppctest PRIVATE src/cpu/ppc)
target_link_libraries(ppctest PRIVATE m)
target_compile_options(ppctest PRIVATE -O2 -Wall -Wextra -Wno-unused-function -ffp-contract=off)
add_test(NAME ppctest COMMAND ppctest)
# ppcfptest checks its floating point's quick paths against the full ones, which use the host's environment.
add_executable(ppcfptest tests/ppcfptest.c)
target_include_directories(ppcfptest PRIVATE src/cpu/ppc)
target_link_libraries(ppcfptest PRIVATE m)
target_compile_options(ppcfptest PRIVATE -O2 -Wall -Wextra -Wno-unused-function -ffp-contract=off)
add_test(NAME ppcfptest COMMAND ppcfptest)

# The TMS320C25, the signal processor of Namco's System 21, written from Texas Instruments' guide (src/cpu/tms320c25).
# tms320c25test checks each instruction, flag and way of addressing, and the guide's table of cycles.
add_executable(tms320c25test tests/tms320c25test.c)
target_include_directories(tms320c25test PRIVATE src/cpu/tms320c25)
target_compile_options(tms320c25test PRIVATE -O2 -Wall -Wextra)
add_test(NAME tms320c25test COMMAND tms320c25test)
# System 21's C148s, memory, signal processors' board and save states (src/namco21.h), with no game's files.
add_executable(namco21test tests/namco21test.c)
target_link_libraries(namco21test PRIVATE arq_mdl arqulators-m68k)
target_compile_options(namco21test PRIVATE -Wall -Wextra)
add_test(NAME namco21test COMMAND namco21test)

# The Intel 80960KB, Model 2's main processor: a port of MAME's (src/cpu/i960). i960test runs it on its
# own, on programs written from Intel's manual.
add_executable(i960test tests/i960test.c)
target_include_directories(i960test PRIVATE src/cpu/i960)
target_link_libraries(i960test PRIVATE m)
target_compile_options(i960test PRIVATE -O2 -Wall -Wextra -Wno-unused-function -ffp-contract=off)
add_test(NAME i960test COMMAND i960test)
# i960fuzz makes random tests and runs them on it, for tools/i960fuzz.py to compare with MAME's i960;
# i960fuzz-mame has MAME 0.285's few places where the port does otherwise (tools/i960fuzz-mame.inc).
foreach(fuzz i960fuzz i960fuzz-mame)
	add_executable(${fuzz} tools/i960fuzz.c)
	target_include_directories(${fuzz} PRIVATE src/cpu/i960)
	target_link_libraries(${fuzz} PRIVATE m)
	target_compile_options(${fuzz} PRIVATE -O2 -Wall -Wextra -Wno-unused-function -ffp-contract=off)
	target_compile_definitions(${fuzz} PRIVATE NDEBUG)
endforeach()
target_compile_definitions(i960fuzz-mame PRIVATE I960FUZZ_MAME)

# Model 2's GPU renderer (src/gpu), on Arqulators' gfx: Vulkan, or GL and GLES 3.0. Its shaders are compiled
# to SPIR-V, and to GLSL for GL, as it builds. gfx needs C++ for AMD's Vulkan Memory Allocator, so what
# links it links as C++. mdlrun draws with it with -gpu (needs EGL), so a static mdlrun is built without.
option(ARQ_MDL_GPU "Build the GPU renderer" ON)
set(ARQ_MDL_LINKER_LANGUAGE C)
if(ARQ_MDL_GPU)
	enable_language(CXX)
	arqulators_gfx()
	add_library(arq_mdl_gpu STATIC src/gpu/m2gpu.c src/gpu/m3gpu.c)
	target_link_libraries(arq_mdl_gpu PUBLIC arq_mdl arqulators-gfx)
	target_compile_options(arq_mdl_gpu PRIVATE -O2)
	target_compile_definitions(arq_mdl_gpu PUBLIC ARQ_MDL_GPU)
	arqulators_spirv(arq_mdl_gpu src/gpu/shaders/m2poly.vert src/gpu/shaders/m2poly.frag src/gpu/shaders/m2layer.vert
		src/gpu/shaders/m2layer.frag src/gpu/shaders/m3poly.vert src/gpu/shaders/m3poly.frag
		src/gpu/shaders/m3mix.frag)
	arqulators_spirv(arq_mdl_gpu src/gpu/shaders/m3poly.vert src/gpu/shaders/m3poly.frag PREFIX early_ DEFINES EARLY_DEPTH)
	set(ARQ_MDL_LINKER_LANGUAGE CXX)
endif()

# mdlrun runs a set without a frontend.
add_executable(mdlrun tools/mdlrun.c)
target_link_libraries(mdlrun PRIVATE arq_mdl)
target_include_directories(mdlrun PRIVATE arqulators/deps/libchdr/deps/miniz-3.1.1)
if(ARQ_MDL_GPU)
	target_link_libraries(mdlrun PRIVATE arq_mdl_gpu)
	target_include_directories(mdlrun PRIVATE arqulators/libretro)  # (gfx-vulkan.h's libretro_vulkan.h)
endif()
set_target_properties(mdlrun PROPERTIES LINKER_LANGUAGE ${ARQ_MDL_LINKER_LANGUAGE})

# The libretro core, with Arqulators' libretro pieces.
add_library(arq_mdl_libretro SHARED libretro/libretro.c)
target_link_libraries(arq_mdl_libretro PRIVATE arq_mdl arqulators-libretro)
if(ARQ_MDL_GPU)
	target_link_libraries(arq_mdl_libretro PRIVATE arq_mdl_gpu)
endif()
set_target_properties(arq_mdl_libretro PROPERTIES PREFIX "" C_VISIBILITY_PRESET hidden LINKER_LANGUAGE ${ARQ_MDL_LINKER_LANGUAGE})
if(APPLE)
	# Apple's linker has no version script; it exports by name and refuses undefined names by itself
	target_link_options(arq_mdl_libretro PRIVATE -Wl,-exported_symbol,_retro_*)
else()
	target_link_options(arq_mdl_libretro PRIVATE -Wl,--version-script=${ARQULATORS_LINK_SCRIPT} -Wl,--no-undefined)
endif()

# arq_mdl, the standalone app: Arqulators' (arqulators/app) with the core linked in, named by app.cmake.
option(ARQ_MDL_APP "Build arq_mdl, the standalone SDL2 app" OFF)
if(ARQ_MDL_APP)
	set(APP_LIBS arq_mdl arqulators-libretro)
	if(ARQ_MDL_GPU)
		list(APPEND APP_LIBS arq_mdl_gpu)
	endif()
	arqulators_app(arq_mdl-app DESCRIPTOR ${CMAKE_CURRENT_SOURCE_DIR}/app.cmake
		SOURCES libretro/libretro.c app/hooks.c INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/libretro
		LIBS ${APP_LIBS} VULKAN_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/arqulators/deps/vulkan/include)
	set_target_properties(arq_mdl-app PROPERTIES LINKER_LANGUAGE ${ARQ_MDL_LINKER_LANGUAGE})
endif()

# Link-time optimization for the machine and what runs it: the boards call each other's small functions
# (a processor's time, a sync) on every instruction, across files.
include(CheckIPOSupported)
check_ipo_supported(RESULT ARQ_MDL_IPO OUTPUT ARQ_MDL_IPO_WHY LANGUAGES C)
if(ARQ_MDL_IPO)
	foreach(target arq_mdl mdlrun arq_mdl_libretro arq_mdl-app)
		if(TARGET ${target})
			set_property(TARGET ${target} PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
		endif()
	endforeach()
endif()
