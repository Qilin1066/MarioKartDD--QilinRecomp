# Input: controllers, audio RAM, and the ports with nothing in them (`pad.cpp`, `ar.cpp`, `exi.cpp`)

## Controllers

The game reads controllers through the SDK's PAD library, which sits on the
serial interface (SI). Both are replaced at their API (`mkdd/src/pad.cpp`);
there is no serial hardware. The game's own layer above (JSystem's
JUTGamePad) is lifted and unchanged, as are the SDK's stick and trigger
clamps (`PADClamp`, `PADClampCircle`), which are plain arithmetic.

Each of the four ports holds a standard controller while the host has one for
it. The host's side is one structure per port (`mkdd/src/input.hpp`): whether
a controller is there, its buttons as the SDK's `PAD_BUTTON_*` bits, both
sticks as -128..127, both triggers as 0..255. Which pad or keys feed which
port, and scripted input for tests, are the host's business.

### When a press is read

The main thread looks at the controllers and keys once a pass, and again
2 ms before the retrace after which the game reads them (`runtime.md`,
"Response time"). On top of that `PADRead` itself looks once more, at the
moment the game reads (`mkdd/src/late_input.cpp`): each player's controller
through SDL, and on Windows the bound keys through the system's own state.
It never waits for the main thread: where that one is at the controllers, or
the menu has them, what it last gave stands. A press found this way is given
once (`input.cpp`'s `early`), and Back, Start and the mouse stay the main
thread's (the menu's shortcut is made of them). Not on macOS or iOS, where
controllers are only read by the main thread's event loop; not for a port
played by a script or a wheel. `MKDD_LATE_INPUT=0` turns it off, to measure
against. The state between the two threads has no lock.

`PADRead` fills the SDK's 12-byte status per port: buttons (only the twelve a
controller has), stick, C stick, triggers, the pressure of A and B (always 0:
a standard controller has no sensors there), and an error. `PADSetAnalogMode`
is honoured: the game asks for mode 3, where both sticks and both triggers
have eight bits; the other modes drop the low four bits of the fields they
send short, as the controller does.

A port follows the SDK's states, which is how controllers come and go:

- A port starts disabled. `PADInit`, `PADReset` and `PADRecalibrate` reset the
  ports they name, one after the other, about a millisecond each (an
  estimate). While a port resets it reads as `PAD_ERR_NOT_READY` (-2).
- When its reset ends, a port with a controller is enabled. One without stays
  disabled and reads as `PAD_ERR_NO_CONTROLLER` (-1), which makes the game
  reset it again: a controller plugged in later is found on that next try.
- A controller that goes away is disabled by the read that misses it, and its
  rumble is stopped.

`PADRead` returns the ports whose controllers can rumble (every enabled one);
`PADControlMotor` passes rumble on and off to the host for an enabled port.
`SIProbe` says what a port holds: a standard controller (0x09000000) or no
response (0x08).

### Controllers that lack something

The defaults ask for a stick, two triggers and two shoulder buttons. For what
hasn't them, `fit_controls` (`mkdd/src/input.cpp`) moves an input that is at
its default place, once a controller comes to a port (`late_input::pad_shape`
asks SDL what it is):

- No left stick, or an arcade stick (which often claims one that never moves):
  the D-pad is the main stick. `dpad_steers = true` in a `[playerN]` section,
  *The D-pad steers* in the menu, does the same for any controller.
- No triggers (a single Joy-Con, a SNES-style pad): the right shoulder button
  is R, the left one stays Z.
- A PC steering wheel on a port that holds a standard controller: the gas
  pedal is A, the brake B, the right paddle R, and the wheel has no dead zone.

An input the player has bound elsewhere isn't moved. The menu names each
player's inputs as their controller has them printed (`settings.cpp`,
`pad_label`); `mkdd.ini` keeps an Xbox pad's names.

### The GameCube controller adapter

SDL reads Nintendo's own USB adapter (and one of another make set to *Wii U*)
through libusb alone, as it does the Switch 2 controllers:

