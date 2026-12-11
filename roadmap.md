# What's left: a draft

A draft of arqMDL's remaining work, in the order proposed. The finished steps and each family's
hardware are in `docs/ROADMAP.md`; open questions are in `docs/OPEN-QUESTIONS.md`.

Proposed order: 1, 2, 3, 5, 6, 4, 7, 8, 10. The recompiler comes before the controls because Model 3
isn't playable on a handheld without it.

## Model 3: finishing the board

1. **The Real3D on the GPU.** The second half of step 4. It follows Model 2's design: Arqulators'
   graphics layer, with the software renderer (`src/model3real3d.c`) kept as the fallback and as the
   reference for checks. Its pictures should match the software renderer's except for rounding.
2. **Protection and checks** (step 5).
   - The Real3D's JTAG check, from Supermodel's behaviour (read only, never copied). It holds back a
     Step 2.0 set and a Step 2.1 set, with their clones.
   - The cabinet network check that one Step 2.1 set stops on.
   - The 315-5881 (`src/crypt5881.c`) checked on every set that uses it.
3. **The board errors found while checking the 3D.** One set shows an I/O board error, one a drive
   board error and one a black screen. One link set's network screen shows different status numbers
   from MAME's link-board stub. Each is to be traced against MAME.
4. **Controls, options and states for real play**, as Model 1 and 2 have them: each set's controls
   on the RetroPad, guns and wheels included, and the NVRAM and EEPROM kept between sessions. A
   state is now about 32 MB (the texture RAM is 8 MB of it), so run-ahead is to be tested before it
   is offered.
5. **The PowerPC recompiler** (step 6), laid out like arqGBA's, for AArch64 and x86-64. Without it
   Model 3 can't run at full speed on any device.
6. **Speed on devices.** Steps 1.0 and 1.5 measured on the Pi 5 and the Nova first, then Step 2.x.
   Profile first, and keep every set's picture and sound unchanged, as with Model 1 and 2.

## Model 2 and Model 1: what's still open

7. **Model 2B's speed.** It runs at 0.27-0.41x real time on the Nova's A510 cores. It needs the
   SHARC's idle loop skipped, or a SHARC recompiler.
8. **Model 2's controls, options and drive board** (Model 2's step 5): what's left of it, and a check
   of the core's Vulkan path.
9. **Model 1's options**, only if one turns out to be needed. Model 1 already runs at full speed on
   two Cortex-A55 cores.

## Release

10. **The first arqMDL release**, by the arq release recipe: build the cores and the app, check them
    on the devices, write the notes, and publish once approved.

## Optional

- **A fixed clock for test runs.** Model 3's RTC-72421 takes the computer's time at power-on, so two
  runs of the same build can differ unless they start in the same second. A setting that fixes the
  clock at a set time would make runs repeatable.
