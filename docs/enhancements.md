# Enhancements: frame rate, picture shape and the rest

Written 2026-11-25 from the code alone: the game doesn't run in this port yet, so nothing here has been seen working. Every address is in the supported build (GM4E01 rev 0, `main.dol` SHA-256 `e96b8578…`). Names are the debug map's (`debugInfoS.MAP` on the disc) as ported to this build, and doldecomp/mkdd's (CC0) for classes and fields; each function relied on below was read in `qilin insns` output and matches what its name says, and the text says what settled it where that isn't the function's own body. `tools/analysis/enhance_scan.py` answers the questions asked of the listing (callers, references to a data address, float constants and who loads them, a singleton's field); the commands are at the end.

Two findings change the task as it was set:

- **The game has no 30 Hz mode for split screen.** Its logic takes one fixed step per pass of the main loop, the loop waits for one retrace per pass in every mode, and nothing in it looks at the number of players. The only frame-rate switch in the program is a *draw* skip (draw on every second pass, logic on every pass) that LAN play turns on for its fullest configurations. On this port a three- or four-player race therefore runs and draws at 60 with no work at all. (The console may well have missed retraces there; if it did, the game ran slow, because nothing compensates.)
- **There is no time step anywhere.** High frame rates can't come from feeding the game real time as Ghoulies does; they have to come from drawing more pictures than the game computes.

## A. Frame timing

### The main loop

`System::run` (`801D0B5C`, 0x110 bytes, called from `main` `801CC6A8`) is one flat loop with `beginFrame`, `endRender` and `endFrame` inlined into it; the loop's head is `801D0B74`. One pass, in order:

| Address | Call | What it does |
|---|---|---|
| `801D0B74` | `CardMgr::probe`, `DVDGetDriveStatus` and a switch to `ErrorViewApp::call` | housekeeping |
| `801D0BE0` | `GameAudio::Main::frameWork` (`80114878`) if active | the audio's per-pass work |
| `801D0C04` | `JFWDisplay::beginRender` (`8007A984`, through the vtable of `System::mspDisplay`, `[803CBD70]`) | **waits for the retrace**, copies the last picture out, clears the EFB |
| `801D0C0C` | `NetGameMgr::adjustFrame` (`801D8A64`) | LAN: holds the pass until every console's pads for it have arrived |
| `801D0C10` | `Clock::move` (`801CBF4C`) | a 300 Hz wall clock from `OSGetTick` |
| `801D0C1C`, `801D0C24` | `PadMgr::framework`, `NetGameMgr::framework` | pads read here |
| `801D0C28` | `AppMgr::draw` (`801D1B10`) | draws the state the *previous* pass computed |
| `801D0C3C` | `JFWDisplay::endRender` (`8007AE78`) | ends GX work for the picture |
| `801D0C40` | `AppMgr::calc` (`801D1B68`) | **the logic step** |
| `801D0C54` | `JFWDisplay::endFrame` (`8007B1D8`) | waits for the GPU to finish (`JFWDrawDoneAlarm`, `8007BAD0`) |
| `801D0C64` | `MoviePlayer::drawDone` if a movie plays | |

Draw comes before calc: a pass draws what the pass before computed.

**The wait.** `beginRender` calls `waitForTick(mTickRate, mFrameRate)` (`8007B3C4`) with the display's fields `+0x20` and `+0x1C` (`8007AA38`). With a tick rate it sleeps on `OSGetTime`; with none (the case here) it reads retrace counts from `JUTVideo`'s message queue (`[803CAD40] + 0x38`, posted by `JUTVideo::postRetraceProc`, `80023DD8`, from the VI retrace callback) until one reaches `nextCount` (`[803CAE24]`), then sets `nextCount` to that count plus the frame rate (0 counts as 1). The frame rate is set to 1 and the tick rate to 0 where the display is made (`8007A904`, `8007A908`) and **neither is written again**: `enhance_scan.py field 28 803CBD70` and `field 32 803CBD70` find no store through either pointer to the display (`System::mspDisplay` `[803CBD70]`, `JFWDisplay::sManager` `[803CAE08]`), and doldecomp's `setTickRate` inline has no user. So: one pass per retrace, 59.94 a second, in every mode; a pass that overruns a retrace simply starts late, and the game is that much slower.

**The draw skip.** `beginRender` ends by counting passes: `[display+0x3C]` is incremented and compared with `[display+0x38]` (`8007ADA4`-`8007ADDC`); the byte `[display+0x40]` (doldecomp: `mIsWaiting`; it means "this pass draws") is set when the count reaches the interval, and the count restarts. Everything that draws tests the byte: `RaceApp::draw` (`801CD8E8`) calls `RaceMgr::drawRace` only when it's set (`801CD908`), and `beginRender`/`endRender`/`endFrame` skip their EFB and XFB work without it. The interval is written in four places and nowhere else (`enhance_scan.py field 56 803CBD70`):

- 1 at construction (`8007A948`), in `System::reset` (`801D0854`) and in `ErrorViewApp::call` (`801D23E0`);
- 2 in `RaceApp::calc` (`801CD9A4`), as the race starts (state 1 → 2, once `NetGameMgr` reaches state 13), **if the byte `[NetGameMgr+0x12EE]` is set**; back to 1 when the race app ends (`801CDB88`).

That byte is written only by `LANEntry::calc` (`801E5DDC` sets it, `801E5DEC` clears it): set when `[LANEntry+4] == 4` and `[LANEntry+8]` is 7 or more, or is 6 with the byte `[LANEntry+0x15]` not 3 (`801E5DA8`-`801E5DD0`). `LANEntry.cpp` isn't decompiled, so the fields have no names; by their use they are the LAN game's size (consoles, screens or karts). In those configurations the logic still runs every pass (`RaceApp::calc` doesn't test the draw byte) and the picture is drawn every second one: 30 pictures a second over 60 logic steps.

**What decides the rate in three- and four-player split screen: nothing.** `RaceMgr::calcRace` (`80189AF8`), `frameWork` (`80189BB0`), `updateRace` (`80189CA0`) and `drawRace` (`8018922C`) are as doldecomp has them: one step and one draw per call, every camera every time. The console count changes detail instead: `TexLODControl`'s level is 1 for three or more (`RaceMgr`'s constructor), drivers get a second LOD, area lights are off for two or more (`RaceMgr::getProcLevel`). Those are the measures that let the console hold 60, and the code has no other.