- **Linux:** with the system's libusb (`libusb-1.0-0`) and leave to open the
  device, which the distribution's `steam-devices` rules give. A build made
  without libusb's headers can't use it.
- **Windows:** the downloads have no libusb, so the adapter isn't seen. One
  with a *PC* switch works in that position, as ordinary controllers.

## Touch controls

### Android

On Android the launcher's **Use touch controls** box (on by default) puts a
driving layout over the game (`TouchLayout.java`, `TouchControls.java`). It
feeds port 1 only, together with any controller there
(`mkdd/src/android_touch.cpp`, `touch.hpp`'s `compose_touch`): the buttons of
both count, and of the two sticks the one pushed further wins.

- **Steer**, bottom left: the main stick, as far as the finger is from its
  middle (full at its edge).
- On the right: **Drift** (R, at full pressure), **Item** (X), **Swap** (Z)
  and **B**. There is no A button while driving.
- **Confirm** (A) appears only in the game's menus, not during a race.
- **Start**, bottom center, sends the GameCube Start button at the title
  screen and pauses or resumes a race.
- Fingers reach the game as the screen reports them (unbuffered), not once a
  refresh; without a controller the phone's own motor plays the rumble, if
  **The phone rumbles too** is ticked in the settings (off by default).
  **Arrange the touch controls** on the start screen moves each by finger
  (kept as parts of the screen), **Feel each press** gives a tick at each,
  and the two sliders set their size and strength.
- **Settings**, top: opens the settings menu (F1's), which takes touch; the
  driving layout is hidden and sends nothing while it is open, and stays
  silent after it closes until every finger has been lifted. Android's Back
  (or edge swipe) does the same.

Accelerating is automatic. While the game is racing (its race director in
phase 17, its race mode 1 to 7: the races and battles, not the award scene), and the
race isn't paused, a replay, the attract demo or finished, A is held for the
player; holding B lets go of A (B brakes, or reverses). During the countdown,
hold B and let go of it at the moment you choose for a rocket start. The race
state is read from the game's `RaceMgr` on the game's own thread when the pad
is read. Outside a race (menus, course previews, results) touch gives only the
buttons pressed. With the app in the background, every touch input is
released.

### An iPad, a handheld or a tablet PC

`touch_layout.hpp` is the same layout for the fingers SDL reports, drawn by
the menu's ImGui over the picture and rebuilt only when a finger or the race
changes something (`menu.cpp`, `finger`, `draw_touch`), with **Menu** at the
top right. The Controls page's *Touch controls* has them automatic (on an iPad
or iPhone while no controller is connected), on or off, with their size,
strength and places (`[controls]` `touch`, `touch_size`, `touch_opacity`,
`touch_places`). In the menu a finger moving up or down scrolls the page.

`mkdd_touch_test` checks the race-state rules and the merge with a controller
on a fake race; `tools/tests/android_touch_test.py` runs the layout's
multi-finger model on a desktop JVM.

## The steering wheel

The SDK's Logitech wheel library is linked in, and JUTGamePad opens a wheel
on any port where `SIProbe` reports one (0x08000000). A player whose
settings say `device = wheel` (the Controls page's Wheel box) has the
Logitech Speed Force on their port: the PAD library sees no controller
there, and the SI steering calls under the wheel library answer for it
(`mkdd/src/pad.cpp`). A reset succeeds through its callback; each read gives
the wheel's report from the port's controls: its buttons in the
controller's layout, the steering from the stick's left and right (-128 to
127), the gas and brake pedals from A and B, the paddles from L and R, and
the pedals marked plugged in. The library calibrates every axis from the
range it has seen, as for a real wheel, so the first full turn of the stick
sets the steering's range. The wheel's force feedback (`SIControlSteering`:
a constant force with its level, or off) is the controller's rumble while
the force is strong enough to feel. The library's sampling callback runs
twice a field while a controller or a wheel is polled, as on the console.

**A PC steering wheel** (a Logitech, Thrustmaster or Fanatec wheel: one SDL
knows as a wheel by its maker's ids) is a controller of its own. SDL gives a
wheel no button layout, so `host/include/qilin/host/wheel.hpp` makes one when
the wheel is opened, from what it has and where its axes rest: the wheel is
the left stick's left and right, the first pedal (gas) the right trigger, the
second (brake) the left trigger, buttons 0 to 3 the face buttons, 4 and 5
(the paddles) the shoulders, 8 and 9 back and start, the first hat the D-pad.
A pedal resting at the top of its axis is read the other way up; pedals that
share one axis, resting in the middle, are its two halves; a third pedal (a
clutch) is left out. Its inputs can be bound again like any pad's.

On a port set to `device = wheel` such a wheel is the game's wheel itself:
the steering is the wheel's own, the whole way and without the sticks' dead
zone, the gas and brake are the pedals by their travel (A and B still press
them all the way), and the paddles are the wheel's. Its force feedback turns
the wheel: the game's constant force, with its direction, as an SDL haptic
constant force along the steering axis, scaled by the rumble strength, let go
when the menu opens or the window loses the focus. A wheel SDL can't drive
that way rumbles instead, if it can. On a port set to `controller` the wheel
plays as a pad (the wheel as the stick).

Unchecked: whether every menu reads the wheel's buttons as the controller's
(the game's own wheel support was made for its races); the force's direction
(positive as to the right) and the pedal layouts on real wheels: no wheel was
at hand. `qilin_wheel_test` checks the layouts made.

## Audio RAM

The 16 MB of ARAM behind the DSP hold the game's second file store (JKRAram,
lifted) and its sound data. The AR library is replaced (`mkdd/src/ar.cpp`):
`ARInit`, `ARAlloc` (a stack of blocks from 0x4000), `ARGetSize`,
`ARRegisterDMACallback` and `ARStartDMA`. ARQ, the queue of transfers above
it, is plain code and stays lifted.

A transfer is a copy between main memory and the ARAM block, made when it
starts; its end is reported by the registered callback, run as an interrupt
after the time the hardware takes: 32 bytes in 246 cycles of the 486 MHz
processor (about 63 MB a second, the rate Dolphin's authors measured), so a
4 KiB piece of ARQ's takes 65 microseconds. Addresses and lengths are in
32-byte units, as the hardware's registers hold them. The block itself
belongs to the audio layer, whose DSP reads samples from it.

## The expansion ports

The game offers LAN play through the Broadband Adapter in serial port 1, and
looks for it once, at start-up (`EXIGetType`, which stays lifted, over
`EXIGetID`, which is replaced in `mkdd/src/exi.cpp`). With the settings'
`[network] lan = false` (the default) the port answers as a bare connector,
so the game finds no adapter and never starts its network code. With
`lan = true` it answers as the adapter (0x04020200), and the adapter's
driver (the SDK's eth library, which the TCP/IP stack above it calls) is
answered natively (`mkdd/src/eth.cpp`): each Ethernet frame the game sends
goes out as one UDP datagram (`mkdd/src/lan.cpp`) to a multicast group on
the local network (239.255.66.65) and to the computers the settings name
(`peers`), all on one port (`port`, 26510 by default); frames that come in
are filtered as the adapter's hardware would (to its address, broadcast or
a joined multicast group, and the frame types the stack asked for), and
handed to the stack's receive callbacks as the adapter's interrupt. Each
copy of the game has its own adapter address, made up when it starts
(00:09:BF, then three random bytes). The game's own LAN play (up to eight
consoles, each with its own screens) then runs as it would on a network of
consoles. The link is said to be up at 100 Mbit/s; a send is reported done
after the time its bytes would take at that rate.

Each console computes the race itself from everyone's controllers, so all
need the same game. Beside the game's frames each copy therefore sends a
short hello every three seconds (magic `QBH1`, 24 bytes: its adapter address,
the disc's ID, and `own_files_mark()` of `dvd.cpp`: one number over the names,
sizes and bytes of the mods, but for sound, films, staff ghosts and the
pictures of course names, which no race depends on). A console with another
disc or another mark is named once in a message and in the settings' network
page. Cameras, field of view, detail and the automatic accelerator aren't
compared: each console has its own anyway, and the accelerator is a button
held, which the game sends like any other.

Unchecked: a LAN race between copies of the game has not been played
through; the game's network code is the console's own, unchanged, and runs
over the same frames it would send on a real network.

A memory card slot answers with its card's size, or not at all.

Nothing else reaches the expansion interface: the memory cards are replaced
above it (see [saves.md](saves.md)), and the clock chip and the debug serial
port are the OS layer's. A call that did reach it would touch the bus's
registers, which nothing answers; the runtime stops there and names the
register.

## Runs without a player (development)

For following and driving the game in `--headless` and `--offscreen` runs (`later.cpp`, `pilot.cpp`); all hexadecimal
addresses are the supported build's.

- `MKDD_DEVICES_LOG=1`: every memory card call with its result, controller resets and rumble, wheel resets asked,
  ARAM transfers in sum.
- `MKDD_WATCH=<address>[><offset>...][:1|2|4],...`: logs each value when it changes, with the game time. Each `>`
  follows the pointer read so far. Useful ones: `803CBDA0` AppMgr's application (4 logo, 12 movie, 10 the menus'
  SequenceApp, 8 a race), `803C9CE0` SequenceApp's scene (0 title, 1 menu, 3 course select, 7 ghost data),
  `803CBDB0>C>15C` the title's state (1 PRESS START, 3 card check, 4 its menu), `803CBDB0>C>20E0` the menu's
  (1 players, 4 VS/co-op, 7 mode, 13 characters), `803CBDDC` CardAgent's state (0 idle, 4 a YES/NO prompt).
- `MKDD_PILOT_STEPS=<steps>`: plays port 1 by those values instead of the clock, since menus come up seconds
  earlier or later from run to run and a race ends when it ends (`MKDD_INPUT` is then ignored for port 1; ports 2
  to 4 keep their scripts). `value=n:presses;...`, taken in order; `pilot.cpp` has the whole syntax.
- `MKDD_PILOT=<file>[,<file>...]` steers port 1's kart along a path of positions (one file per course: one whose
  first line is `# course <hex>` is taken for that ECourseID, read at `803CB6A8`; one without, for the race whose
  start it passes near), backing out when stuck; with steps, only during a step that drives (`~`). A race with no
  path for its course follows the computer driver in kart 1 live, along the trail it leaves (`follow` instead of
  the files: on every course), so a cup never met before is driven in one run while it is recorded.
  `MKDD_PILOT_RECORD=<file>:<kart>` writes a kart's positions every 10 frames, each race headed `# race course
  <hex>`: kart 1 in a Grand Prix is one of the game's own drivers (a path to follow), kart 2 in a time trial is a
  loaded ghost.
- `MKDD_DEMOS=<course>/<views>:<seconds>,...`: the title's own demonstration races, one after the other, on the courses
  given (ECourseID, hexadecimal), the computer driving every kart; views 1 to 4.
  `MKDD_COURSE=<course>[:<laps>[:last]]`: every race played is on that course; `last`: a cup's first race is its
  last, and the award follows. Both for GM4E01 alone.
- `MKDD_CARD_PULL_AT=<n>[:<seconds>]` (`card.cpp`): the card is pulled out halfway through the run's nth
  `CARDWrite` (its folder renamed to `card-a.pulled`), and put back that many seconds later if given.

With these a run goes from boot through the title and menus into a Grand Prix (one player, two in one kart, two
or four on a split screen), a two-player Balloon Battle, through a whole cup, and through a whole time trial to
its saved ghost and a race against it.

## Tests

`mkdd_pad_test`: the reset protocol with controllers coming and going, the
status bytes in each analogue mode, rumble, and the wheel calls.
`mkdd_ar_test`: the allocator, transfers both ways and when their callback
comes, and the expansion ports' answers.
`mkdd_later_test`: the devices' delayed work (`later.cpp`) that both finish
through: each at its time, equal times in the order asked.
