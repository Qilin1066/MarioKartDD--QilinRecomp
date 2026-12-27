# MarioKartDD--QilinRecomp

**Plays on Windows, macOS, Linux and iPad / iPhone (iOS).** The Mac download installs it on your iPad or iPhone. Android (ARM64) is experimental: each release has an APK that builds the game on the phone itself, from your own disc image, with no PC step.

A static recompilation of **Mario Kart: Double Dash!!** (Nintendo, GameCube, 2003) into portable C++23 with a Vulkan 1.3 renderer, for 64-bit Windows, Linux and macOS on x86-64 or ARM64, and for the iPad through the Mac download. Any GPU with a Vulkan 1.3 driver is in scope, down to the Raspberry Pi 4 (Mesa 24.3+). Macs run it through MoltenVK (macOS 14.5 or later, Apple silicon or Intel).

> **No game data is included, and none ever will be.** You need your own copy of the game: the USA release, disc `GM4E01`, revision 0 (the European release, `GM4P01` revision 0, is taken too, experimental: "Your disc" below). You point the game at it the first time you play.

## Your disc

**Expanded support.** Later `GM4E01` and `GM4P01` revisions can use their matching executable build. The European build and later revisions are experimental. The Windows companion launcher opens Arcade GP (USA) and Arcade GP 2 (USA and Japan) in Dolphin's Triforce emulator.

Later revisions of GM4E01 or GM4P01 can use the corresponding build if their executable digest matches.