### Is anything time-based?

No global step exists, and no table of rate-dependent constants either; rates are literals in the code that uses them.

- **No function is given a time step.** Counted from the mangled names in the symbol list, the game's own libraries have 277 `calc` methods, 264 of them with no argument at all, and 101 `update`, 90 with none; all three `framework` and all three `exec` take none. The 13 `calc` with arguments take a pad, an area, a position, an index or an effect's own parameter (`TWipeBase::calc(int, float, TColor)`, `BombEffectObj::calc(float, float, …)`, `DarkAnmPlayer::calc(int, float)`); the four `frameWork` with arguments are audio managers given speeds and flags. None is a step length: with no global step to pass (next point), there's nothing a caller could give them.
- **No 1/60 constant is loaded anywhere.** `enhance_scan.py floats "1/60" "1/30" "1000/60" "59.94~0.01"` finds 1/60 twice in the data (`802EF3D0`, `802EF3DC`, inside the embedded system archive) with no reference from code, 1/30 loaded by three functions (`DriverModel::SetDriverOffsetPosition`, `Race2D::getGoalRankPos`, `ShoreSoundMgr::setTide`: layout and blend factors), 1000/60 nowhere, and 59.94 only in the movie player's pacing (`PlayControl`) and `JASProbe::stop`.
- **The race clock is a frame counter.** `KartChecker::incTime` (`80186D30`) increments `[checker+0x7C]` and stores `frames × 1000 / 60` as milliseconds in `[+0x84]` (`mulli 1000`, `divw` by 60 at `80186D64`). The same conversion is in `KartChecker::setLapTime` (`80186904`; it also places the line crossing within the frame by stepping along the frame's movement times 0.06, `[803CE8FC]` loaded at `801868C0`: one millisecond's share of a sixtieth of a second), `calcRabbitTime` (`80187600`) and `RaceDirector::doRunning` (`8019FBC0`). Nothing else turns frames into time.
- **Kart physics** (`KartCtrl::DynamicsStage1` `8029FD40`, `DynamicsStage2` `802A01D8`, called once each from `RaceMgr::frameWork`), **items, map objects and effects** (`ItemObjMgr::calc`, `GeographyObjManager::calc`, `JPEffectMgr::calc`, all once per step from `frameWork`/`updateRace`) advance by one implicit step.
- **Animation**: `J3DFrameCtrl::update` (`800571B4`) adds the control's own rate to its frame, per call. **Particles**: `JPAEmitterManager::calc()` (`80081A50`) has no time argument in this JPA.
- **Ghosts and replays are pad recordings**: `PadRecorder::nextFrame`/`framework` store and fetch one `KartPadData` per logic frame (`RaceApp::ctrlRecorder`, `801CDF0C`, between `calcRace` and `updateRace`), and a ghost is that recording run through the physics again. Any change to the step would break every ghost on a memory card, and every record's comparability.
- **LAN is lockstep**: `NetGameMgr::adjustFrame` loops on `VIWaitForRetrace` (`801D8C00`) until all consoles' pads for the frame are in, and, at race phase 17, sums every kart's position into `[NetGameMgr+0]` (`801D8B40`-`801D8B70`): a desynchronisation check. Two consoles must compute identical frames.
- **Real time is used** only by `Clock` (`801CBF4C`: memory-card message waits in `CardAgent`, the logo's timing in `LogoApp`), by the THP movie player and by the audio's own DSP-driven timing.

### Options

**1. Decoupled drawing with interpolation (recommended).** The logic stays exactly as it is, 59.94 steps a second off the VI retrace; the renderer shows pictures between the game's.

*Where.* Two levels were weighed.

- *In the game (J3D)*: run `AppMgr::draw` again with blended matrices in guest memory. J3D here keeps world matrices and the view matrix apart until the draw (`J3DShapeMtxConcatView::loadMtxConcatView_*`, e.g. `800774CC`, multiply the packet's base matrix by the model's draw matrix at draw time), which helps; but particles (JPA and Sato's `stParticle`), the course's own drawing (`Course::drawBase`), `ExModel::simpleDraw` (`801832F0`, which a dozen object classes use) and every 2D element keep their state elsewhere, each would need its own snapshot, and a second run of the draw path isn't free of side effects (the blur screen's feedback, shadow and Z captures). It also costs the game's draw path and our vertex decoding once per shown picture on the guest's thread.
- *In the command stream*: the recorder already turns a frame into draws that each name a `gx::State` holding the XF matrices, the projection and the viewport, with vertices decoded (`gx.hpp`). The renderer can keep two consecutive frames and draw frame N's draw list with matrices moved part of the way back towards frame N−1's, as often as the display wants, without the guest's thread taking part.

The stream level is the one to build, with identities supplied from the game's side, because pairing draws between frames by order alone breaks whenever something appears, disappears or is sorted differently (J3D sorts translucent packets by depth).

*Identity.* Every position matrix the game loads goes through one of three doors:

| Door | Address | Used by | Identity it gives |
|---|---|---|---|
| `J3DFifoLoadPosMtxImm(Mtx, id)` | `80067A64` (10 call sites) | every J3D shape drawn with a concatenated view (`J3DShapeMtxConcatView`, the billboard variants, `J3DShape::drawFast`) | the shape packet being drawn, `[j3dSys+0x40]` = `[803ACFD0]` (set by `J3DShapePacket::draw`, `80050608`), plus the slot `id` |
| `GXLoadPosMtxImm(Mtx, id)` | `800C20D8` (65 call sites) | J2D, JPA particles (one load per particle in the billboard draws), `stParticle`, `ExModel::simpleDraw`, `Course::drawBase`, the screen effects, the lens flare | the caller (LR) and the matrix's guest address |
| indexed loads (CP command 0x20) | in display lists | J3D shapes with GPU-indexed matrices (`loadMtxIndx_PNGP`, `80076D78`) | the matrix's own address in the model's buffer, which the decoder already computes |

Both functions are leaves that write opcode 0x10, `(11 << 16) | id × 4` and twelve words to the write-gather pipe (read at the addresses above; J3D passes `id` already multiplied by three). Replacing both natively (same bytes into the FIFO, plus a note to the recorder) tags every matrix with who loaded it. At the same moment the replacement reads the current view matrix, `j3dSys.mViewMtx` (`803ACF90`, 48 bytes; `RaceMgr::updateRace` and `RaceDrawer::drawSceneFirstStage` set it per camera), so a model-view matrix can be split into view and model.

*Blending.* For a pair (same identity, same camera) with model-views MV₀, MV₁ and views V₀, V₁: M = V⁻¹·MV for each; the view is blended as a rigid motion (rotation by slerp, eye position linearly), the model by rotation, scale and translation apart (a plain blend of matrix entries collapses anything that turns a large angle in a tick, and a kart's wheel turns 25 degrees a tick at speed; a sheared matrix, as most karts' wheels have, is taken apart into a rotation and a stretch, `interp::Motion`; where the game starts a wheel's angle again the wheel is turned on, `interp::wheel_turned_on`); MVα = Vα·Mα. Normal matrices are recomputed from the result, the projection's entries blended (the field of view changes with boosts), light positions and directions carried by Vα·V₁⁻¹, texture matrices blended unless an entry jumps by more than a half (a scroll wrapping). A draw of frame N with no partner keeps its model matrix and takes the blended view (it stays put in the world and doesn't judder against it); a draw that was only in frame N−1 is dropped a tick early. Vertices come from frame N; where a paired draw's matrix is the bare view or the identity (geometry the CPU placed in world or view space: particle stripes, water, tyre marks) the same view correction applies and its own motion steps at the tick rate. Flat draws (orthographic projection: all of J2D, fades, wipes, screen effects) aren't blended.

*What breaks, and the guard for each.*

- **Camera cuts** (the pre-race fly-by `KartDemoCam`, replays, rescue and cannon views: `KartCam::DoCamera`'s mode switch, `8029F2D8`): blending across one smears the picture. A cut is a change of the camera's mode bytes (`[cam+0xE1]`, `[cam+0xE2]`) or an eye movement or turn far beyond the last tick's; for that camera's viewport the new frame is shown unblended.
- **Teleports** (Lakitu's rescue, cannons, warp pipes, an item changing hands): a paired draw whose model moves more than a few times its last step snaps.
- **Appearing and disappearing objects**: handled as above (no partner).
- **Feedback effects**: `BlurScreen` (`RaceDrawer::drawPreScene`, `801A1D0C`: capture, blend, capture) accumulates per picture drawn; in-between pictures must not feed it. The renderer keeps the texture copies an in-between picture makes apart from the real frames' (a copy that a later frame reads before overwriting is "persistent"; real frames are rendered once each for those even when not shown).
- **EFB copies within a frame** (shadows `ShadowScreen`, heat shimmer `ShimmerScreen`, `GhostScreen`, `MaskScreen`, Z captures for the lens flare `ZCaptureMgr`): replayed with the blended matrices like any draw; nothing reads them back on the CPU (`GXPeekZ`/`GXPeekARGB` aren't linked into the DOL), so the logic can't see the difference.
- **2D timers and the HUD**: step at the tick rate, as now. The race clock shows frames × 1000/60, so it is exact.
- **Movies**: THP at their own rate, flat: untouched.

*Latency.* Showing a blend of N−1 and N while N is the newest known costs up to one tick (16.7 ms) over showing N at once. The loop's order gives it back: a frame's last draw command is issued in `endRender`, but its copy to the XFB (what ends a frame for the recorder) happens in the *next* pass's `beginRender` (`8007AC64`), after `AppMgr::calc` and the wait for the retrace, a whole tick later. Ending the recorder's frame when `endRender` returns (`801D0C40` is the next instruction) and treating the following copy as already shown removes that tick, in every mode. To verify on the running game: the double-buffer exchange clears instead of copying when the last picture hasn't been displayed yet (`8007AB58`-`8007AB64` compare the drawn and displayed buffer indices), so the early end must follow the same rule.

*Cost.* The guest and the recorder work once per tick as now. The renderer draws n pictures per tick (n = refresh / 59.94) from vertex buffers it already holds, and blends a few hundred states' matrices per picture; it holds two frames (tens of megabytes). At 60 Hz output nothing changes and nothing is blended. A GameCube scene n times over is light for any desktop GPU; the Raspberry Pi 4 would stay at 60.

**2. Running the logic faster with scaled steps: not possible.** There is no step to scale. It would mean rewriting, function by function, every one of the per-frame increments above: the kart dynamics' integration and its 1/30-style coefficients, AI and rubber-banding, every item, every map object's and animation's rate, particle lifetimes, counters compared with literal frame counts (`RaceDirector`'s 30- and 1800-frame waits), the race clock's ×1000/60 and the recorded-pad model of ghosts and replays, whose recordings hold one pad state per 1/60 s. Records and ghosts would stop being comparable with the console's, and LAN play with a console or Dolphin would desynchronise at once. Running the unchanged step more often simply speeds the game up.

**3. Sixty logic frames in three- and four-player modes: already so.** See above; nothing to patch. The related real case is LAN's draw skip, which is one word: keep `[display+0x38]` at 1 (`draw_every_tick` in `enhance.cpp`, called once a pass before `beginRender`). It can't affect lockstep: only drawing tests the draw byte, and consoles exchange pads per logic frame whatever each draws.

### Recommendation and hooks

The menu's three settings, for this game:

- **original**: as the console. Logic and pictures at the VI's 59.94, shown as they come. No interpolation, no added latency: about 30 ms from a press to the picture off-screen (`runtime.md`, "Response time"). (A fourth, "60", was to draw every tick with LAN's skip off; with no Broadband Adapter there is no LAN play and so no skip, and it was the same as original. It was removed in 0.1.5; `frame_rate = 60` in an older file reads as original.)
- **display**: one picture per refresh, interpolated when the refresh is above 60.
- **unlimited**: interpolated pictures as fast as they render, without vsync.

Hooks, in the order to build them:

1. `draw_every_tick()` once per pass (from the retrace wait's replacement, or wherever the os/threads side sees the game's thread enter `beginRender`), when the setting isn't original. Done in `enhance.cpp`.
2. Early frame end: the recorder closes the frame at `JFWDisplay::endRender`'s draw done rather than at the XFB copy, with the copy foretold. Done (2026-11-26): `wrap` in the plan, `vi.cpp`'s wrapper, `recorder.cpp`; measured in `runtime.md`, "Response time". And (2026-12-25) the frame shown before the retrace, at the game's own rate, as soon as its copy is certain: `beginRender` is wrapped too, `early_show.hpp`.
3. Tags: native `J3DFifoLoadPosMtxImm` (`80067A64`) and `GXLoadPosMtxImm` (`800C20D8`), each writing the original's bytes to the FIFO and calling `gx::tag_matrix(slot, identity, view matrix)`; the recorder stores the tag and the view with the draw's state. The decoder tags indexed loads with the source address itself.
4. Renderer: keep frames N−1 and N; `render(frame, previous, alpha)` blends as above; the presenter picks alpha from the clock (fixed k/n steps when the refresh is a multiple of the tick rate).
5. Guards: cuts, teleports, persistent copies.

Test plan, once the game runs:

- *Determinism first, without the feature*: a time-trial ghost replays to the same finish time twice; a headless run from a save with scripted pads logs each kart's position per tick (`KartCtrl::GetBodyPos`, `802B12C0`, as `adjustFrame`'s checksum uses) and two runs match bit for bit.
- *With interpolation on* (any refresh): the same per-tick log is identical to the run without it. This must hold by construction (the guest isn't touched); it's the regression test for the tag replacements, which are the only guest-visible part: the FIFO bytes of a frame, captured with the replacements and with the lifted originals, must be identical.
- *LAN skip off*: a LAN race's position checksum sequence equals the same race's with the skip on.
- *Pictures*: at alpha = 1 an interpolated picture equals the plain frame pixel for pixel; at a camera cut no picture mixes two shots (compare against both neighbours); frame-time graph at 120 and 144 Hz is flat; the blur and shimmer effects look the same at 60 and 240.
- *Latency*: with the early frame end, a pad edge to the first changed picture, in ticks, before and after.

## B. Picture shape

### Where the shape comes from

The frame is **608×448**, not 640×480: `SystemData`'s tables (`.rodata`, `80336EF8` on) hold the 3D viewport {0, 0, 608, 448} (`80336EF8`), the scissor (`80336F08`), the award scene's scissor {0, 34, 608, 380} (`80336F18`), the 2D orthographic box {0, 0, 608, 448} (`80336F28`) and a sub-screen {437, 312, 149, 112} (`80336F38` floats, `80336F48` integers). The four render modes follow (`80336F58`, `80336F94`, `80336FD0`, `8033700C`: 608 wide, 448 high, shown across 666 of the VI's 720 columns from x 27, y 16), so the console shows the picture at 1.35:1 inside the 4:3 frame, with a border all round.

`__sinit_systemData_cpp` (`801D656C`) derives the rest at start-up:

| Address | What | Value |
|---|---|---|
| `[803CBE08]` | `scAspect` = 608/448 | 1.357 |
| `[803CBE0C]` | `scAspectDiv2` = 608/223 | 2.726 |
| `[803CBE10]` | `scAspectSub` = 149/112 | 1.330 (never read: `enhance_scan.py refs 803CBE08-803CBE14`) |
| `80352A28` | two-player viewports {0, 0, 608, 223}, {0, 225, 608, 223}; their scissors at `80352A48` | |
| `80352A68` | four-player viewports, 303×223 each at x 0/305, y 0/225; their scissors at `80352AA8` | |

The two aspect floats are read only by `System::getPerspAspect` (`801D0F50`), `getPerspAspectDiv2` (`801D0F58`) and `getPerspAspectDiv4` (`801D0F60`, which returns `scAspect`: a quarter has the whole's shape). Their callers are two functions:

- **`KartCam::DoPort`** (`8029E0A8`; ten calls, one per kind of port: start demo, award, one screen, sub-screen, halves, quarters) stores the value in the camera at `+0x168` (e.g. `8029E194`) together with the viewport and scissor. It runs when a race is set up or reset (`KartCtrl::DynamicsInit` `8029FB0C`, `DynamicsReset` `8029FCFC`), not per frame.
- **`TFlareLine::resetFlares`/`calc`** (`8026EE04` on, `8026F084` on), every frame, as the ratio of the mode's aspect to the full screen's.

From the camera the value reaches everything else:

- **Projection**: `KartCtrl::DrawKartInit` (`802A02D8`) and `SetGrafPort` (`802A045C`) give it to a `GrafPort`, whose `setPort` (`802B3350`) calls `KartMtxPerspective(mtx, fovy, aspect, near, far, mirror)` (`801A77E8`: half-height = near·tan(fovy/2), half-width = that × aspect, then `C_MTXFrustum`) and `GXSetProjection`. It is the race's only projection.
- **Culling**: `KartCam::CheckClipper` (`802B3200`, called from `DoCamera` every tick at `8029F384`) compares the camera's aspect, far plane and field of view with the copies at `+0x16C`…`+0x178` and, when any differs, refills the `J3DUClipper` at `cam+8` (aspect to clipper `+0x50`) and calls `calcViewFrustum` (`8000A260`), which builds the four side planes from fovy and aspect. `J3DUClipper::clip` (`8000A3C8`) is the only frustum test in the game: called by `Course::calc` (`8017B710`, the course's sectors) and `ExModel::clipBySphere` (`80183934`), whose 21 callers are `KartCtrl::DoLod` (15: karts, drivers, their parts), `GeographyObjManager`'s three `viewCalc`s (every map object), `ItemObjMgr::viewCalc` and `StringObj::drawSimpleModel`.
- **Screen positions for 2D that follows 3D**: `SiUtil::getScreenPos` (`802671C8`) rebuilds the camera's projection with its aspect; `Race2D` (player marks `80149B40`, the alarm `80146EFC`, particles, bomb marks) and `TWipeCircle::calcMain` place 2D by it.

Other projections in the program, none of them in a race: `CharacterSelect3D::draw` (`80167774`, `80167B54`; the aspect is its float argument: `SceneMenu::draw` passes a width over a height from its parameters at `801597F4`, `SecretScene::draw` the float `[803CC584]` set by its static constructor), `J2DPerspGraph::setPort` (`80027730`) and `MVGrafPort::setPort` (`801B1D74`) with their own viewport's shape, `MdlViewer::draw` (debug). `C_MTXLightPerspective` (`JPEffectMgr::draw` `801FDBB0`, `draw_thunder`, `SecretScene::draw`) projects textures, not the scene.

No other constant encodes the shape: `enhance_scan.py floats "608/448" "608/223" "4/3" 608 448 640 480 304 224 303 223` finds 4/3 only in the audio (`JASTrack::updateTempo`), 608 and 448 as floats only in the tables above, and 640/480 in JSystem defaults that the game overrides (`J2DScreen`'s constructor, `JUTConsole`, `SysDebug`) and in `EffectScreenMgr`'s constructor (`803D056C`, its own orthographic box for full-screen quads). Scattered 304, 224, 240 and 320 in `Race2D`, `Result2D`, `Goal2D` and the menus are 2D layout positions.

### Hor+ at any shape

Let *w* be how many times wider the picture is shown than the game drew it for (16:9 on a frame shown at 4:3: 4/3; 21:9: 1.75; 32:9: 2.67).

- **Do**: return `scAspect × w` and `scAspectDiv2 × w` from the three getters (native replacements, `enhance.cpp`: built, see "The widened picture as built"); for a change during a race, multiply each live camera's `+0x168` by the change (`KartCtrl` `[803CC588]`, cameras at `+0x200 + 4i`, count from `[[RaceMgr 803CB7E8]+0x38]+0x20`). Projection, clipper, course and object culling, LOD selection, 2D that follows karts and the flare then agree, because they all read the camera. The vertical field of view is untouched: Hor+.
- **Don't change the frame.** The EFB stays 608×448 and the game's viewports, scissors, EFB copies and half-size effect textures (`BlurScreen`, `ShimmerScreen`, `GhostScreen`, `MaskScreen`, `ShadowScreen`, `ZCaptureScreen`, all sized from `JUTVideo`'s 608×448) stay as they are; the display stretches the finished frame by *w*, as a widescreen TV does, and the renderer's horizontal resolution multiple grows by *w* so pixels stay square. This is what makes the change small: nothing that works in frame coordinates has to know.
- **Split screen** needs nothing more. Halves are 608×223 (2.73:1 already; ×4/3 = 3.63:1), quarters 303×223. A side-by-side two-player layout would be possible by rewriting the tables at `80352A28`/`80352A48` (they're in `.data`, filled at start-up), but the two-player HUD is laid out for stacked halves, so it isn't proposed.
- **Outside races** (logo, menus, movies, LAN screens): *w* = 1, the frame shown at its own shape between black bars. The switch falls on the black frames between apps (`AppMgr::setNextApp` stalls drawing for a frame, and scenes fade out and in). "In a race" is `RaceMgr`'s manager pointer `[803CB7E8]` being set, which also covers the award ceremony and the staff roll, both of which draw through the race's cameras.

What the widening distorts, since flat drawing is stretched with the frame:

- **The HUD and other flat elements** are *w* times too wide. Fixed in the renderer, as in Ghoulies: a draw with an orthographic projection that covers less than nine tenths of its viewport's width is squeezed by 1/*w* about a point: the nearer side edge of its frame of reference when its centre is in the left or right third (**edges**), the middle of the 4:3 area (**middle**), or not at all (**stretched**). The frame of reference is the draw's scissor box when that is narrower than the screen (`Race2D::draw`, `80145CB0`, sets scissors itself; per-player HUDs in quarters must keep to their quarter), else the screen. Full-width flat draws (fades `JUTFader`, wipes, the blur, mask and shimmer quads, letterbox bars) keep the stretch, correctly.
- **2D that follows 3D** (`Race2D::drawPlayerMark` `8014573C`, `drawAlarm` `80146CF0`, the bomb and particle marks, the lens flare's sprites `TFlareLine::draw`) is already in the right place in the stretched frame and must be squeezed about its *own* centre, never moved to an edge. These come through `GXLoadPosMtxImm`, so the same tag that serves interpolation (the caller's address) tells the renderer which rule applies.
- **Circles in screen space**: `TWipeCircle::drawBufferImage` (the iris wipe, `80278978`; the game uses it only for Lakitu's rescue of a kart that left the course, `KartRescue::DoRescueCrl`, never at a race's start or end) is wrapped: in a race at a wide aspect the box its circle texture is mapped to is narrowed by 1/*w* about its own centre while it draws, so the circle stays round and the quad outside it still covers the screen. `TFlareLine` corrects by a ratio of two getters, which the widening cancels out of, so the flare's line is laid out as at 4:3 and stretched.
- **J2D layouts** (`.blo` screens under `J2DScreen::draw`, `80030F4C`) hold absolute pane positions in the 608×448 box; panes have no anchors, and the game moves many of them from code (`Race2D`'s `getStartLapTimePos` and the like). Anchoring per draw in the renderer avoids touching any of that, and keeps text lines whole if the Ghoulies rule (pieces on one line move together) is carried over.

At the GPU level alone (scaling projection loads in XF) the picture would widen but the CPU would still cull to the 4:3 frustum: course sectors, karts and objects would pop in at the sides, and the HUD's kart-following marks would sit in the wrong places. Guest values are the right level for the 3D; the renderer is the right level for the flat squeeze and the stretch. Both, each for its half.

Test plan: at *w* = 1 the frames are bit-identical with and without the replacements (FIFO capture); at 16:9, 21:9 and 32:9 a circle in the world (an item box's shadow, a wheel side-on) is round; driving past scenery with the camera turned shows nothing appearing inside the picture's edge (the clipper follows); a player mark stays over its kart at the screen's side; the per-tick position log is identical at every *w* (culling must not reach the logic: to confirm, since `DoLod` chooses models by it, and an animation skipped for a culled object would be a logic difference visible in that log).

## C. Other enhancements (no work now)

**The game's LOD and draw distance.** Detail is cut by console count (`TexLODControl` level 1 for three or more consoles, the drivers' second LOD level, area lights off for two or more or LAN: `RaceMgr`'s constructor and `getProcLevel`) and per object by `KartCtrl::DoLod` (`802B0E40`) and the map objects' `viewCalc` clip tests. A "full detail in split screen" option would force the one-console choices; they are constructor-time decisions, so it's a few compares to override, each to be checked for memory use (the heaps are sized for the console).

**30 Hz animation or particles.** None found: animation controls and emitters step once per logic tick in every mode. Only THP movies are below 60.

**Texture filtering and LOD bias.** The game sharpens or softens by its own bias (`ExModel::setLODBias` `80182384`, `TexLODControl::getLODBias` `8019111C`, a course flag for geography). Anisotropic filtering is already a renderer option in the base; with it on, the game's positive biases (which blur distant ground to hide shimmer on the console) could be dropped to zero in the sampler.

**The interlace filter.** The normal render mode (`80336F58`) has the vertical filter {32, 0, 32, 0, 0, 0, 0}: each output line is half the line above and half itself, the deflicker that makes the picture soft; the progressive one (`80336FD0`) has {2, 2, 17, 22, 17, 2, 2}, a mild blur; the movie modes (`80336F94`, `8033700C`) none. `JFWDisplay` passes them to `GXSetCopyFilter` (`8007AC0C`, `8007B040`, `8007B130`) and they reach the renderer in `gx::Copy::filter`. A "sharp" option ignores the filter for copies to the XFB.

**LAN without a Broadband Adapter.** The DOL carries the SDK's whole IP stack (`IP*.c`: ARP, DHCP, UDP, TCP, PPP) over `eth.c`'s BBA driver, and `NetGameMgr`/`BBAMgr` use its socket calls (`SOSocket` `800D82E8`, `SOBind`, `SOSendTo` `800D9ACC`, `SORecvFrom` `800D986C`) and an SSDP-style search. Two levels would work: replace the driver's ten entry points (`ETHInit` `800E282C`, `ETHSendAsync`, `ETHSetRecvCallback`, `ETHGetMACAddr`, …) and carry Ethernet frames between instances over host UDP, which keeps the guest stack and should interoperate with Dolphin's BBA modes; or replace the socket layer with host sockets. The first is smaller and exact. Lockstep at 60 with `adjustFrame`'s wait means the usual LAN-only latency limits.

**The progressive-scan prompt.** `LogoApp::calc` asks `VIGetDTVStatus` (`801CFBE0`); only if it's non-zero does it look at `OSGetProgressiveMode` and the B button and show `PrintProgressive`'s question. Reporting no component cable skips the prompt for good, leaves the game in its interlaced mode, and the only visible difference, the soft filter, is the renderer's to ignore. **Built:** with the saved flag on, the prompt is skipped and progressive scan applied: `LogoApp::calc` (`801CFB24`) is wrapped (`vi.cpp`), and a `mShowDialog` (`+0x10`) of 1 that came from the flag alone (B, `gGamePad1P` at `803B4428` bit `0x200`, not held) becomes the game's own 3, which `mcDialogApplyOption` takes as "yes" (`System::changeProgressive`) and, the flag being on already, goes on to the movie without the confirmation. Holding B at start-up still asks.

**Load times.** `JKRDvdRipper::loadToMainRAM` calls `VIWaitForRetrace` between chunks (four sites) and `JKRDvdAramRipper` likewise, so loads are paced by the display, and `AppMgr` stalls a frame per app change while ARAM loads finish. With instant disc reads the retrace waits are most of what remains; shortening them while a load is in flight (never during a race or a LAN session) would cut loading screens. To measure first.

## The widened picture as built

Built 2026-11-26 and tested without the game (`mkdd_enhance_test`). Nothing of it has been seen in a race; the list below says what a first race must confirm.

**The game's side** (`mkdd/src/enhance.cpp`, `enhance.hpp`). `set_aspect(aspect, hud)` comes from the main thread at start and on every pass of its loop (the settings as they are, the window's shape for "auto"); it only records the widening wanted: aspect over 4/3, held to 1…3. The three getters (`801D0F50`, `801D0F58`, `801D0F60`, replaced in the plan) return the game's own float times the widening in force. The game's thread moves the widening in force to the one wanted at the end of a frame (`end_frame`, which the recorder reaches through `hud::place` just before it hands the frame over) and, if a race is on then (`[803CB7E8]` set), multiplies each live camera's `+0x168` by the change. The pointers it follows are checked (in RAM, an aspect between 0.5 and 16) and anything else stops the program with what it found. `KartCtrl`'s pointer `[803CC588]` is never cleared when a race ends (its one store is `makeKartCtrl`, `8029F64C`), so it is only followed while `RaceMgr`'s is set; `RaceMgr`'s constructor sets its own pointer first (`801879E4`) and makes `KartCtrl` and the cameras before it returns (`801880A0`, `801880AC`).

**The picture's shape per frame.** `end_frame` also notes how the frame just finished was drawn: widened if a race was on, else not. `shown_aspect()` gives the main thread that shape and `main.cpp` presents with it. So menus, movies, the logo and LAN screens are 4:3 between bars, and races (with the award scene and the staff roll) fill the chosen shape. The display code needed no change: `present_image` already took the shape per call. The EFB stays 608×448 at one resolution multiple both ways, so a widened picture has fewer columns per degree than rows; a multiple of its own across is the renderer's to add (a higher render resolution covers it meanwhile).

**The flat squeeze** (`mkdd/src/hud.cpp`, `hud.hpp`; one call, `hud::place(frame)`, where `recorder.cpp` ends a frame). On a widened frame every draw with an orthographic projection is measured (its vertices through its position matrix and projection, in EFB pixels) against its *view*: its viewport cut by its scissor box. Then:

- a draw covering nine tenths or more of its view's width is left alone (fades, wipes, effect quads, bars, backgrounds);
- a scissor box smaller than 45% of its viewport either way is a pane's clip, not a view: `J2DPane::draw` scissors a pane to its own clip rectangle (its bounds cut by its parents'). Such a draw counts only inside its clip, is measured against the smallest view (a larger scissor of any draw in the frame) holding the clip's centre, joins lines like any other draw, and its scissor box is squeezed about the same anchor. Before this rule the item roulette's icon filled its own slot's scissor, was left stretched, and at 21:9 showed beside its squeezed window;
- so is a draw whose area a later colour texture copy in the same frame reads back (an effect's work area; depth copies don't count: the game makes 2×2 ones under its marks);
- draws on one line in one view (half or more of the lower one's height shared, no more than 3% of the view's width apart) are one part; overlapping draws with different anchors are kept apart (the countdown over the map), except a *trail*: a line under half as high as a part at a side, inside its height, from the view's middle out to it, takes the part with it. The end-of-race menu draws each of its stars at the outer end of three such lines from the menu; on their own the stars went to the screen's edges, far from the text (a frame captured at that menu with `MKDD_DFF` and replayed widened with `mkdd_render_test --picture-dff` shows it);
- the same menu's stars while the cursor moves: `Pause2D` moves them to the next line in 8 frames and `pause*.bck` grows and shrinks the trails in 7, so no trail reaches a star then, and by the rule above alone they went to the edges and back at every move. So two parts of one size, level, their centres at least half the view apart, with a part at least a quarter of the view wide midway between them and partly at their level, are one part with it (*twins*), and with nothing else they lie on (the map under the right star; the trail that reaches a twin is the twin's too, and doesn't carry the map its end lies on). Midway between the stars rather than in the view: the menu slides in and out sideways;
- a part is squeezed by 1/widening about an anchor: **edges**, the view's left or right edge if the part's centre is in that third of the view, else the part's own centre; **middle**, the view's centre; **stretched**, nothing is done;
- a draw that follows something in the scene (`hud::set_follows_world`'s answer) is squeezed about its own centre under either setting.

The squeeze is a copy of the draw's `gx::State` with the projection's first row scaled and offset (one copy per state and anchor), so vertex data, shaders and renderer are untouched, and an interpolated frame built from the recorded one inherits it.

**The HUD moved in from the screen's edges** (`hud_placement = custom`, `hud_inset_x`, `hud_inset_y`: 0-25% each, the F1 menu's HUD placement; Simpsons Road Rage QilinRecomp's design). In play (`hud::set_play_source`: `enhance::in_race`, so a race, the award scene and the staff roll), at 4:3 as on a widened picture and whatever the HUD setting, a part whose centre is in the left or right third of its view and which doesn't reach the middle (`hud::inset_of`) is moved toward the middle by `hud_inset_x` percent of the view's width, and if its centre is also in the top or bottom third, toward the middle by `hud_inset_y` percent of its height; marks that follow the scene, parts in the middle third and full-width draws stay. The move is added to the same copy of the state (rows 0 and 1 of the projection), a pane's clip moving with it.

**For the merge with the interpolation work.** `hud::set_follows_world(bool (*)(const gx::Frame&, const gx::Draw&))` is the one thing wanted from the matrix tags: true for draws whose position matrix was loaded by `GXLoadPosMtxImm` called from `Race2D::drawPlayerMark` (`8014573C`, 0x48C bytes), `Race2D::drawAlarm` (`80146CF0`, 0x3B4 bytes), `Race2D`'s bomb and particle marks, or `TFlareLine::draw`. Until it is set, such marks in the outer thirds of a view slide towards its edge under "edges" (and all of them to the middle under "middle"). Now set (`mtxtag::follows_world`): the flare by its tag, and `drawPlayerMark`, `drawAlarm` and `drawBomb` by a context their plan wrappers give the loads they make (`docs/graphics.md`, tags). The particle marks are not covered yet. `hud::place` appends states to the frame and repoints flat draws at them; it reads nothing the tags add.

**Tests** (`mkdd/tests/enhance_test.cpp`, `ctest -R mkdd_enhance_test`). The game's side over guest memory laid out as the game's: the getters at 4:3, 16:9, 21:9 and 32:9; a change taken up only at a frame's end; cameras rescaled for four and for two cameras, slots past the count untouched, values restored on the way back to 4:3; no camera read outside a race, with a stale `KartCtrl` pointer; the limits; the frame's shape in and out of a race; LAN's draw interval. The squeeze on scenes recorded through the real recorder from GX register writes, each twice (unwidened and widened) at 16:9, 21:9 and 32:9, every placed draw's new span compared with its old one squeezed about the expected anchor: one view (left, right, middle, a fade, a 95% bar, a two-piece line, a two-quad draw, a 3D draw), two stacked views by scissor, four views by scissor and four by viewport, under edges, middle and stretched; a draw a copy reads back; a tagged mark; the end-of-race menu's stars and their trails, as the captured frame draws them, and at every step of the cursor's way from one line to the next. The insets: the rule on its own, then a scene's corner, middle and side parts under edges and stretched, at 4:3 and 16:9, in play and not.

### To check live

1. The getters are reached: `KartCam::DoPort` at a race's start, and the first race at 16:9 shows more at the sides with round wheels.
2. `[803CB7E8]` is the right "in a race" test: set through races, the award scene and the staff roll, clear in menus and movies; and the change of shape falls on black frames. If a frame of the wrong shape shows at a race's start or end, the shape must travel with the frame (a field of `gx::Frame`) instead of being read at presentation.
3. No frame ends while `RaceMgr`'s constructor runs; else a change of shape in that window follows a stale `KartCtrl` pointer (the checks would stop the program rather than write).
4. A change of aspect during a race: cameras at once, clippers one tick later; nothing pops at the sides.
5. Culling follows: nothing appears inside the picture's edge at 32:9, in one, two and four views.
6. Logic is untouched by the widening: the per-tick position log, and a ghost's replay, identical at 4:3 and 32:9.
7. Which flat draws the HUD is made of, and that no rule misfires: the nine-tenths rule on wide HUD pieces (a lap banner, the item roulette's frame), the copy rule (the pause screen, `BlurScreen`, `MaskScreen`), one draw holding quads from both sides of the screen (it would be squeezed as one wide part).
8. How `Race2D` bounds each player's HUD in split screen (scissor, viewport, or neither): with neither, a quarter's HUD is placed against the whole screen.
9. Kart-following marks, the lens flare and the iris wipe (`TWipeCircle`): placed right once the tags answer `set_follows_world`; the wipe's circle is kept round by its wrapper.
10. The unwidened frame is presented at 4:3 (the console shows the 608×448 frame 1.35:1 inside a border); the widening is relative to that.
11. `SceneMenu`'s character models and `SecretScene` keep their own aspect (they don't use the getters), as intended for 4:3 menus.
12. The award scene's letterbox scissor (34…414) on a widened picture.

## Multisampling (MSAA)

Ported from Billy Hatcher QilinRecomp (2026-12-08): `[display] msaa = off, 2, 4 or 8`, "Anti-aliasing (MSAA)" on the Display page (only the counts the GPU's colour and depth attachments have), the desktop preset 4x, original and low-end off. The renderer keeps to the most the device has for the EFB's colour, depth and stencil formats at or below what is asked (`Renderer::set_msaa`), and a change is applied between two frames as a change of resolution is: the GPU idle, the EFB made again, its picture carried over (resolved from the old samples, drawn into every new one).

- **Where the samples are.** The draws go into multisampled twins of the EFB's colour and depth (`efb_ms`, `efb_depth_ms`), which keep their samples from one EFB pass to the next. The single-sampled EFB stays what every reader reads.
- **Resolves, in the pass.** `render()` works out for each pass what reads the EFB after it: a colour copy (textures, the frame buffer, the effects' RGB565 and A8 copies: `BlurScreen`, `GhostScreen`, `ShimmerScreen`, `ShadowScreen`) or a pixel-format conversion wants the colour, a depth copy (`ShimmerScreen`'s Z16, `ZCaptureNode`'s Z24X8 2x2 that the CPU reads) the depth. That pass resolves into the EFB at its end with dynamic rendering's resolve attachments (colour averaged, depth and stencil from sample 0); a frame's last pass resolves nothing. A pass split to submit the CPU's copies early (`submit_cpu_copies`) resolves as the one it continues. `MKDD_PROBE` resolves both after every packet; `MKDD_MSAA_RESOLVE_ALL=1` does so always, to check the choice against.
- **Conversions** (`gx::Packet::kConvert`) draw from the resolved EFB into every sample: the next resolving pass makes the EFB anew. Pictures between frames have their own twins, and each pass before a copy to the frame buffer resolves its colour.
- **Pipelines** carry the sample count in their keys (`PipelineKey::samples`, `SpecKey::samples`; the clear and copy pipelines by it too), not in `pipelines.keys`, which stays the game's (its header and record checks are unchanged). A change builds the ubershader's again at once and queues the specialised ones for the workers; those for the old count stay.
- **Cut-outs.** With `msaa` above off, a draw whose alpha test can fail (by its shape's BP 0xF3 functions; every ubershader draw) takes `gx.frag`'s COVERAGE modules: each sample's alpha is the pixel's moved along `dFdx`/`dFdy` to Vulkan's standard sample location and tested, written as `gl_SampleMask`; the TEV still runs once a pixel and no device feature is needed. Specialised variants for 1-4 TEV stages; more take the ubershader's specialised by its constants. The plain modules' SPIR-V is the same bytes as before, so off draws exactly as before.
- **Centroid inputs** (not in Billy Hatcher's version). Multisampled draws take the TEV's modules with their colours and texture coordinates interpolated at the centroid (`with_centroid`, a SPIR-V decoration added as the module is made; the single-sampled draws keep the modules as they were). Without it a pixel whose centre is just past a triangle's edge but some of whose samples are inside was shaded from values carried past the edge: in a race (Sherbet Land's attract demo, `MKDD_DFF` capture drawn by `--picture-dff`) that left single pixels of the wrong colour every few pixels along the mountains' texture seams, one sample in four with no green. As in Dolphin, the price is the texture LOD along a triangle's inner edges, worked out from the centroids' differences: a pixel there can take the next mip level where the LOD is near the halfway point.
- **Tests.** `mkdd_render_test`'s `multisampling`: a diagonal edge exact at 1x and mixed at 4x, a quad on pixel edges the same either way, an alpha-tested edge hard at 1x and one pixel deep at 4x, a texture copy that reads the samples resolved, no colour from past a triangle's edge along a texture seam (fails without the centroid inputs: 196 grey pixels), and the picture carried over a change both ways. `MKDD_MSAA=n` runs every scenario multisampled: all pass but those that expect hard edges or exact LODs on purpose (a one-pixel line and point, a widened picture's copy whose edge falls inside a column, and the LOD bias check, whose pixel sits on its quad's diagonal).
- **Seen in the game** (2026-12-08, GTX 1080 Ti): the attract mode run `--offscreen` with `msaa = 4` from a fresh save through the logos, the movie, the title and the demo races, frames dumped, nothing wrong seen (the ice's reflection, item explosions and the HUD as at 1x); a captured race frame drawn at 1x and 4x side by side: the flags', karts' and drivers' edges smoothed, the rest the same. `mkdd_settings_test` checks the key, its file text, the presets and values out of range.

## The interface

`mkdd/src/enhance.hpp`: for the main thread `aspect_supported`, `set_aspect`, `shown_aspect`, `frame_rate_supported`, `set_frame_rate`; for the game's thread `in_race`, `widening`, `end_frame`, `draw_every_tick`; `replacements` for `rt::provide`. `mkdd/src/hud.hpp`: `set_place`, `set_widening_source`, `set_follows_world`, `place`, `anchor_of`.

Still wanted from other roles:

- **core**: a way to run native code before and after a *lifted* function, for the early frame end at `JFWDisplay::endRender` and a once-a-pass call of `draw_every_tick` (nothing calls it yet).
- **gpu**: an answer for `hud::set_follows_world` from the tags; a horizontal resolution multiple that follows the widening.
- **os/devices**: `VIGetDTVStatus` returning 0 (no progressive-scan prompt).

## Reproducing the analysis

```
qilin insns <disc>/sys/main.dol -o listing.txt
S="python tools/analysis/enhance_scan.py --dol <disc>/sys/main.dol --insns listing.txt --symbols <work>/symbols.txt"
$S fn run__6SystemFv waitForTick__FUlUs draw__7RaceAppFv            # the loop, the wait, the draw byte
$S field 56 803CBD70 ; $S field 28 803CBD70 ; $S field 32 803CBD70   # who writes the display's interval, rate, tick rate
$S refs 803CBE08-803CBE14                                           # the aspect floats' readers and writers
$S callers getPerspAspect__6SystemFv C_MTXPerspective KartMtxPerspective__FPA4_fffffb calcViewFrustum__11J3DUClipperFv
$S callers GXLoadPosMtxImm J3DFifoLoadPosMtxImm__FPA4_fUl
$S floats "1/60" "1/30" "1000/60" "59.94~0.01" "608/448" "4/3" 608 448 640 480
$S words 80336EF8 24
```

## Not determined statically

- Whether the console really held 60 in three- and four-player races (the code only says it doesn't choose 30).
- What `[LANEntry+4]`, `[+8]` and `[+0x15]` count.
- Which J3D matrix path each model uses (concatenated view, indexed, or `ExModel::simpleDraw`), and so how many draws each tag kind covers; whether any model uses CPU skinning (`J3DSkinDeform::deform`, `800791B8`), which would need vertex blending.
- Whether culling results feed the logic (an object's `calc` skipped when off screen), which decides if widening is invisible to ghosts and LAN: the per-tick position log across *w* answers it.
- How `Race2D` scissors per-player HUDs, hence the squeeze's frame of reference in quarters.
- The camera-cut signals' exact fields beyond the mode bytes.
