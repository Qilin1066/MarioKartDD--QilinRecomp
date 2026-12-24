# Prior art

What this project builds on or consults, and under which rule. Two rules: no third-party code or text is copied into the repository beyond what this file names (dependencies are fetched by CMake at pinned versions), and no game data, or anything derived from it, is committed.

## 1. Sibling projects (same author)

- **PunchOutWii--QilinRecomp** (Punch-Out!!, Wii). This project was started from its v0.22.0: the recompiler (DOL loader, PowerPC decoder, function discovery, lifter with its differential test), the guest runtime, the GX renderer on Vulkan, the host layer and the settings menu. The Wii and the GameCube share the CPU family, GX and most of the SDK's shape, which is why; what differs (no IOS, no Wii Remote, memory cards for NAND, the DSP's microcode, the disc) was replaced part by part for 0.1.0.
- **GBTGhoulies--QilinRecomp** (Grabbed by the Ghoulies, Xbox). The reference for scope and for the settings menu's options. Its present-pass shader wrappers for SMAA and FSR 1 (`recomp/runtime/gfx/smaa`, `gfx/fsr`), their Vulkan passes and its menu's wording were reused here (`host/src/post.cpp`, `host/shaders/post/`, `mkdd/src/menu.cpp`).
- **BeatTheBeat--QilinRecomp** (Wii): vblank steering in the main loop came from it by way of the Punch-Out project.

## 2. This game

- **The disc's own linker map**, `files/debugInfoS.MAP`: the map of the game's debug build, not of the retail DOL. Same link order and the same SDK library, so SDK functions line up by size; game and JSystem code differ. It names every function with its object file and library. It is game data: it is read from the player's disc by the analysis, and no list ported from it is committed.
- **doldecomp/mkdd** (CC0): a decompilation in progress. Used for names and structure layouts only, with a comment where code relies on it; none of its code is copied.

## 3. Dolphin

The reference for hardware facts (register layouts, formats, timing) and, running the original game, the ground truth for behaviour, picture and sound. Its disc tools are the player's way to convert a compressed image (`.rvz`, `.gcz`) to one this project reads (`disc.md`).

Parts that were written after Dolphin's (GPL-2.0-or-later) and may have been adapted from it were replaced on 24 December 2026, as the next paragraphs say.