| Game | Release | Disc ID | Revision | `main.dol` | Standing |
|---|---|---|---|---|---|
| Mario Kart: Double Dash!! | USA | `GM4E01` | 0 | SHA-256 `e96b8578451b9157e2b68fe5e918ebb572940c3ea54d6c8c7d45c24382bf12ae` | supported: played and checked here |
| Mario Kart: Double Dash!! | Europe | `GM4P01` | 0 | SHA-1 `f3bf225dd81cd9eb094fa9f8415f95f6bbcb9d10` | experimental: described from the [decompilation](https://github.com/doldecomp/mkdd) |
| Mario Kart: Double Dash!! | Japan `GM4J01` or a different executable | | | | refused, named with its `main.dol`'s SHA-256 and SHA-1 |

The European release is **experimental**: its `main.dol` must be the one the decompilation records (its SHA-1 above, the decomp's `config/Release_eu`), and every address the port uses in it is described from the decompilation's symbols, or from the USA build's where the decompilation has none (`recomp/src/builds.cpp`, `builds_gm4p01.inc`), with its own library plan (`data/GM4P01/plan.tsv`). The lift and the game check that description against the build's own code, and anything it gets wrong stops with a message naming it rather than playing on. Please [open an issue](https://github.com/Qilin1066/MarioKartDD--QilinRecomp/issues) saying how it goes, with the SHA-256 `qilin identify` prints for it, so that a working copy can be pinned. One download serves both releases: the game chooses its build from `main.dol` when it starts.

- **Saves:** the memory cards (`.gci` files in the data folder's card folders, below, "Settings") are shared between the releases: a release opens another region's save of the game (`GM4E01-*.gci`, `GM4P01-*.gci`) when it has none of its own, so a save carries over. Whether the European release reads the USA save's data, and the reverse, is still to confirm.
- **The European release's console:** a PAL console, at 50 Hz, or at 60 Hz (EuRGB60) with the settings menu's **60 Hz** switch (`mkdd.ini`'s `[console]` `pal60 = true`), set at start-up without the game's own question; it has that switch in place of progressive scan. It has five languages, English, German, French, Spanish and Italian: `[console] language = english|german|french|spanish|italian` in `mkdd.ini`, or the settings menu. The USA release has English only.

- **File types:** a disc image, `.iso`, `.gcm`, `.ciso`, `.gcz`, `.rvz`, `.wia` or `.tgc` (NKit's first format too), one in an archive (`.zip`, `.7z`, `.gz`, `.xz`, `.zst`, `.bz2`) or in parts (`.001`, `.part1`, `.z01`), read by this download itself (GameCube discs aren't encrypted): no Dolphin or anything else to install, and nothing is uploaded.
- **Not read:** an NKit image of a later format than its first (turn it back into an ISO with NKit), and a `.wbfs`, which holds a Wii game.
- **From your own console:** dump your disc as in [Dolphin's guide to ripping games](https://dolphin-emu.org/docs/guides/ripping-games/) (Dolphin's Properties, Info tab, shows the disc's ID and revision).
- **Checking a dump:** the launcher checks it when you choose it, and so can you, in the download folder: `kit\qilin.exe identify <image> --json --build "Mario Kart: Double Dash!! (USA)"` (`kit/qilin` on Linux and macOS). It checks the disc header and `main.dol`'s SHA-256, and for the European release its SHA-1 (above). The right disc says `This is Mario Kart: Double Dash!! (USA), disc GM4E01 revision 0: the right disc.`; the European release says `This is Mario Kart: Double Dash!! (Europe), disc GM4P01 revision 0: experimental. Its main.dol matches the decompilation's (SHA-1 f3bf225d…): …`, with its SHA-256 to report; anything else says what it is, its `main.dol`'s SHA-256 and SHA-1, and what is needed, for example `This is Mario Kart: Double Dash!! for Japan (GM4J01 revision 0), main.dol SHA-256 … (SHA-1 …). Please report it with its SHA-256. This download is for Mario Kart: Double Dash!! (USA), disc GM4E01 revision 0.`

## Mario Kart Arcade GP on Windows

Run **Play Mario Kart Arcade GP.bat** from this checkout and choose Arcade GP (USA), Arcade GP 2 (USA), or Arcade GP 2 (Japan). You can also open the same menu with `"Play Double Dash.bat" -Arcade`, or launch a specific version with `"Play Double Dash.bat" -Arcade gp2-us`. The launcher finds supported ISOs by disc ID in the `ROMs` folder next to the checkout. These games run in Dolphin's Triforce emulator. The native recompilation supports Double Dash.

Use [Dolphin 2512-395 or newer](https://dolphin-emu.org/download/). You can set `QILIN_ARCADE_DOLPHIN` or pass `-DolphinPath` with the path to `Dolphin.exe` or its installation folder. To start a specific game, pass `-Game gp`, `-Game gp2-us`, or `-Game gp2-jp` to the batch file. Use `-RomDirectory` to select a different folder.

The arcade launcher accepts raw ISO and GCM disc images. If it finds more than one copy of a game, the menu asks which file to use. To play an image by path, drop it onto **Play Mario Kart Arcade GP.bat**, pass `-Image "path to game.iso"`, or give the path after `"Play Double Dash.bat" -Arcade`. When you choose an image directly, the launcher looks next to it for `segaboot.gcm`. Use `-RomDirectory` with `-Image` if you keep Segaboot elsewhere.

Run `"Play Mario Kart Arcade GP.bat" -List` for a JSON inventory of detected images, read errors, and the SegaBoot file in the ROMs folder. Listing does not start Dolphin.

In the Windows download, open **Play Double Dash.exe** and select **Play Mario Kart Arcade GP / GP 2 in Dolphin**. You can also open the companion launcher directly under `kit\arcade`. Put the arcade discs in the `ROMs` folder beside `Play Double Dash.exe`.

Open Dolphin directly to configure Coin and Start in its Triforce controller settings. If Dolphin reports that `segaboot.gcm` is missing, click **OK** to continue. Segaboot is required for the cabinet service menus. [Dolphin's Triforce setup guide](https://dolphin-emu.org/blog/2026/02/16/rise-of-the-triforce/#setting-up-dolphin-for-triforce-emulation)

Put your own `segaboot.gcm` in the same folder as the arcade ISOs. The launcher copies it into Dolphin's `Triforce` folder if that profile needs it. Pass `-DolphinUserDirectory` to use a separate Dolphin profile for arcade games. [Dolphin's user directory guide](https://dolphin-emu.org/docs/guides/controlling-global-user-directory/)

A clean cabinet profile may stop at **CAMERA ERROR**. Press **Test** during the device check, go to **Enter Game Test > Game Options**, set the camera to **Off**, and exit the menus to save it. Use **Service** to move through the menus and **Test** to select. Dolphin's default Windows keyboard bindings are **1** for Test, **2** for Service, and **3** for Coin. [Namco's Arcade GP operator manual](https://www.manualslib.com/manual/1303341/Namco-Mario-Kart.html?page=49) · [Dolphin's Arcade GP 2 compatibility notes](https://wiki.dolphin-emu.org/index.php?title=Mario_Kart_Arcade_GP_2#NamCam2)

With Dolphin's default Windows keyboard mapping, press **Enter** to start, **← / →** to steer, **W** to accelerate, **Q** to brake, and **X** to use an item. [Dolphin's Mario Kart arcade input mapping](https://github.com/dolphin-emu/dolphin/blob/2609/Source/Core/Core/HW/Triforce/MarioKartGP.cpp)

## Features

**Picture**

- **Any aspect ratio:** 16:10, 16:9, 21:9, 32:9 or anything up to 4:1, or the screen's own; the cameras are widened (Hor+), so you see more at the sides rather than a stretched picture, with the HUD at the edges, in the middle or stretched. In a race the HUD can also be moved in from the screen's edges (HUD placement Custom: 0-25% across and down, at any shape).
- **Higher resolution:** the game drawn at 1x to 8x the GameCube's 640x480, or at whatever fills the window line for line.
- **Anti-aliasing and upscaling:** MSAA (2x, 4x or 8x: polygons' and cut-outs' edges smoothed), SMAA, AMD FSR 1 upscaling with adjustable sharpening, and AMD FSR 3's temporal anti-aliasing, upscaling and frame generation of the 3D scene (the effects and the HUD drawn whole after it; from render resolution 2x).
- **Draw distance:** Increase the race camera's visibility range up to 16x under **F1 > Display > Draw distance**.
- **Sharper textures and colour:** anisotropic filtering up to 16x, a texture LOD bias (sharper or softer in the distance), and 24-bit colour in place of the console's 18-bit dither.
- **Texture packs:** replacement textures as PNG files at any size, with a dump of the game's own to start from and a reload while the game runs.
- **CRT look:** raster lines and phosphor stripes, if you want the old television back.

**Performance**

- **High frame rates:** your display's own refresh (120, 144 Hz and above) or unlimited, with pictures drawn between the game's frames; races, timers and ghosts keep the game's own 59.94 steps.
- **Lower latency:** each frame is shown as soon as it is drawn. At the game's own frame rate a press shows after about 30 ms instead of 41 on the title screen, and 36 instead of 40 in a race (measured on one computer, without a display).
- **Even frame pacing:** switches a 144 or 165 Hz display to a multiple of 60 Hz in full screen, or follows a G-Sync, FreeSync or VRR display.

**Play**

- **Controllers:** four ports for any SDL3 controller and the keyboard, every control rebound by pressing, rumble for each player.
- **5.1 surround:** decoded from the game's Dolby Surround.
- **Save protection:** memory cards as `.gci` files with a history of previous saves.
- **Settings menu:** in the game (F1 or Esc), pausing it, for every option above; in English, German, French, Spanish, Italian, Dutch or Portuguese.
- **Touch controls:** on Android, an iPad or iPhone, and any touch-screen PC that turns them on; each can be moved by finger.
- **Slow graphics:** a GPU that can't keep up is given fewer pictures and a lower automatic resolution before the game slows down.
- **Platforms:** Windows, Linux on x86-64 and ARM64 (Raspberry Pi 4 and 5 included), macOS on Apple silicon and Intel, and iPad or iPhone through the Mac download.

In F1, tick **Original** to compare the original picture with your current display settings. Untick it to restore your settings.

## Status

The game plays from the disc through the opening movie, the title and every menu into races, a whole cup, time trials with ghosts, split screen and battle, with sound and memory cards. Besides play, the project checks itself with runs without a window (`--headless`) or drawing without one (`--offscreen`), with input played by a script (`docs/input.md`, "Runs without a player"), read from logs, frame dumps and sound dumps.

| Part | State |
|---|---|
| Disc reader | ✅ `.iso`, `.gcm`, `.ciso`, `.gcz`, `.rvz`, `.wia` and `.tgc` images, split ones and extracted folders, read in place; archives unpacked once (`docs/disc.md`) |
| Recompiler (decoder, function discovery, lifter) | ✅ every one of the DOL's 13,472 functions accounted for: 12,755 lifted to C++, 511 replaced, 206 dropped, 0 stubs; differential tests against a reference interpreter: 0 differences (`docs/recompiler-core.md`) |
| Names and the library plan (`data/GM4E01/plan.tsv`) | ✅ names ported from the disc's own map of its debug build; what is lifted, replaced or dropped, library by library (`docs/code-analysis.md`) |
| Runtime: OS, threads, disc, video | ✅ boots and runs every scene tried; a 15-minute unattended run without a stop and without memory growth (`docs/runtime.md`) |
| Memory cards | ✅ slots A and B as `.gci` files, with a history of previous saves; a card pulled out before or during a write behaves as on a GameCube (`docs/saves.md`) |
| Controllers | ✅ four ports, SDL3 controllers and the keyboard (`docs/input.md`) |
| Renderer (GX on Vulkan) | ✅ frame dumps from eight courses in one-, two- and four-view layouts reviewed (`docs/graphics.md`) |
| Sound | ✅ the game's own DSP microcode statically recompiled; checked by numbers (no clipping, agrees with reference decodes) (`docs/audio.md`) |
| Wider pictures | ✅ any aspect ratio, Hor+, with the HUD at the edges, in the middle or stretched (`docs/enhancements.md`) |
| Frame rates above 59.94 | ✅ pictures drawn between the game's frames (`docs/graphics.md`) |
| Window, settings menu, sound output | ✅ with unit tests |

**What the scripted runs cover.** Booted from an image and from an extracted folder: the progressive-scan question, the opening movie, the title and every menu. A whole 50cc Mushroom Cup Grand Prix, with the award ceremony and the cup saved to the card. Time trials, with the record and the ghost saved; the saved ghost loaded and raced against, its replay matching the run that recorded it to a tenth of a unit for the whole race (the recompiled game is deterministic). Two players on a split screen, two in one kart, a four-player Versus race, a two-player Balloon Battle. Memory cards in slots A and B, the save history, and a card pulled out before and during a write.

**Wider pictures and higher frame rates.** The picture can be any shape: the game's cameras are widened (Hor+), the frame gets whole extra columns at full resolution rather than being stretched, and in the race surveyed nothing is still culled against the old 4:3 edges. Menus and movies stay 4:3 between bars. The game has no time step: its physics, timers and animation all move one fixed step a frame, 59.94 frames a second, and ghosts are recordings of those steps, so it cannot simply be run faster. Frame rates above 59.94 are instead pictures drawn between two of its frames with the positions blended; the game itself is unchanged. They cost no delay: on a 120 Hz display a press shows after 30 ms with them or without (off-screen, `docs/runtime.md`). In every mode the runtime ends each frame as soon as the game has drawn it and reads the input just before the retrace, and at the original frame rate shows it as soon as its picture is certain, which cuts the delay from a press to the picture by about 26 ms on a 120 Hz display and 16 ms at 60 Hz (measured offscreen; `docs/runtime.md`, "Response time").

**Efficiency**, on a Ryzen 7 5800X: the game's threads work about 5.4 ms a frame in a one-view race; turning the game's GPU commands into Vulkan takes about 4.4 ms a frame in a four-player race.

**Limitations:**

- LAN play is there (the settings' `[network]`: an emulated Broadband Adapter whose frames go over UDP between copies of the game, `docs/input.md`); it is experimental.
- The steering wheel is the Logitech Speed Force as the game knows it (`device = wheel`), played with a PC steering wheel (its wheel, pedals and force feedback; `docs/input.md`) or with a controller's stick, A, B, L and R.
- A pipeline the recorded runs never met (a course or effect outside them) is still built the first time it's drawn.

**Platforms.** CI (`.github/workflows/ci.yml`) builds everything except the game's own code (which needs the disc) and runs the tests on Linux x64 (GCC 14 and Clang 19), Linux ARM64 (GCC 14), macOS ARM64 and x64, and Windows x64, with warnings as errors, and every test again on Linux under AddressSanitizer, LeakSanitizer and UndefinedBehaviorSanitizer (the threading tests under ThreadSanitizer too); the downloads are built and checked by `.github/workflows/player-kit.yml`, `player-kit-linux.yml` and `player-kit-macos.yml` (the Windows one cross-built with llvm-mingw, the Linux ones with zig on x86-64 and ARM64, the Mac's universal).

## What it is meant to be

The same requirements and scope as the author's other recompilations (Grabbed by the Ghoulies, Punch-Out!!, Beat the Beat): the game's own program translated ahead of time into C++ (no interpreter, no JIT, no emulator underneath), the console's libraries that touch hardware replaced natively, one Vulkan 1.3 renderer for every platform, and a settings menu over the game. [`docs/roadmap-and-design-targets.md`](docs/roadmap-and-design-targets.md) has the targets and the plan.

## Playing

The game's code is built on your own computer from your own disc, and never distributed. The downloads do that for you; the source build is for working on the project.

Your disc is an image of it as it is: `.iso`, `.gcm`, `.ciso`, `.gcz`, `.rvz`, `.wia` or `.tgc`, also in an archive or in parts (GameCube discs aren't encrypted, so nothing has to be extracted first, and the download reads each itself). WIA and RVZ also support bzip2 compression. NKit's first format is read too. The launcher says which it is and what to do. The launcher can also build and play from an extracted folder containing `sys` and `files`.

### The downloads

Each release on the [Releases page](https://github.com/Qilin1066/MarioKartDD--QilinRecomp/releases) has a download for each system:

| System | Download | Then |
|---|---|---|
| Windows 10 or 11 (64-bit) | `MarioKartDD--QilinRecomp-<version>-windows-x64.zip` | unzip it and double-click **`Play Double Dash.exe`** |
| Linux on x86-64 | `MarioKartDD--QilinRecomp-<version>-linux-x86_64.tar.gz` | unpack it and double-click **`Play Double Dash`** |
| Linux on ARM64 (a Raspberry Pi 4 or 5 with the 64-bit Raspberry Pi OS) | `MarioKartDD--QilinRecomp-<version>-linux-arm64.tar.gz` | the same |
| macOS 14.5 or newer, Apple silicon or Intel | `MarioKartDD--QilinRecomp-<version>-macos.dmg` | drag **Double Dash.app** onto Applications and open it (the first time, allow it in System Settings, Privacy & Security, Open Anyway: it isn't signed by an Apple developer account) |
| iPad or iPhone, iOS 16 or newer | through the Mac download | build the game on the Mac, then **Play on iPad** (needs Xcode and your own Apple ID, a free one included) |
| Android 13 or newer, ARM64 (experimental) | `MarioKartDD--QilinRecomp-<version>-android.apk` | install it on the phone and open **Double Dash**: see [Android](#android) below |

Choose or drag in your disc image, extracted folder, or the `sys/main.dol` inside that folder. The launcher says straight away if it is another game, region or revision. The first start builds the game from it: it takes `main.dol` from the image, recompiles it and the sound processor's program in it into C++, and compiles that with the compiler the download brings (LLVM-MinGW on Windows, zig on Linux; on a Mac, Apple's command line tools, which the launcher offers to install). That takes a few minutes on a desktop PC (an hour or more on a Raspberry Pi 4). After that, Play starts the game at once. The launcher remembers the image (the game reads it while it runs), keeps a cache of compiled files so that an update rebuilds only what changed, and updates itself from the Releases page. Each download's `README.txt` has the details: what's in it, the logs, the Raspberry Pi's settings.

The downloads are made by `.github/workflows/player-kit.yml` (Windows), `player-kit-linux.yml` and `player-kit-macos.yml` from `tools/player-kit/`. The launcher (`tools/player-kit/launcher/`) is the one shared by the QilinRecomp projects, copied unchanged from Toy Commander's; what it knows of this game is `kit/game.txt` (written by `tools/player-kit/games.sh`) and `qilin identify` (`recomp/src/identify.cpp`).

**iPad.** On a Mac with Xcode, the app can also build the game for an iPad (or iPhone) and install it there: **Play on iPad** compiles the same recompiled code for iPadOS, signs the app with your own Apple ID (with a free one it must be installed again every 7 days: Reinstall on iPad) and copies your disc image across. The Mac app carries the runtime built for iPadOS for this (the iOS kit: `tools/player-kit/package-ios-kit.sh`, `ios.cmake`, the Xcode project in `ios/`; `docs/runtime.md`, "iPadOS and iOS"). It is played with a controller, or by touch without one (not tried on a device); saves, settings and `mkdd.log` are in the Files app (On My iPad, Double Dash). CI builds the kit for a device and for the Simulator and runs its self test in an iPad Simulator.

### Android

For Android 13 or newer on ARM64, with your own USA disc image (GM4E01, revision 0; the European GM4P01 revision 0 is taken too, experimental):

- **The APK (every release).** Download `MarioKartDD--QilinRecomp-<version>-android.apk` from the [latest release](https://github.com/Qilin1066/MarioKartDD--QilinRecomp/releases/latest) to the phone and tap it to install (allow installs from your browser or file manager if Android asks). Open **Double Dash**, choose your disc image (`.iso`, `.gcm`, `.ciso`, `.gcz`, `.rvz` or `.wia`) and tap **Build game**: the app copies the image, recompiles the game and compiles it on the phone (several files at a time where the phone has the cores and memory), which takes a while and about 600 MB of free storage. The build goes on in the background, with a notification, if you switch app; if it is interrupted, **Build game** goes on from where it stopped, and after an update of the app it compiles only the files the update changed (as long as the phone has kept the others). Then tap **Play**. If the app closes, or the game stops (on the Nintendo logo, say), tap **Save troubleshooting log** on the app's start screen and attach the file it saves to an [issue](https://github.com/Qilin1066/MarioKartDD--QilinRecomp/issues), with the phone's model: it holds the build's and the game's logs and what the phone says about the app. The APK is signed with the project's key, the same for every release, so a new release installs over the old one and keeps your build, saves and settings. If you installed the earlier on-device preview (`MarioKartDD-on-device-preview.apk`, debug-signed), uninstall it first: Android won't install over it. Before each release CI builds the APK and runs its on-device toolchain (the recompiler, compiler and linker) in an Android emulator (`.github/workflows/android-apk.yml`, `tools/player-kit/build-android-apk.sh`).
- **Build the APK on a Windows PC (older).** [v0.7.0](https://github.com/Qilin1066/MarioKartDD--QilinRecomp/releases/tag/v0.7.0) is the latest release with `MarioKartDD--QilinRecomp-0.7.0-android-setup-windows-x64.zip` (and `-android-arm64.zip` for manual builds on Windows, Linux or macOS, with the 0.7.0 desktop download's tools). Extract the whole zip, open **Set up Double Dash for Android.exe**, choose your game and click **Create Android app**; save **DoubleDash-Android.apk** and install it on your phone. See the [Android instructions](tools/player-kit/android/README.txt).

**Android disclaimer:** a device GPU driver supporting **Vulkan 1.3 is required**. The Android builds are experimental. Touch driving with auto-acceleration can be toggled in the app, and its controls arranged by finger there. A separate Settings button (or Back) opens the F1 menu, which accepts touch. Hold B to release the accelerator and let B go at your chosen start timing. A single Drift button handles drifting; Confirm appears in the game's menus. There is no A button in the driving layout. Controllers are supported too. Neither download contains game code: the APK and the Windows setup both build the game from your own supported disc. Thanks to [JimmyMota for requesting Android support](https://github.com/Qilin1066/MarioKartDD--QilinRecomp/issues/1).

### From the source on Windows

With Visual Studio 2022 (17.10 or newer, with "Desktop development with C++") and Git installed, in the project's folder:

- **`Play Double Dash.bat`** starts the game. The first time it builds it (10 to 40 minutes), asking for your disc.
- **`Update Double Dash.bat`** pulls the latest code, rebuilds what changed and starts the game.

Both run `tools/build-mkdd.ps1`.

### Linux and macOS from the source

```sh
./mkdd.sh --disc path/to/your/disc.iso    # the first time: builds, then starts
./mkdd.sh                                 # after that
./mkdd.sh update                          # git pull, rebuild what changed, start
```

### By hand

```sh
cmake -S . -B build-game -DCMAKE_BUILD_TYPE=Release
cmake --build build-game --target qilin qilin_disc_tool
build-game/qilin identify path/to/your/disc.iso --json        # is it GM4E01 revision 0, with the right main.dol?
build-game/qilin-disc dol  path/to/your/disc.iso build-game/main.dol
cmake -S . -B build-game "-DQILIN_GAME_DOL=$PWD/build-game/main.dol"
cmake --build build-game --parallel --target mkdd           # lifts the game's code and its DSP microcode, then compiles
build-game/mkdd path/to/your/disc.iso
```

### Controls

Four controller ports, each a GameCube controller. Controllers take the ports in the order each first has a button pressed (or as set in the menu), and keep them while unplugged; the keyboard plays the first port. Everything can be changed in the settings menu by pressing the new input, for each player.

| GameCube controller | Controller (an Xbox pad's names) | Keyboard (player 1) |
|---|---|---|
| A | A (the bottom button) | X |
| B | X (the left button) | Z |
| X | B (the right button) | C |
| Y | Y (the top button) | S |
| Z | RB or LB | D |
| L, R (analogue, with their click) | LT, RT | A, Space |
| Start | Start | Enter |
| Control stick | Left stick | Arrow keys |
| C-stick | Right stick | I, K, J, L |
| D-pad | D-pad | T, G, F, H |

The pad's buttons go by where they are, not by their letters: the GameCube's B is beside its large A, where an Xbox pad has X. A pad lettered like a Nintendo one (a Switch Pro controller, Joy-Cons, a GameCube-style pad) goes by its letters instead: its A, B, X and Y are the GameCube's A, B, X and Y. A PlayStation pad goes by position, like an Xbox pad; the menu names each player's inputs as their own controller has them (Cross, L1, ZR).

Controllers that lack something are fitted by themselves: an arcade stick's lever, or the D-pad of a pad without a stick, steers (*The D-pad steers* does the same on any controller); a single Joy-Con held sideways drifts with its right shoulder button (SR) and uses Z with the left; a steering wheel's pedals accelerate and brake, and its right paddle drifts, also without `device = wheel`. What you bind yourself stays.

GameCube controllers: an adapter with a *PC* switch works in that position; Nintendo's own only on Linux (`docs/input.md`).

Two players with a keyboard and one controller: press *Keyboard for player 1, controllers for the others* in the Controls page.

| Key | What |
|---|---|
| F1 or Esc; Back + Start on a controller | The settings menu (the game pauses) |
| F3 | Frame times, top left |
| F9 | Capture the next frames for a bug report (`captures/` in the data folder) |
| F12 | A screenshot, as a PNG (`screenshots/` in the data folder) |
| F11 or Alt+Enter | Full screen |

Any control can be given other keys or controller buttons in the settings menu's Controls page: *Add*, then press the key, button, stick direction or trigger (Esc cancels); click one to remove it, and *Back to the defaults* restores the table above. The choices are kept in `mkdd.ini` in the data folder.

The console's reset button has no key by default (a stray press loses the race being played); give it one in the settings menu's Controls page, "Reset (console button)".

### Settings

The menu has three pages, as in the author's other recompilations.

- **Controls:** which controller plays which port, rumble for each, every control's inputs (keys, a pad's buttons, sticks and triggers, the mouse), the console's reset button, a button for the sound off and on, the sticks' dead zone, where the triggers click, rumble strength; a test of the connected controllers with their battery; touch controls and their size, strength and places.
- **Display:** full screen and on which display; the picture's size (whole multiples, fit, fill); render resolution (following the window, or 1x to 8x of 640x480); MSAA and SMAA anti-aliasing; AMD FSR 1 upscaling with its sharpness; AMD FSR 3 (native, quality, balanced, performance) and its frame generation; a plain or CRT look; vsync and low latency; anisotropic filtering; texture LOD bias; the graphics device; frame times; texture packs (below). 24-bit colour is enabled by default.
- **Game:** volume, sound off, mono, balance and a night mode; sound output (stereo, or 5.1 decoded from the game's Dolby Surround) and device; the console's own settings (sound, progressive scan, whether a component cable is plugged in); the disc drive's speed, for shorter loading (the console's own, 2, 4 or 8 times that, or as fast as your device reads); previous saves; the menu's own language.

Two groups of options go beyond the console: a picture wider than 4:3 (aspect ratio, HUD placement; `docs/enhancements.md`) and frame rates above the game's own 59.94, which are pictures drawn between its frames (`docs/graphics.md`, `docs/runtime.md`).

The settings (`mkdd.ini`, editable by hand), the saves, captures, the pipeline cache and the log live in `qilin/mkdd` in your per-user application data: on Windows `%LOCALAPPDATA%\qilin\mkdd`, on macOS `~/Library/Application Support/qilin/mkdd`, on Linux `~/.local/share/qilin/mkdd` (or under `$XDG_DATA_HOME` when that is set to an absolute path), on an iPad or iPhone `qilin/mkdd` in the app's Documents, on Android in the app's private storage (the app's **Save troubleshooting log** gathers `mkdd.log`; uninstalling the app deletes the saves and settings with it: its **Export saves** button first puts the memory cards (`.gci` files, which Dolphin reads too), previous saves and `mkdd.ini` in a zip wherever you choose). `QILIN_SAVE_DIR` names another folder (the launcher's too), or `MKDD_SAVE_DIR` for the game alone. Send a capture (F9), or `mkdd.log`, with any bug report.

If something doesn't work: [docs/troubleshooting.md](docs/troubleshooting.md) has the launcher's and the game's messages and what helps.

### Texture packs

Replacement textures, as PNG files, drawn in place of the game's own at any size (as Billy Hatcher QilinRecomp has them). To make a pack:

1. Set `texture_dump = true` in `mkdd.ini` (or tick **Dump textures** on the menu's Display page) and play the parts you want to change. Each texture the game draws is saved once to `textures/dump` in the data folder (a file already there is kept). A texture the game rewrites every frame, such as a movie's, is saved a few times and then skipped while it keeps changing.
2. Copy the files you want to change to `textures/load` (folders inside it are fine: one per course, say) and edit them, keeping their names. Any size works: a picture twice as wide and high is drawn with twice the detail. Turn dumping off again.
3. Start the game: every file in `textures/load` is read at start-up (`texture_load = true`, the default), and each replacement is drawn from the first time its texture is, a frame or two after the original while the file is read on a thread of its own. To see an edit while the game runs, save the file and press **Reload texture pack** beside **Load texture packs** on the menu's Display page: the folder is read again and the textures whose files were added, changed (their time or size) or removed are drawn anew once the menu closes; the rest are left as they are.

A file's name is the texture's identity, `<hash>_<format>_<width>x<height>.png`: a hash of the texture's bytes as the game gives them to the GPU (with its format, size and mip level count), its GX format (`I4`, `I8`, `IA4`, `IA8`, `RGB565`, `RGB5A3`, `RGBA8`, `C4`, `C8`, `C14X2`, `CMPR`) and its size. The palette formats (`C4`, `C8`, `C14X2`) add `_<palette hash>`, so the same picture with another palette is a texture of its own. The names are the same on every system and in every version, and the same scheme as Billy Hatcher QilinRecomp's. A pack made for Dolphin works as it is: its files' names (`tex1_...`) are read too, with a `$` for any palette; mip levels in files of their own (`_mip1` ...) aren't, as every level is made from the first. Two files for one texture (the first found is used) or a file that can't be read (the game's own texture is drawn) are named in the log; other files in the folder are ignored. With nothing in `textures/load` and dumping off, textures aren't hashed at all; with a pack, each texture is hashed once when it is loaded, not every frame (the log's `texture packs:` line every five seconds gives the cost and counts). On an iPad the data folder is the app's Documents, in the Files app (On My iPad, Double Dash, `qilin`, `mkdd`): `textures/load` and `textures/dump` are there.

## Building

The whole project (recompiler, runtime and generated code) is C++23. You need CMake 3.25 or newer and one of:

| Compiler | Minimum | Notes |
|---|---|---|
| GCC | 14 | Debian 13 / Raspberry Pi OS (Trixie) and Ubuntu 24.04 (`g++-14`) have it |
| Clang | 19 | Older Clang can't use libstdc++'s `std::expected` |
| Apple Clang | Xcode 16 | |
| MSVC | Visual Studio 2022 17.10 | |

CMake stops with a message if the compiler is older or the target is 32-bit. It fetches the rest at pinned versions and builds it in: SDL3, the Vulkan headers, volk, Dear ImGui, and the few source files of SMAA and AMD FSR 1 that the picture's passes are built from. Running needs a Vulkan 1.3 driver.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

Without game data the build links every runtime source into `mkdd_runtime_check`, a build check rather than a playable program; the tests need no game files. One test opens a real window (controllers through SDL) and so runs only when asked: `QILIN_WINDOW_TESTS=1`. The picture's passes (scaling, the CRT look, SMAA, FSR 1, captures) are tested by drawing offscreen and reading the pixels back, where there is a Vulkan 1.3 device. `-DQILIN_SANITIZE=address,undefined` builds with the sanitizers (GCC, Clang).

The shaders are committed as SPIR-V, so no shader compiler is needed. After changing one, run `tools/build_shaders.py`; it uses a `glslangValidator` on the PATH, or the one `-DQILIN_SHADER_COMPILER=ON` builds (target `qilin_shader_compiler`).

## The tools

Each reads the player's own disc or its `main.dol`; none of their output belongs in the repository.

```sh
build/qilin-disc info|list|extract|dol|verify <image or folder> ...   # the disc (docs/disc.md)
build/qilin identify path/to/disc.iso --json               # what an image is, as the downloads' launcher asks
build/qilin info     path/to/main.dol [--json info.json]   # SHA-256, supported build, entry point, sections
build/qilin insns    path/to/main.dol [-o listing.txt]     # every word of the code, decoded
build/qilin cfg      path/to/main.dol [--json cfg.json]    # function discovery and control flow
build/qilin coverage path/to/main.dol [--list]             # every word: code, padding, data or unknown
build/qilin suspects path/to/main.dol                      # functions with problems, for review
build/qilin lift     path/to/main.dol -o generated --plans data   # the game as C++, with its build's plan (data/<ID>/plan.tsv)
build/qilin-dsp lift path/to/main.dol -o dsp_ucode.cpp     # the DSP microcode in it as C++ (docs/audio.md)
```

`tools/analysis/port_symbols.py` ports the names in the disc's map (of the debug build) to the retail DOL, and `tools/analysis/make_plan.py` writes or checks `data/GM4E01/plan.tsv` from them (`docs/code-analysis.md`); `hardware_access.py` lists the code's hardware accesses by library (`docs/runtime-analysis.md`); `tools/check/verify_decoder.py` compares the decoder with GNU objdump.

## Layout

| Path | What |
|---|---|
| `recomp/` | The recompiler: DOL loader, decoder, function discovery, lifter, the `qilin` tool; the DSP microcode's lifter (`qilin-dsp`); their tests |
| `disc/` | The disc reader and the `qilin-disc` tool |
| `runtime/` | The guest CPU state, the guest address space, system and error reporting for lifted code |
| `host/` | The platform layer: window, Vulkan presentation and the picture's passes, controllers, sound output, captures, paths |
| `mkdd/` | The game's runtime: OS, disc, video, controllers, memory cards, the GX renderer, sound, settings and the menu |
| `data/GM4E01/`, `data/GM4P01/` | `plan.tsv`: what is lifted, replaced or dropped, library by library (GM4P01's derived from the decompilation) |
| `tools/` | Checks, analysis scripts, the shader build, the downloads' packaging and their launcher (`tools/player-kit/`), launcher tests |
| `docs/` | Design targets and roadmap, naming, prior art, and a note for each part |

Before changing anything, read [docs/shared-lessons.md](docs/shared-lessons.md): how faults are found, how improvements are judged, and what each fault taught, for all 18 sister ports.

## Versions and changes

Releases are tagged `vX.Y.Z`, and every release is recorded in [`CHANGELOG.md`](CHANGELOG.md). The version lives in one place, `project(... VERSION ...)` in `CMakeLists.txt`, and `qilin --version` prints it. 1.0.0 will be the first build that plays the whole game.

## Licence

All rights reserved. No licence is granted for this project's own code or documentation: nobody may use, copy, change or distribute it without the owner's explicit written permission ([LICENSE](LICENSE)). Previously released versions remain subject to the licenses under which they were distributed. The dependencies CMake fetches keep their own: SDL3 (zlib), the Vulkan headers (Apache-2.0 or MIT), volk (MIT), Dear ImGui (MIT), SMAA (MIT; Jorge Jimenez, Jose I. Echevarria, Belen Masia, Fernando Navarro, Diego Gutierrez) and AMD FidelityFX FSR 1 (MIT). The last two are also in the repository in compiled form, as SPIR-V (`host/src/post_shaders.inc`), as is AMD FSR 3.1.6 from the FidelityFX SDK v2.4.0 (MIT, `third_party/fsr3`: `mkdd/src/fsr3/`, compiled by `tools/fsr3_sdk.py`). Each download carries each licence under `LICENSES/`, with those of what it adds: the compiler it brings (LLVM-MinGW, zig with the libraries it bundles), MoltenVK in the Mac's app, and the PAL symbol lists in `third_party/mkdd` (CC0) that the library plan's names were checked against.

The Quiver launcher icon (`assets/quiver/icon.png`) is *Mario Kart Double Dash Dock Icon* by [LexiLoo826](https://www.deviantart.com/lexiloo826/art/Mario-Kart-Double-Dash-Dock-Icon-1070862677), used with the artist's permission and credited at their request (`assets/quiver/CREDITS.md`).

Mario Kart: Double Dash!! itself, its code and data, belong to Nintendo and are not covered by anything here: you need your own copy, and nothing built from it may be shared.