**The graphics chip's shaders and what goes with them** were written anew on 24 December 2026, in place of versions that may have been adapted from Dolphin's: `mkdd/shaders/state.glsl`, `gx.vert`, `gx.frag` and `copy.frag`, `mkdd/src/fsr3/fsr3_object_motion.vert` and the SPIR-V of all five; in `mkdd/src/recorder.cpp` the lights, the viewport and scissor, the pixel centre and depth range, and the fog's terms; and in `mkdd/src/renderer.cpp` the table that makes logic operations by blending. They are the author's own rewritten versions from AV-Flipper and Billy Hatcher QilinRecomp, fitted to this renderer from a specification in words, by a writer who had not opened the old versions, their compiled forms or Dolphin's source. The sources are [libogc](https://github.com/devkitPro/libogc)'s `gx.h` and `gx.c` (zlib licence; facts only), [YAGCD](https://www.gc-forever.com/yagcd/), and Nintendo's US patents 6,580,430 (fog), 6,639,595 (lighting), 6,664,958 (Z textures), 7,002,591 (indirect textures), 7,034,828 (the texture environment), 7,061,502 (alpha test), 7,184,059 (copies out of the frame buffer) and 7,307,640 (emboss). Where none of them settles a point, the specification gave the result the old version had, and the comments say "observed": among them the rounding of the colour and alpha combiners, the dither's pattern, the place in a pixel that is sampled, and the order of the bytes in a 16-bit copy of depth. The dither comes after the fog, a change from the old version. The tests' expected values are worked out by hand from the same sources. Releases made before this change contain the old code, and stay under the licences they were distributed with.

**The DSP's address arithmetic, product rounding, boot and control** were written anew on 24 December 2026. The address registers' steps and the product's rounding (`mkdd/src/dsp_core.hpp`) are the author's own from AV-Flipper QilinRecomp. The boot and control part of `mkdd/src/dsp.cpp` (the control register's reset, halt, interrupt, init and init code bits, the ROM's loader and its greeting, the entry for a switch of tasks) was written from a specification in words, by a writer who had not opened the version it replaces or any emulator's source. The facts are from the *GameCube DSP User's Manual*, libogc's `dsp.c` and `system.c` (zlib licence) and what the games' own code does with these registers. These points have no public source:

- The address registers' rings are the manual's for 2^k words. For other sizes one case is known, in the Wii's sound microcode: five words at 0D03 to 0D07 with wrap register 4, where 0D03 comes after 0D07. The ring is therefore taken to end just under a multiple of the next power of two. Steps backward, steps by an index register, steps longer than the ring and addresses under it are our extension of that. This game's microcode has a queue of 48 words at 0280 with wrap register 2F: by this rule it goes through 02BF once and then round 0290 to 02BF, for the writer and the reader alike. Whether the console does so is not known.
- That the interrupt bit reads 1 until the microcode takes the interrupt, and that data memory is kept over a switch of tasks, are known only from the project's earlier version.
- The init code bit stays set for a microsecond: the console's time isn't known, and the code that waits for it has no bound either way.

Two other parts this file named as adapted from it, the floating-point estimates and their test values, are no longer here either:

- **The processor's estimates of 1/x and 1/√x** (`fres`, `frsqrte`, `ps_res`, `ps_rsqrte`) in `runtime/include/qilin/rt/cpu.hpp` are the author's own code, written on 22 December 2026 for AV-Flipper QilinRecomp and used here since 24 December 2026, in place of code adapted from Dolphin's [FloatUtils.cpp](https://github.com/dolphin-emu/dolphin/blob/master/Source/Core/Common/FloatUtils.cpp) (Copyright 2018 Dolphin Emulator Project, GPL-2.0-or-later). The special cases and accuracy are from IBM's *PowerPC 750CL RISC Microprocessor User's Manual* (preliminary version 1.0, 2007). The 64 line segments are computed at compile time as best straight-line fits. How those fits are rounded and divided was worked out by comparing them with the values in Andrew Church's [PowerPC 750CL tests](https://achurch.org/cpu-tests/ppc750cl.s), and all 64 are the same.
- **`store_single`, `store_single_ftz`, `load_single_nan`, `round25`, `madd_single` and their helpers** in the same file were also written anew for AV-Flipper QilinRecomp on 22 December 2026 and are used here since 24 December 2026, to replace versions that appeared to be adapted from Dolphin. They were written from a specification of the hardware's behaviour, by an author who had not opened the old versions or Dolphin's source. Its sources for these are IBM's 750CL manual and Andrew Church's tests. Where neither settles a point (`stfs` of a value too small for a single), the result is the one the old code gave.
- **The rest of the floating point and the divisions** (`divw`, `divwu`; NaN selection, NI flushing, rounding to single, `fadd` to `fnmsub`, `fctiw`, the compares, `lfs`, `psq_l` and `psq_st`) in the same file were written anew on 24 December 2026 from a specification in words, by a writer who had not seen the old functions or Dolphin's source. The sources are IBM's *PowerPC 750CL User's Manual* and *The Programming Environments*, IEEE 754 and Andrew Church's tests. Where none of them settles a point, the result is the one the old code gave, and the comment says "observed". Compared on hundreds of millions of cases, one result changed: `psq_st` of a NaN to an integer type stores the end of the type's range on the NaN's side, as the manual and the tests have it, where it stored 0.
- **Andrew Church's PowerPC 750CL tests** ("No copyright is claimed on this file"): the segment values and individual results in `recomp/tests/tests.cpp` and `recomp/tests/fp/fp_check.py`. The file says its routine was validated on a real Espresso, the Wii U's 750CL-compatible processor. It doesn't say how its author obtained the segment values. They replace the 57 `frsqrte` test pairs from Dolphin's FloatUtilsTest.cpp and TestValues.h (Copyright 2018 and 2021 Dolphin Emulator Project, GPL-2.0-or-later).
- **Releases made before this change contain the old code**, and stay under the licences they were distributed with.

## 4. GNU binutils

The decoder is checked word by word against binutils' PowerPC disassembler (`tools/check/verify_decoder.py`).

## 5. Libraries built in (fetched, pinned)

| Library | Licence | For |
|---|---|---|
| SDL3 | zlib | window, events, controllers, sound output |
| Vulkan-Headers, volk | Apache-2.0 or MIT; MIT | Vulkan, loaded at run time (no SDK needed to build or run) |
| Dear ImGui | MIT | the settings menu |
| SMAA (Jimenez, Echevarria, Masia, Navarro, Gutierrez) | MIT | anti-aliasing: `SMAA.hlsl` and its area and search tables |
| AMD FidelityFX FSR 1 | MIT | upscaling: `ffx_a.h`, `ffx_fsr1.h` (the shaders, and their constants computed on the CPU) |
| glslang (only with `-DQILIN_SHADER_COMPILER=ON`) | BSD-3-Clause and others | regenerating the committed SPIR-V |

SMAA's and FSR's sources are fetched file by file, each checked against a SHA-256 (`host/shaders/post/third_party.txt`). Their shaders are committed only in compiled form (`host/src/post_shaders.inc`), built by `tools/build_shaders.py` from our own wrappers (`host/shaders/post/`) over the fetched sources.

## File formats

The readers of archives and disc images in `disc/` were written by the author (for AV-Flipper QilinRecomp). What they know of the formats comes from:

| Format | Source |
|---|---|
| `.7z`, LZMA, LZMA2 | `7zFormat.txt` and the LZMA specification in the LZMA SDK (public domain) |
| `.xz` | the .xz file format (public domain) |
| `.gz`, deflate | RFC 1952 and RFC 1951 |
| `.zip`, deflate64 | PKWARE's APPNOTE |
| NKit's first format | its author's description of it (the GBAtemp wiki's page NKit/NKitFormat) |
| `.tgc` | the field names in the `nod` library's reader (MIT or Apache-2.0); no code was taken |
| `.chd`, to name it only | libchdr's `chd.h` (BSD-3-Clause) |

The NKit and `.tgc` readers have been tested with images the tests make, not with real ones.
