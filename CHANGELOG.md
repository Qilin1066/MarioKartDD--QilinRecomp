# Changelog

All notable changes to this project are recorded here. The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and the project uses [Semantic Versioning](https://semver.org/spec/v2.0.0.html). A minor bump (0.**x**) marks a milestone and a patch bump (0.x.**y**) a fix; 1.0.0 will be the first build that plays the whole game.

## [Unreleased]

- Android: a graphics driver that refuses some of what the game draws with no longer ends the game with a Vulkan error: it is drawn another way, or that part is left out.
- Android: after a start that closed before the first picture, the next one asks less of the phone's graphics driver. Where that helps twice, the game stays with it until its next version.
- Android: leaving the game, or turning the phone, while it starts no longer ends it.
- Android: short of graphics memory, the game goes on with a texture in one colour rather than stop, and compiles fewer shaders ahead.
- When the graphics driver stops for the second time within two minutes, the game goes on in a simpler way of drawing, and it ends at the fourth time rather than the third.
- Android: when the game has to stop, it says why in your language, and how to send the troubleshooting log. The log now names what the graphics driver refused, and the driver's limits.
- Sound: the music, the effects and the drivers' voices each have a volume of their own.
- Races: a speedometer (km/h or mph) and "Show what is pressed" at the lower edge of each player's picture, both off until you choose them.
- Races: "Field of view", 80 to 150 percent of the game's own, in split screen too.
- Races: "All karts in full detail": karts and drivers far off keep their near models.
- "Say each lap's time": at the end of a lap its time and how far it is from your best on that course and in that class. The races you drive to the end are kept in race-times.csv in the data folder, and the Game page lists your best of each course.
- The HUD's parts at the sides can be made smaller, or left out while you drive; a key or button of your choice switches them off and on.
- Controls: "The kart accelerates by itself", for each player; B still brakes.
- Controls: a controller with a motion sensor steers by tilting it, if you choose so.
- Controls: a key or the D-pad can steer gradually, so that a short press steers a little.
- Controls: more dead zone for one player alone, for a worn stick that makes the kart pull to one side.
- "Skip the opening film": straight on to the title screen.
- Mods: a changed course, music or other file of the game, put into the folder mods in the data folder under its name on the disc, is used in place of the disc's. Each mod can have a folder of its own.
- Wide screen: the dark squares a race appears from cover the whole picture evenly. At the sides they were smaller, with gaps to those in the middle.
- Wide screen: the map and the portraits stay in their places during the countdown. They jumped towards the middle and back at each number.
- Wide screen: START keeps its shape. It was drawn too wide, and fell apart into two words as it faded.
- Wide screen: GOAL! and the title of the award ceremony keep their shape too, and GOAL! no longer falls apart into two words as it fades.
- The first time a course, an item's effect, split screen or the award ceremony is seen, what it is drawn with is ready already: the game now comes with it for every course.
- "Soft bars": where the picture doesn't fill the window, it is shown there out of focus and dark, in place of black bars.
- Display: 21:9 is exactly 21:9. It was a little wider (64:27).
- What the game says of a network that can't be used, of a save that can't be read and of settings that can't be written has its reason in your language too. The reason was in English.
- German: the memory cards are called Memory Cards, as the game calls them.
- LAN play: the settings say which other consoles are heard, and this computer's own address, for the others to type in.
- Mario Kart Arcade GP: compressed disc images (.rvz, .wia, .ciso) and discs in folders of their own inside the ROMs folder are found. Where there is no segaboot.gcm, the launcher says so before the game starts.
- Mario Kart Arcade GP: at the first start the launcher tells how to get past CAMERA ERROR, and which keys play. What it has to say stays until you press Enter; its window closed at once.
- Where the graphics chip can't draw sixty pictures a second, the game keeps its speed: some pictures are left out, where everything ran slow, the sound with it (#8). "Keep the game's speed when the GPU can't keep up" on the Display page switches it off.
- On a graphics chip that is too slow, a race no longer stands still in every frame until the chip has answered whether a player's mark or the sun is hidden; such a mark may come or go a picture later (#8).
- Controls: "Stick all the way at" for a worn stick that no longer gets to its edge, and "Gentler near the middle" for finer steering.
- Controls: a key or any controller's button can open the settings menu, take a screenshot, show the frame times, turn the sound down or up, or switch to the original picture and back. None is set until you choose one.
- Controls: "Stick half way (held)": a key or button that halves the stick while you hold it, for gentle turns with the keyboard or a D-pad.
- A controller whose battery is nearly empty is announced once, before it switches off.
- Controls: each player has a rumble strength of their own, and can take over another player's buttons.
- Display: any picture shape from 4:3 to 4:1 can be typed in ("Another shape").
- The frame times can show the frame rate alone.
- Windows: with the battery saver on, the pictures between the game's frames are left out.
- When a save can't be written, read, created or deleted, the game says on the screen why: a full drive, a file another program holds. So it does when a file in the card's folder is left out, and when the settings can't be written.
- What the game says of your memory cards, and of a save you import, is in the language of the settings menu. It was in English only.
- What the settings menu has to say stays over the page's lower edge. It was written at the end of the page, where you had to scroll to it.
- A save file (.gci, .gcs or .sav) can be dragged onto the window: the menu opens at the memory cards with it filled in.
- Restoring an earlier save is asked about first. One press ended the race and put the old save back.
- Another language, the component cable or LAN play chosen in the menu: a button there restarts the game with them, as they are used from the next start.
- Sound: another device, output or latency chosen in the menu is used at once, no longer from the next start. The list of devices is the one of this moment, and the page says when the chosen device isn't there and another one plays.
- LAN play: when another console has other mods than yours, or the other release of the disc, the game says so as soon as it hears that console, and the settings name it. The races of such consoles drift apart.
- Something in the game's drawing commands that this program doesn't know no longer ends the game: it goes on at the next command it knows, and the log has the place.
- LAN play: a player whose name can't be found yet, or a network that isn't there yet at the start, is looked for again every five seconds. The game says what is wrong; it went on alone without a word.
- The European disc at 50 Hz: full screen picks a screen mode of 50 or 100 Hz where there is one, and the menu names the rates as they are (#14).
- The European disc: a picture mode of the other television system no longer ends the game (#14).
- A race whose cameras aren't there yet when the window changes its shape no longer ends the game.
- "Original picture" sets the draw distance back too.
- Controls: a key that this keyboard doesn't have, and a key the program needs itself, is answered with a word. Both did nothing.
- When the game itself stops with an error, the log has the whole message, with its numbers and names.
- Android: "Import saves" takes a single save of the game (.gci) as well, such as one from your PC.
- On a slow processor, the pictures between the game's frames are made fewer, or left out, when the game falls behind because of them. That happened only for a slow graphics chip.
- Texture packs: the Display page says how many textures the pack has and how many were drawn from it, and when none was found, files were left out or can't be read, or textures can't be saved.
- Where AMD FSR 3 or its frame generation can't be used, the game says so and smooths edges with the MSAA you chose. The picture was left without either.
- Linux: saves and settings can be kept on a drive without links (exFAT). No save could be written there.
- iPad: a disc image as .tgc, in parts or in an archive is found in the app's folder.

## [0.10.2] - 2027-01-02

- Audio playback recovers more reliably when devices change, and frame pacing handles display changes and graphics recovery.
- Controllers preserve player assignments across reconnects. A remap keeps held menu inputs out of the race, and wheels retry failed force-feedback commands.
- Settings keep successive manual edits and recover from the most recent successful save. Memory cards protect mounted saves from unexpected replacements and keep pending restores when a file is temporarily locked.
- Texture-pack reloads pick up more specific replacements, skip corrupt images when another match is available, and rebuild textures after a change of graphics device.
- Screenshots and report captures limit their memory use. Reports include generated frames and identify partial captures.
- Input scripts can be loaded from files, with comments and simultaneous button presses. The capture tools can report individual event times, confirm sustained cues and compare one audio channel.
- Release packaging verifies that staged files belong to the intended build and protects source artifacts when writing downloads.

- This update builds the whole game once more, as at the first start; your saves and settings stay as they are.
- The European disc: the game is told its language when it asks the console for it, and no longer stops there (#14). It gets the one chosen in the settings, at first your system's.
- The European disc: where the recompiler can't confirm a place in the game that only makes a picture ready a little sooner, or keeps LAN play from leaving pictures out, the game is built and runs without it instead of stopping there (#14).
- The European disc: a `switch` in the game's code whose table the recompiler can't find is built with every place it may go to, where it used to end the game, and build.log names it (#14).
- The launcher takes the disc image in a .zip, .7z, .gz, .xz, .zst or .bz2, a .tgc, and one in parts (.001, .part1, .z01), as the README says. It asked you to unpack them first, or refused them. Building from source, the window that asks for the disc offers them too. The Android builder waits as long as an archive needs to be unpacked, and leaves no unpacked image behind.
- A disc image in parts whose next part isn't beside it: the message names the missing file. It said the image was cut short or damaged.
- A Japanese disc: the message names both discs the game can be built from, the American and the European one.
- Widescreen: in the pause menu and the menu after a race, the stars beside the chosen line stay beside it while you move from line to line. They jumped out to the screen's edges and back at every move (#3).
- The European disc: the settings say what happens at start-up: the game asks 50 or 60 Hz each time, and the setting is the answer it offers.
- Windows: earlier copies of a save with a very long name can be put back. They were listed and then refused.
- Android: a touch control dragged onto the Settings button stops beside or under it. The button covered it and took its touches.
- "Test the controllers": every button can be tested. A closed the test and Start the whole menu. Hold B for a second to end it.
- The presets leave vsync as it is; they undid "Least delay".
- With the frame rate unlimited, the pictures between the game's frames stay on a graphics card that is always at work; they went after a few seconds although the game was on time. The same for a number of your own above the display's rate with vsync.
- A full battery is no longer shown as charging.
- Android: the phone itself no longer rumbles unless you choose it. To have it back, tick "The phone rumbles too (playing by touch)" on the settings' Controls page. Controllers rumble as before.
- Android: with another app's window or a floating panel in front, a touch on the game makes it go on. It stood still or took no control for as long as the other window was there (new in 0.10.0). A game paused like that now says so on the picture, and it no longer pauses on a black screen before its first picture.
- Android: phones with a slow graphics chip and a 120 Hz screen show the game at 60 Hz, which leaves the chip more for the game (#8).
- Android: after an app update the start screen says that the game has to be built once more, and that saves and settings stay.
- Android: when you uninstall the app, Android offers to keep its saves and settings.
- iPad: in Low Power Mode the pictures between the game's frames are left out.
- Android: the status and navigation bars no longer lie over the game.
- Android: after a quick switch to another app and back, the picture goes to the new surface the system gives the game.
- Android: memory only kept for later is given back when the phone runs short of it.
- When the graphics driver stops, the log says the reason the driver gives, where it gives one.
- A model, texture, palette or picture the game looks for outside the console's memory is left out and noted in the log. It ended the game. The same for reading or writing the picture's own pixels.
- Sound: when the system changes to another playback device (a Bluetooth headset connecting), the game no longer stands still until that one is open.
- Steam Deck: in game mode the full screen box in the menu is the desktop's setting only, F11 leaves the game over the whole screen, and the screen's refresh rate is left to game mode.
- Setting the game up in Recomp Launcher, or with `--setup`, says at once, not minutes later, that Vulkan 1.3 or room on the drive is missing. A folder with too long a path is named as the reason when a build fails.
- Linux: started by a program that is an AppImage, the launcher no longer takes that program's libraries for a missing graphics driver.
- Linux: the game is compiled for one C library version (2.35) instead of your system's own. It keeps starting after Bazzite, Silverblue or SteamOS go back to an earlier image, and inside a Flatpak's or Steam's container.
- Linux on ARM64: the game is compiled for every ARM64 processor, not for the one yours is known as. Where the system doesn't offer all that processor's instructions (some Snapdragons), such a game ends with "illegal instruction".
- The launcher says where the compiled files go as you choose your disc, and lets you pick another folder there.
- Reports leave out your account name in Windows' short form (`ALICES~1`), where the home folder is reached by a link, and where the name has accents, too.
- When the game froze and Windows closed it, the launcher says so.
- "This download is incomplete" is said only when a file is gone. A file that an antivirus holds for a moment is waited for.
- The launcher starts faster from FAT and exFAT drives (many USB sticks and cards): the game's files are no longer read whole each time.
- Files that Finder or Explorer leave in the download's folder no longer have the game built again.
- The first press of Enter, or of a controller's A, does what the menu's highlighted button says, in its questions too, and a key held since the game answers nothing. It did nothing where a mouse or the program itself had opened the question. The same goes for the launcher.
- Launcher 48: moving the files folder, or unpacked discs, to another place no longer loses the rest of a file the drive couldn't read to its end. Such a file stays where it is, and the launcher names it.
- The screen changing its mode just as the game starts (full screen, a monitor waking up) no longer ends the start with an error about the graphics card.
- Pictures between the game's frames: something laid exactly at the edge of the view, such as a veil over the whole picture, could be missing from some of them, so that it flickered. It stays now.

## [0.10.1] - 2026-12-29

Windows and Android only. Linux, macOS and iPad get these changes with the next version.

- The European disc can be recompiled again (#14). It uses the original 50/60 Hz prompt.
- Android: the limits for a slow graphics chip hold from the first picture on, not only after some seconds (#8).
- Short knocks reach the controller's rumble again: one the game began and ended between two looks was lost.
- NVIDIA: the graphics driver stays loaded until its own threads have finished, as the game closes or draws again after a lost card. It was unloaded under them, which could crash.
- Sound: "Sound off" on the settings' Game page, and a key or button of your choice for it (Controls page).
- Sound for one ear, unequal ears or a quiet evening: the same sound on both sides (mono), a balance, and a night mode that makes loud moments quieter and quiet ones louder. All are off until you choose them.
- A third preset, "Balanced", between "Low-end" and "Desktop" on the Display page.
- Texture packs: PNG textures with simple, repeating pictures load faster.
- A troubleshooting page (docs/troubleshooting.md): what the launcher's and the game's messages mean and what helps.

## [0.10.0] - 2026-12-27

- The European disc: a frame in a PAL picture size was taken one line too tall, which reached into the game's own memory.
- The first time you start the game, its language is your system's, if your disc has it. It was always English. A language you have chosen stays.
- Android: a new installation pauses the game while another app is in front: in split screen, under the notifications, on a call's screen. It goes on when you are back. "Pause when another app is in front" in the menu turns this on or off.
- Steam Deck: in game mode the game starts full screen. Its small window was enlarged and blurred.
- When the game stops with an error, the launcher offers "Save crash report": one file with the logs and your newest F9 capture, to send with a report. Nothing is sent by itself.
- Android: another game's disc image (.iso, .rvz) is refused after its first bytes, with the code on its disc. It was copied whole first.
- The sun's glare is no longer drawn wrongly for a moment when the computer is so busy that drawing a picture takes over a second.
- Sound: on a Bluetooth headset whose microphone is in use, and other devices of a low sample rate, music and voices no longer have a harsh hiss or ringing over them. Every other device sounds exactly as before.
- "Previous saves" lists each copy under the date it was made on, also after your computer's clock was ahead and then set right.
- Memory cards: a file in the card's folder that can't be read (no right to it, a damaged disk) no longer keeps the game from making or importing saves. A message names the file and says to move it away.
- After later updates the game is built again only when its code has changed. This update builds it once more.
- The launcher's download line and building time are wholly in German, French, Spanish and Italian. The time left was in English.
- The launcher calls a disc image damaged only when it is. A full drive or a folder that can't be written to is named for what it is.
- Windows: a download or update in the launcher that breaks off goes on where it stopped. It began again from the start.
- The launcher finishes an update that was cut off (a power cut, say) the next time you start it, and its leftover folder of over 1 GB is removed. A "Play ..." file to start is always there.
- The launcher waits longer for an antivirus that is still reading the game it has just built, and tries once more when one is in the way, where the build used to fail.
- The launcher says so when its folder is on a drive that was taken out during a build, or when the drive with the temporary files is the full one.
- Building leaves less on the disk: the recompiled code goes once the game is built (not on a Mac), and on Linux no second copy of it stays in your home folder.
- "Room on the disk" in the launcher also shows the download itself and what updates that didn't finish left beside it, which can be removed there.
- The launcher's line on which file to choose is in German, French, Spanish and Italian too.
- Windows: the game starts a little sooner.
- Windows: the launcher finds a disc's files in a very deep folder, on a network drive too.
- Windows: with the data folder very deep in other folders, the game finds its save at the next start. It made a new one beside it each time.
- Windows: a file with half a character in its name (rare) no longer ends the program when it lies beside a disc.
- Linux: building the game takes less time and much less room.
- Mac: Apple's Metal accepts the game's shader again. It had refused it, and nothing was drawn.
- Mac: textures seen from far away have the detail the game asks for, and the texture LOD bias setting works. Metal ignored both.
- Android: a phone that goes off just after copying or building no longer leaves half a game that counts as ready. A game that isn't whole is built again, and the old copy goes only once the new one is safely stored.
- Android: when memory is short and Android ends a part of the build, that part is started again, up to twice, instead of the whole build stopping.
- Android: a copy or a build that was cut off is told of when you next open the app. One that ends while you are in another app tells you in a notification.
- Android: in split screen or an upright window the touch buttons are as wide as a thumb, at the size you chose. They had shrunk to half of that.
- Android: Play pressed right after leaving the game waits until it has ended. The new game could be closed together with the last one.
- Android: plain messages, with what to do, when the game has to be built first, when an SD card or USB drive is taken out during a copy, and when the phone doesn't give the app its storage. In that case the app asked for the game again; it now says that your game is still there.
- Android: a saves file that was cut off while it was copied is always refused, and your saves stay as they are. One cut exactly between two files was taken for whole, and only the saves before the cut came back.
- Android: after later updates of the app only what they changed is compiled again, not all of the game. The compiled files (hundreds of MB) stay on the phone for this while it has 2 GB free, and go when a new copy of the game needs the room.
- Android: up to six of the game's files are compiled at once, as far as the phone's memory allows. Many phones compiled only one or two at a time.
- Leftover files of up to 100 MB in the data folder, from a game that ended while it saved its compiled shaders, are removed.
- The screen may turn off, as in other programs, once the game has been paused and untouched for a minute: its menu is open or it waits behind another window. The game kept it lit, on a phone until the battery was empty. The game and its sound wait where they were.
- The game asks far less of the processor. On one computer with a GTX 1080 Ti, in races without a window, the game's own work for a picture went from 6.1-6.8 ms to 3.3-3.7 with one player, and from 8.9-9.2 to 3.7-3.9 with four.
- The same races: preparing a picture takes 0.31 ms instead of 0.74 with one player and 0.65 instead of 2.05 with four, and drawing it 0.6 ms instead of 1.09, and 1.1 instead of 2.7.
- The graphics card has less to do for the same picture: fewer pixels are worked out and then covered by others, and grey textures take a quarter to half of the memory.
- The sound's work on the processor is about a tenth of what it was with many voices playing.
- Pictures between the game's frames (90, 120, 144 Hz and more) cost the graphics card about a quarter less with one player and half with four, measured on the same computer.
- Fewer stutters: the game no longer stands still while a busy drive is asked about the memory card, which could take seconds. Saves are written while the game goes on.
- Fewer stutters: compiled shaders are no longer saved in the middle of a race, and those the first pictures need are ready before the first picture.
- Smoother while other programs keep the computer busy. The game wakes on time for its next picture, where it had been over a millisecond late about one time in seven.
- A button press shows sooner at the game's own frame rate: after about 30 ms instead of 41 on the title screen, and 36 instead of 40 in a race on a busy computer (measured without a display).
- Pictures between frames are spaced evenly at rates that aren't a multiple of 60, such as 90, 144 and 165 Hz.
- A graphics card that can't keep up gives up only as many of the pictures between frames as don't fit, then some of an automatic resolution, and has both back when there is room. This now works on computers too.
- The window closes at once when you quit. It could stay for a second while shaders were saved.
- The menu, SMAA and FSR keep their compiled shaders for the next start, too.
- Less graphics memory: what SMAA, FSR and pictures between frames used is given back soon after you turn them off.
- Less heat and battery use in menus and pauses: the processor is woken far less often, and the open menu is drawn only a few times a second while nothing changes.
- Texture packs: PNG textures load about twice as fast. Screenshots and dumped textures are saved faster and are a little smaller.
- Building the game needs less memory, so a computer with 4 to 8 GB free can compile more files at once.
- New: disc speed, for shorter loading times: 2, 4 or 8 times the console's, or as fast as your computer reads. How the game plays doesn't change. It stays at the console's speed until you choose another.
- New: brightness, contrast, gamma and saturation, and an aid for each of three kinds of colour blindness. All are off, and the picture is the game's own, until you set them.
- New: a "Least delay" button in the menu sets everything that shortens the time from a press to the picture, and keeps your frame rate. The picture may tear.
- New: the menu is in English, German, French, Spanish, Italian, Dutch or Portuguese. It follows your system's language, or the one you choose. The Android app speaks the same seven: your phone's language, or the one chosen for the app in Android's settings.
- New: touch controls on an iPad or iPhone, shown while no controller is connected. On a computer with a touch screen they are off until you turn them on.
- New: touch controls can be moved by finger, on Android as well, and their size and strength set.
- New: "The D-pad steers", for each player, off by default. An arcade stick, or a controller without a stick, steers that way by itself.
- Controllers: a single Joy-Con held sideways and a steering wheel can be played with without setting anything up.
- Controllers: the menu names buttons as they are printed on yours (Cross, ZR, Z), and has a page to test controllers and see their battery. LB and RB turn its pages.
- Controllers: one button in the menu sets up two players with a keyboard and one controller.
- Controllers: a stick or key that hangs after the menu closes no longer keeps the game from taking any input.
- A graphics driver that resets no longer ends the game: the window stays and the race goes on. While no graphics card is there (a driver update) the game waits, and its window can be closed. Only a third reset within two minutes ends it.
- A short lack of graphics memory, for a screenshot or a texture, no longer ends the game.
- Settings emptied or cut short by a power cut or a full drive come back from their last good copy.
- A drive or network folder that goes away while you play no longer freezes the window.
- Sound: with the volume under 100 %, quiet sounds are no longer slightly distorted.
- Full screen moved to another monitor takes that monitor's refresh rate.
- The performance overlay (F3) says what is holding the frame rate back.
- Android: without a controller, the phone's own motor plays the rumble. "Feel each press" makes the touch buttons buzz, and is off by default.
- Android: the game eases off while the phone is hot or saves its battery, with fewer or no pictures between the game's own.
- The launcher's Update button finishes (launcher 43): the new version was put in place, but the launcher then stayed at "Unpacking and installing..." for good. 0.9.0 still does that when it updates to this version: end it (on Windows with Task Manager; restarting the computer does it too), then start the launcher again, and the new version is there.
- Saves: a save that a virus scanner, a cloud program or a backup has open just as the game starts is waited for, and is no longer taken for one that isn't there. That made a second save file beside it (its name ending in `~2`), and from the next start on the game went back to the old one. If the file stays held, the game says which one it is on screen, makes no new save in its place, and has it again at the next start.
- Saves: if you have such a pair, the game now uses the one that was saved last. It says so on screen, the menu's Memory cards shows which file is in use, and neither file is ever deleted by itself. To go back to the other one, delete the one in use there (a copy of it is kept).
- Phones with a 90 Hz screen (#8, a Redmi 14C): at the game's own frame rate, Android is asked to run the screen at 60 Hz, so every frame is shown for the same time. At 90 Hz the frames came after one refresh and then two (11 and 22 ms), which feels slower than an even 60. The game then paces itself by the refresh Android reports, which it didn't see change before.
- Phones on Android 13 and later (#8): the game's threads, the GPU thread, the sound's and the drawing thread tell Android how much work each frame takes, so it gives them fast cores and clocks before a frame runs late, not after.
- Display: a new "Low-end GPU" choice (`low_end_gpu` in mkdd.ini: auto, on or off) (#8). On a small phone GPU (Mali-G31, G51, G52 or G57, the smaller Adrenos, PowerVR) or a phone with 4 GB of memory or less, auto starts with half the columns of the wide picture and no pictures between frames, and brings each back once the GPU's times show it has room. Before, that only happened after ten slow seconds, and never on a GPU that can't time itself. Computers are left as they were.
- Phones, tablets and iPads: leaving the game for another app or the home screen stops it properly again. The picture, the sound and the game's time stand still, after a save under way is finished (three seconds at most), your settings are written at once, and the game goes on where it was when you come back. The system's message that the app is leaving didn't reach the game before.
- Android: closing the app from the list of recent apps gives the game up to five seconds to finish what it is writing, instead of one.
- The launcher (now version 42), on Linux: started from another launcher that is an AppImage, the build and the game no longer get that program's own libraries; the bundled compiler ignores a developer's include and library settings; when the system's security rules (SELinux, AppArmor) refuse to start the compiler, the message says so; on Bazzite and Fedora Atomic it suggests rpm-ostree for Vulkan, and a disc kept in the download folder is found again after the folder is moved.
- Plainer words for the European disc: it is called experimental.
- RecompLauncher shows a plain disc image (.iso or .gcm) that matches Redump's record of the USA or European disc as verified.

## [0.9.0] - 2026-12-25

- Android: importing saves is all or nothing. If the phone runs full or a file can't be replaced half-way, the saves you had are put back, and a folder where a save belongs is left alone.
- Starting the game again (a reset, a change of settings) also works from a long path on a network folder, and where the console window's output can't be handed on.
- Saves: signing out, shutting down or a crash waits for a memory card write under way, on Windows, Linux and macOS. A save file marked read-only is written over instead of refused.
- Memory cards in the menu: the saves on each card listed with their size and time, to export, import (.gci, .gcs, .sav) or delete, and a card can be taken out and put back. Saves that other card managers left in the card's folder are taken in.
- Texture packs made for Dolphin load as they are, with their `tex1_...` file names.
- Display: presets for a low-end and a desktop computer, and the picture's settings back to their defaults with one button. A frame rate of your own (31 to 1000 pictures a second), and the menu's own size (75 to 200%).
- Controls: the defaults are asked for first, as one press lost every control you had set; "Try it" beside the rumble strength.
- At frame rates above the game's own, a camera that zooms in one step (a cut to a telephoto view) is no longer blended through the zooms between.
- The window: a picture the graphics driver refuses is tried again instead of ending the game, also when graphics memory runs short for a moment; the menu says why a graphics card you chose isn't in use; each graphics card keeps its own file of prepared pipelines.
- A screen that has gone dark no longer keeps the game drawing for nobody.
- Things a console lets pass no longer end the game: odd thread calls, some writes to the command processor, and sound chip commands it ignores.
- The log is written on threads of its own, so a slow disk no longer holds the game up; its last lines are in the file after a crash (`QILIN_LOG_DIRECT=1` writes it as before).
- Android: a Stop button for a build or a copy (what is compiled is kept); the reason a game ended by itself, such as too little memory, is said back in the app; a file whose compiler Android ended for lack of memory is compiled again on its own; the app's screen keeps clear of the status and navigation bars.
- Android: the touch controls step aside while a controller is used and come back at the next touch; their size and strength can be set; "Remove the game from this device" frees the image's and the build's gigabytes and keeps your saves.
- macOS: Finder says that macOS 14.5 or later is needed, before a build that would fail.
- The downloads' READMEs name every kind of disc image that is read, and what to do when Windows 11's Smart App Control stops the launcher.
- Building: a refused download is asked for again in every packaging script and in CI, and with Visual Studio no more files are compiled at once than the computer's memory holds.
- Saving and closing: closing the window, Quit in the menu and "Restore and restart" finish a memory card write under way first. A save made just before could be lost.
- Restoring an earlier save works when the save file is read-only, and a save is written before the game pauses in the background.
- LAN play: two games on one computer find each other again when it is on a network as well.
- F12 takes a screenshot (`screenshots/` in the data folder), and the menu opens that folder and the data folder, and copies the details a report needs.
- New: the menu opens when the computer has slept (on). Off unless you turn them on: pause while another window is in front, open the menu when a controller being played with goes away. None acts while LAN play is on.
- The window opens where and as large as you left it, and always fits the screen.
- Back + Start opens the menu without either button reaching the game.
- Controllers: the paddles, Share and the touchpad's click can be given to any control; the keypad's Enter works with Alt for full screen; on Linux, a controller your account may not read is named, with what to install.
- mkdd.ini is written only when something changed; an edit made while the game ran is kept as mkdd.ini.edited, and a settings file that is a link stays one.
- Sound: a computer that keeps running dry gets a little more sound in hand by itself, and goes back when it no longer needs it; a sound device that is slow to open no longer holds the game up.
- Graphics: a scale or a smoothing the card has no memory for is refused with a message instead of ending the game; a card whose driver can't start the game is passed over for the next one; a graphics driver that stops answering is said, with what to do, instead of a window frozen for ever; the picture goes on while the window is moved or resized.
- After a start that never showed a picture, the next one leaves other programs' overlays out (`QILIN_VULKAN_LAYERS` decides it by hand).
- FSR 3 runs only where the graphics card can take its shaders, and turning it on no longer stops the picture while they are made. FSR 1 no longer leaves dark or bright dots at hard edges.
- A render resolution above the window's is averaged down over all its pixels, so thin lines no longer flicker.
- At frame rates above the game's own, a picture in which nothing moved is no longer drawn again (a paused race).
- Textures share blocks of graphics memory, for fewer and faster allocations.
- A crash of any kind leaves one whole report in the log, and a message box says where it is. A computer short of memory or threads slows down instead of ending the game.
- Disc images: also read from .zip, .7z, .gz, .xz, .zst and .bz2 archives and from split images (.001) by the recompiler and `qilin-disc`, as well as .tgc and NKit's first format. A damaged image is named as damaged. (Archives are unpacked once, to a cache: `docs/disc.md`.)
- The recompiler: more switch tables and constants are proved, and loops are taken for waits only when they are. The first start after this update compiles the game once in full.
- The launcher is new (40): the big files can go to another folder or drive, split disc images are joined, the window speaks German, French, Spanish and Italian, and a stopped download goes on where it was.
- Android: "Import saves" reads the zip "Export saves" makes; what it replaces is kept. A build goes on with the screen off, a copy isn't refused for space Android can free, and a device without a file screen gets a message instead of a crash.
- Building: a refused download is tried again three times, its SHA-256 checked as before.
- LICENSE says what was already so: nobody may use the project without the owner's written permission.
- At frame rates above the game's own, some karts' wheels no longer shrink and grow as they spin (a player's report). The wheels of most karts are scaled and lean slightly, which left their matrices with no plain rotation to blend, so the pictures between frames blended the numbers one by one: a wheel could shrink to almost nothing in the pictures between two frames about every eighth frame at speed. Such a matrix is now split into a rotation and a stretch, and anything that spins keeps its size (`mkdd_interp_test` checks it).
- Phones: much less memory traffic for the GPU (issue #8, a Redmi 14C). The frame buffer was read from memory and written back whole at every copy the game makes of it, a dozen times a frame in a race; now only the part drawn is, starting from the clear where there is one, and a depth nothing reads is not written. In a captured one-player race frame that is 13.5 MB a frame instead of 87.6, and in a four-player one 13.5 instead of 257.8, the picture the same to the bit. The log says every 1200 frames how much it is.
- At the game's own frame rate (the default on Android) the picture is copied out of the frame buffer once a frame. It was copied twice, the second time after another read and write of the whole frame buffer.
- Phones: when the GPU can't keep up with the game for ten seconds, the pictures between frames stop first, then the picture of a wide screen is drawn with 640 columns instead of 1280 (only with the render resolution on auto). Both come back once if there is room again; the log and the Display page say so, mkdd.ini stays as it is, and choosing a setting there starts afresh.
- Phones: the shaders needed before the first picture are made several at a time, and a shape on screen no longer waits for a queue of others to be compiled before its own.
- Phones with two or more fast cores: the game's threads run on those, and the sound's, the disc's and the clock's on any. The game's code on the phone is linked so that its parts call each other directly.
- The mouse cursor hides after three seconds without the mouse over the game's window, and comes back when it moves, clicks or scrolls, or leaves the window.
- At frame rates above the game's own, karts' wheels no longer spin backwards for a moment about every eighth frame at speed. The game counts a wheel's angle up to half a turn and starts again at 0, since its tyres look the same turned by half; the pictures between frames turned the wheel all the way back. They now turn it on, as the game means it. The shine on Koopa's and Paratroopa's shell wheels follows.
- At frame rates above the game's own, textures that spin in place (the rotor of Yoshi's helicopter, the wheels of the traffic) turn evenly between frames: they shrank a little towards the middle, by 5% on the rotor, or stood still until the next frame.
- A copy of the frame buffer in RGB565 or RGB5A3 has exactly the colours of a texture with the same bits: the top bits repeated below, no longer the nearest fraction of 31 or 63 (one step of 255 in some values).
- A half-size copy with the vertical filter on keeps each line it reads inside the copied area, so its first and last rows are filtered as the rest. The box of four pixels could reach a line too far there.
- The DSP's address registers and product rounding, and its boot and control, are now the author's own code in place of versions that may have been adapted from Dolphin's (GPL-2.0-or-later; `docs/prior-art.md`). Releases before this one contain the old code. A new test drives the DSP's start, its loader, a switch of tasks and what must stop with a message.
- The floating-point estimates (`fres`, `frsqrte`, `ps_res`, `ps_rsqrte`), `stfs` and `psq_st`'s conversions, `lfs` of a NaN, the 25-bit rounding and the single multiply-add's one rounding are now the author's own code, from AV-Flipper QilinRecomp, in place of code adapted from Dolphin (GPL-2.0-or-later); the `frsqrte` test values from Dolphin's unit tests are replaced by Andrew Church's, on which no copyright is claimed (`docs/prior-art.md`). Compared bit for bit with the old code, everything gives the same results but one case, where the old one was wrong: a single multiply-add with a double operand whose terms nearly cancel and leave a result exactly half way between two singles was sometimes rounded to the wrong neighbour. Releases before this one contain the old code.
- The graphics shaders, the recorder's lights, viewport, depth range and fog terms, and the table that makes logic operations by blending are now the author's own code, from AV-Flipper and Billy Hatcher QilinRecomp, in place of versions that may have been adapted from Dolphin's (GPL-2.0-or-later; `docs/prior-art.md`). Releases before this one contain the old code. `mkdd_render_test` checks them case by case: lights, texture coordinates, the texture environment, indirect textures, fog, Z textures, the dither, viewports, every copy format and FSR 3's motion vectors. What changes in the picture:
  - Dithering comes after the fog, not before it: at most 3 of 255 on a surface with both.
  - A mirrored viewport's motion vectors (FSR 3) are placed as its picture is; they were a sixth of a console pixel off.
  - A Z texture is the last stage's texel, not the last one any stage sampled.
  - Gamma applies to copies to the frame buffer alone, not to copies into textures.
  - On graphics cards without logic operations, the ones made by blending are right for black and white in all but two cases (or-reverse and nand).
- Settings and F9 captures are written on a thread of their own. F3, F11, closing the menu and the game changing its sound or video mode each wrote mkdd.ini with a disk sync on the thread that presents the picture, and an F9 capture wrote its archive (megabytes) there too: the game stopped for the write. Only the newest of several settings saves waiting is written. A failed settings save is now said on screen as well as in the log. The writes are waited for when the program ends, restarts or stops on an error.
- An F9 capture's pictures are made into PNGs on the file thread with the archive, no longer on the thread that presents: each of the four took about 16 ms there at 1920x1080, between the frames being captured. The archive is the same, byte for byte. The pictures kept for it are held to 96 MB; past that the rest are made into PNGs as they are taken, as before, and the log says so once.
- Recording the game's frames takes less of the GPU thread's time: about 14% less in a captured one-player race frame and 18% in a four-player one (843 draws, 137,000 vertices), the picture unchanged. The frame's vertices and indices grow without a call for every primitive; the vertex decoders skip their index checks where every array they read holds as many elements as an index can number; a model that only moves its vertex arrays keeps its vertex format's decoding plan; and the per-primitive path does less (the registers handed over once, the decode checks and the rare formats' reader out of the way).
- `--bench-record` also gives the recording thread's CPU time (median, lower quarter, fastest), which a busy machine moves less than the clock's times.
- Pipelines: the ones first met in the last 20 s before the program ends (window closed, quit from the menu, the game ending itself) are now written to pipelines.keys too, and compiled ahead at the next start instead of on the drawing thread. The end's save also waits for a periodic save under way, so the two can no longer write the file at once and lose a batch.
- Loading: the disc is read on a thread of its own while the drive's time passes, instead of on the game's thread when the read ends. With a disc image the system had not cached yet (on a hard disk, the first play after starting the PC), every read stopped the whole game for as long as the host took: in a 50-second attract-loop run, 10 s in all, up to 0.84 s at a time, the movie and frames freezing with it. Now the game waits 0.07 s in all, 3 ms at most. A read the host is still making when the drive's time is up ends when it is done, as a slower drive's would. `MKDD_DVD_TRACE=1` logs each read's host time and wait.
- Test runs: `MKDD_EXIT_AFTER=<seconds>` ends the program by itself after that long, flushing the log and a Vulkan validation layer's messages, which a run stopped from outside lost.
- Renderer: the 5-, 4- and 3-bit indirect formats take the offset from each component's high bits and the bump alpha from the low ones, as the console's library documents them. An indirect stage set to take the level of detail from its unmodified coordinate (GXSetTevIndirect's utc_lod, as GXSetTevIndTile sets it) now does. It took it from the offset coordinate, so a tiled or warped texture could pick a blurrier mip level. The first use of each indirect set-up is logged ("gx: indirect: ..."). `mkdd_render_test` checks both.
- Renderer: fog range adjustment follows the SDK's table: each entry is the factor on the fog's distance at 32, 64 ... 320 pixels from the centre column (256 = 1), read nearest the centre first. It was read the other way round, at a quarter of its value and against the viewport's width, which left the screen's edges almost unfogged. Mario Kart: Double Dash!! itself never turns it on; `mkdd_render_test` checks it.
- Picture: each display list is copied as the game sends the call to it, and the GPU thread draws the copy. The GPU thread can be a frame behind, and a model's list the game had freed by then (its memory cleared or used again as a course or menu changes) was read as it was being cleared: the game stopped with "unknown command", or drew the wrong thing. `MKDD_GPU_COPY_LISTS=0` reads them from memory as before.
- The opening movie's sound no longer drops out for 15-70 ms after each hitch of the PC: the sound's clock now starts again after a stall of a buffer or more, as the picture's retraces do, instead of catching up while the movie (which hands out its sound with each frame it shows) had none to give.
- Renderer: a vertex format written through one of the command processor's register aliases (0x58 for 0x50, 0x7B for 0x73, as the console decodes them) now takes effect, in the decoder and in the display-list copier alike; it was stored where nothing read it, and the next draw's vertices were misread.
- With LAN play on, the log's five-second report counts the Broadband Adapter's frames sent, received and given to the game.
- At a wide aspect the iris wipe around a kart that Lakitu fishes back onto the course is round again (it was stretched into an ellipse).
- Renderer: the game's Z16 depth copies (the heat shimmer's) have their two bytes the right way round; the SDK sends them as copy format 0xB, which had them swapped.

- PC steering wheels (Logitech, Thrustmaster, Fanatec and others SDL knows as wheels) can be played: SDL gives a wheel no button layout, so it was ignored; one is now made from the wheel itself (the wheel steers, the pedals are the triggers, the paddles the shoulders). With `device = wheel` such a wheel is the game's own wheel: its steering the whole way without a dead zone, the pedals by their travel, and the game's force feedback turns the wheel through SDL's haptic constant force.
- At high frame rates the HUD marks that follow karts (a player's mark, the alarm, a bomb's) move between frames with the karts under them instead of stepping at 60 a second.
- Renderer: indirect texture matrices with a large scale exponent (the third register's two bits) are read whole; a mirrored viewport's pixel-centre offset goes the right way; a texgen count above eight no longer overruns the shader's arrays.
- The 5.1 surround decode's rear filter is 3 dB down at 7 kHz as intended (it was at about 4.7 kHz, muffling the rear speakers).
- Memory card status offsets are laid out from the file's own formats when it has no icon address, as the SDK does.
- After the game's own reset, OSGetResetCode gives the restarted game the code it reset with, instead of a cold boot's 0.
- LAN play: copies on a computer with no network connection find each other over the loopback interface, and a socket in error no longer spins a core.
- A disc read starting exactly at a file's end no longer stops the game.

- LAN play: the settings' new `[network]` section (and the Game page's LAN play box) fits the Broadband Adapter, and the game's own LAN mode runs between copies of the game on this computer, the local network, or computers named in `peers`, over UDP. Android asks for network access and holds Wi-Fi's multicast lock while the game is in front.
- The Logitech Speed Force steering wheel: a player's `device = wheel` (the Controls page's Wheel box) makes their port the wheel the game supports, steered with the stick, A and B the pedals, its force feedback the rumble.
- The Game page has a disc drive cover: opened, the game stops and shows its own "the Disc Cover is open" message; closed, the image is read again, and another game's disc there is reported as the wrong disc until the right one is back.
- A tap on the reset button shorter than a frame now reaches the game, and the switch reads pressed for 40 ms after it is let go, as the console's does.
- Split screen at a wide aspect: the cameras are widened on the game's own thread at the end of its drawing, so a frame's views no longer come out at two different shapes when the setting changes.
- A wait made with the game's scheduler switched off (during a reset, for one) no longer lets another of its threads run, as on the console.
- On Android phones with fast and slow cores, the shader compile threads are two at most and kept to the slow cores, leaving the fast ones to the game (issue #8).
- A save backup interrupted by a crash no longer leaves its staging folder in the save history for good; the DSP's raw writes to audio RAM no longer stop the game at the first one; the Arcade GP launcher warns when Dolphin is older than the version the Triforce needs.
- Formatting a memory card also removes the copies of saves its folder held beside the card's own, which came back at the next start.
- The Arcade GP companion window keeps an error on screen until it is read, and names a Dolphin path that no longer exists.
- At high frame rates, models drawn under the race camera with their own near and far planes move with the camera instead of sliding against the course.
- A disc image that stops answering (a USB drive unplugged, a network share gone) no longer ends the game: reads are tried again while the game runs on, the image is opened again, and after a few seconds the game is told the disc is missing and shows its own message; it carries on as soon as the image can be read again.
- A PAL console set to 50 Hz locks to a 50, 100 or 200 Hz display and is no longer steered towards a 60 Hz one, which made its speed wander.
- Turning vsync on or off in full screen picks the right full-screen mode at once; the reset button can be bound to and held on any controller.
- On GPUs without logic operations, four logic ops are now drawn exactly; indirect bump alpha no longer overflows; RGB565 and RGB5A3 copies match the texture the game reads back.
- Memory card deletes and formats survive a virus scanner holding the save and a power cut straight after; the game starts with slot A empty when the card folder can't be made, instead of not at all.
- The launcher no longer reads the whole disc image twice to extract it, and judges free space correctly for RVZ, WIA and GCZ images. Android refuses an image copy that ended early and frees a cut-short import before checking space.
- The build now carries a pipeline seed of 858 pipelines (22 ubershader blend states and 836 specialised shapes) recorded across races, cups, time trials, split screen and battle, so a first run no longer pauses on the drawing thread while those shaders are built. The seed tool reads older 12-byte journals and adds the ubershader record each specialised key needs.

## [0.8.8] - 2026-12-22

- Fix Android APK compilation with the Java 8 language level used by the app.

## [0.8.7] - 2026-12-22

- Add the Arcade GP launcher and integrate Double Dash runtime improvements.
- Fix disc and launcher checks across Windows, Linux, and macOS, including remembered relative disc paths.
- Redact local profile paths in crash reports and GPU captures.

## [0.8.6] - 2026-12-19

- Batch Vulkan texture uploads and post-processing descriptor updates, reuse copy descriptors, samplers and recently used pipelines, and create multisample shaders only when multisampling is used.
- Decode more GX texture formats with ARM64 NEON, skip redundant allocation and initialization, and retain palette and texture-cache metadata across frames.
- Reduce work in GX FIFO, vertex decoding, HUD classification, guest memory access, controller polling and Android touch handling.
- Reduce scratch copies and repeated timer work in audio, and accelerate CPU-drawn screens on ARM64.
- Read contiguous CISO and GCZ blocks together, reduce RVZ padding and decode overhead, and improve compressed-disc caching.
- Use less memory hashing Android compilation inputs, carry forward completed generation and compilation work when restarting a build, and reduce kit extraction and launcher overhead.

## [0.8.5] - 2026-12-19

- Android uses the GameCube's 1× internal resolution on Auto, including on existing installs. New settings use the game's own frame rate to avoid drawing extra frames on high-refresh phones. Update the APK and tap **Build game** to pick up the new runtime. ([#8](https://github.com/Qilin1066/MarioKartDD--QilinRecomp/issues/8))
- ARM64 decodes full RGB565 and RGB5A3 texture tiles with NEON. The renderer also skips redundant work during presentation, and the texture cache skips locking the pack worker when it has no updates.

## [0.8.4] - 2026-12-18

- Run the Android JVM tests on Java 17 in Windows CI.

## [0.8.3] - 2026-12-18

- Fix compiler compatibility for the Windows UTF-16 path fallback.

## [0.8.2] - 2026-12-18

- The sun's glare and other effects that read the picture's depth back no longer go wrong for a frame on a slow or busy computer: the game's read of such a copy waits for the renderer as long as it keeps going (a second without progress, five seconds at most), not a fixed quarter of a second after which it read stale memory. A new test, `mkdd_cpu_copy_test`, runs without a GPU.
- mkdd.ini's `texture_lod_bias` is written and read with a decimal point whatever the system's number format (where a comma is the decimal point it was written "-0,5" and then refused), and "0,5" is taken too; values like "inf" or "0x0.4" are refused. A settings file whose lines end in CR alone (old Mac line endings) is read line by line instead of all its settings going back to their defaults.
- Disc images: an image another program also has open (a download manager, a sync client, a copy still being made) is read on Windows instead of being reported as damaged; on Linux and macOS a pipe or device given as the disc is refused at once instead of waiting for ever; `qilin-disc dol` and `extract` leave no half-written file or folder behind after a failure; a GCZ whose last block was compressed with its padding is read; the disc check says when a folder can't be opened (closed to the player, or the drive not answering) rather than calling it moved or deleted.
- `qilin`, `qilin-dsp` and `qilin-disc`: `--help` prints the usage and succeeds; a listing written over its own main.dol is refused; a folder that can't be made is said plainly instead of an internal error or a crash; `identify --build` without a title says so.
- Windows: a game started without `LOCALAPPDATA` in its environment uses the profile's AppData\Local instead of stopping; the data folder's lock still held for a moment by a virus scanner after the last run is waited for, so a second copy of the game on the same folder is still noticed.
- The game's reset (when the game resets itself through the console's OS, as it does with the memory card busy) lets a memory card write under way finish first, up to ten seconds, as the console's card library does: before, resetting during "Saving..." lost that save.
- Android: **Back now opens the settings menu.** SDL's game view took the Back key (and the edge swipe) as a key of its own, so the earlier change never ran and Back did nothing; it is now taken before SDL (a controller's or mouse's Back is still the game's).
- Android: copying the game image and building the game run under a foreground service with a notification showing the progress, so they go on when you switch to another app or the screen turns off (Android could end the app and lose the build); the app asks once for permission to show the notification.
- Android: the build compiles several of the game's files at a time (up to four, as the phone's cores and free memory allow) instead of one by one, and a build that is interrupted (the app closed, the phone restarted) goes on from where it stopped: files already compiled are kept until the build finishes. Before starting, it checks there are about 600 MB free and says how much is needed if not.
- Android: a new **Export saves** button puts the game's saves (the memory cards' `.gci` files, which Dolphin reads too, the previous saves and `mkdd.ini`) in a zip wherever you choose: the app's own storage is private and is deleted when the app is uninstalled.
- docs/input.md describes the Android touch controls: the layout, automatic acceleration and when it applies, B and the rocket start, the Settings button and Back.

- Scripts: `mkdd.sh` and the packaging and check scripts clear `CDPATH`, so with it set a relative `cd` no longer goes to a folder of that name elsewhere or prints the folder into a path (`$(cd ... && pwd)` held it twice); a new test, `mkdd_shell_syntax_test`, parses every shell script with sh and bash (bash alone for bash scripts)
- mkdd.ini saved as UTF-16 (Notepad's "Unicode", PowerShell's Out-File) is read; before, every setting in it went back to its default.
- mkdd.ini takes values as the menu and README show them: render_resolution = 4x, msaa = 8x, anisotropy = 16x, volume = 80%, latency = 40 ms (a wrong unit is still reported).
- Previous saves (settings menu) names the game's save and time trial ghosts plainly ("Card A: MarioKart Double Dash!!", "Time trial ghost"), not by their encoded file names.
- Android: the game's log also goes to the system log (fatal errors and crashes as errors), so *Save troubleshooting log* has it even when mkdd.log couldn't be written; the start-up hint names the Settings button, and restoring a save says the game reopens.
- Linux and macOS: a restart after the game's reset that can't start the program again says why (the system's reason).
- The settings menu's About credits AMD FSR 3 as well as FSR 1; the README lists .gcz, .rvz and .wia for the disc reader and the APK, says where Android keeps saves (uninstalling deletes them) and what to send when the app stops on the logo.
- **The launcher no longer rebuilds the game at every start** (Windows and Linux downloads): `game.txt`'s list of old files to tidy away named `work/built-with.txt`, the launcher's own record of the build, so it was deleted before being checked.
- On GPUs whose images can't be as large as the render resolution asks (a Raspberry Pi 4 at 7x or 8x, many phones at the highest settings with a wide picture), the game uses the largest resolution that fits and says so in the log, instead of stopping with a Vulkan error.
- A game that stands still in a loop with interrupts off (where no retrace comes to report it, as on the Nintendo logo in issue #7) now says so in the log at the watchdog's 10 s and 60 s, with what each of the game's threads waits on.
- The game's reset waits for its reset functions for ten seconds of game time, not ten thousand short waits, which could pass in well under a second when timers fell close together and stop the game with "a reset function never says it's ready".
- A disc of another region or revision is refused with a message that names both supported releases (USA GM4E01 and Europe GM4P01), not the USA one alone.
- Source build on Windows (`Play Double Dash.bat`, `Update Double Dash.bat`): checking whether the disc's main.dol changed takes 0.1 s instead of 25 s, and the disc picker shows .gcz, .rvz and .wia images, which the build reads (`mkdd.sh` names them too).
- Android: a failed build says why: the disc check's own words (another game or revision), or the step's last line, instead of an exit code; a compiler stopped by Android's low-memory killer is named as running out of memory, with what to do.
- Android: error messages read plainly (no empty dialog, no "java.io.IOException:" prefix, "This phone ran out of storage space" for a full phone), and a failed log save has its own title.
- Android: choosing an image checks there is room for its copy first and says how much is needed; the copy shows "N of M MB" as it goes.
- Android: the screen stays on while the game image is copied and the game is built, and a build survives the launcher's screen being re-created (rotation, font size, language): its progress and result reach the screen that is showing.
- Android: a phone whose driver offers an older Vulkan than 1.3 is told which version it has (and that a system update may bring a newer one).
- Android (PC-built app): playing a second time no longer closes the app: the game runs in its own process, as in the APK.
- Android: touch buttons work while another finger rests elsewhere on the screen.
- Android: the game's reset and restoring a save reopen the game instead of leaving you on the launcher.
- Android: the in-app help, `tools/player-kit/android/README.txt` and the PC builder (`build-apk.py`, `android_setup.py`, the Windows setup's picker) take .gcz, .rvz and .wia images as well; the README starts with the APK, and names the *Save troubleshooting log* button rightly.
- Android: *Save troubleshooting log* saves one file with everything a report needs: the phone (model, chip, Android version, Vulkan version, memory, free space), the copied game image (its size and what it holds, read from its first bytes), the app's own events, the build's log, the game's log and the one before it, and the app's recent logcat (the system's, SDL's and the GPU driver's messages). It works before anything is built, too.
- Android: an exception that closes the app (the launcher or the game) is written to the app's events first, with its stack, as are a failed build or copy and the game's screen opening and closing; an Android re-creation of the game's screen, which SDL answers by closing the app, is named there too.
- Android: the game's screen is no longer re-created (and so closed by SDL) when the font size or weight, language, layout direction, colour mode, touch screen or mobile network changes while it runs.
- Android: a build or copy that ends after Android has closed the app's screen no longer crashes the app with its message.
- A game that stands still says where: the watchdog's line after 10 s (and 60 s) without a new frame names the last file the game opened on the disc and what the main loop was doing, and at the next retrace the log lists what each of the game's threads waits on and the drive's state. The log names each movie the game opens, a stage of the start-up (the opening movie follows the logos), and the main loop's stop after 5 s says where it stopped (drawing, presenting).

## [0.8.1] - 2026-12-18

- Add **Start** to Android touch controls for the title screen and race pause menu.

- Fix the game standing still on the Nintendo logo: the console's audio initialisation (during the logo) times one step of the audio interface's sample counter and tries again until it is right, and its wait woke only at the next of the game's other deadlines, so it came out right by chance. On a busy PC that took half a minute (31 s measured with every core busy; none now), and on a phone, whose wake-ups are coarser, it could last indefinitely (issue #7). While the game reads the counter, its next step is now a deadline the wait wakes at.

## [0.8.0] - 2026-12-17

- Tests no longer fail only because other builds are loading the computer: the guest clock's four-reader test waits with atomic wait/notify instead of spinning with yields (10 to 80 s under load, past its 30 s limit; now about 1 s); the thread model's safe-point checks loop until the alarm's thread has run (up to 30 s) instead of a fixed 100 ms; the periodic-backlog check bounds the next firing by times read before and after it instead of one read late; the thread tests' limit is 300 s (0.3 s idle, 107 s measured with every core busy).
- Groundwork for the European release (GM4P01): every address the lifter, `qilin-dsp` and the runtime used is now a named place in a per-build description (`recomp/src/builds.cpp`), chosen by `main.dol`'s hash; the USA disc's is exactly the old values (its lift is byte-identical), and the European one's is derived from the decomp's symbols and marked unchecked, verified against its own code (start-up registers, `__start`'s calls, every function, every datum's use) before it is lifted or run.
- The console's region comes from the build: a European disc gets a PAL console (50 Hz, or 60 Hz with the new `[console] pal60` setting, which the game saves when it asks), and its five languages (`language = english`, `german`, `french`, `spanish` or `italian`; the menu lists the disc's own). A language the disc hasn't reads as English.
- One memory-card save for every region: a release opens another region's save of the game when it has none of its own.
- The European release (`GM4P01`, revision 0) is taken, **unchecked**: `qilin identify` accepts it when its `main.dol` is the one the decompilation describes (by its SHA-1), says that it is unchecked and prints its SHA-256 to report (`"checked": false`); another European `main.dol`, or any other region or revision, is refused with its SHA-256 and SHA-1. The downloads lift either release with its own plan (`qilin lift --plans kit/plans`), on the PC, the Mac, Linux and Android (on the PC and on the phone), `tools/build-mkdd.ps1` and `mkdd.sh` take the European disc and clear an old build folder's cached USA plan, RecompLauncher's manifest takes `GM4P01`, and the README's "Your disc" has the European row, the shared saves and the European release's 50/60 Hz switch and five languages.
- GCZ, WIA and RVZ disc images are read directly, by the game, the launcher and `qilin-disc`: no converting to ISO first. WIA (LZMA, LZMA2, purge or uncompressed) and RVZ (Zstandard, LZMA or LZMA2) are read; only a `.wia` compressed with bzip2 is refused, with how to convert it to RVZ in Dolphin. Every byte read was checked against the ISO for each format, and the game was built and run from an `.rvz`. `qilin identify` names a GCZ, WIA or RVZ image's game, disc ID and revision as it does an ISO's. The decompressors come from libchdr (BSD-3-Clause); their licences are in the download's `LICENSES/libchdr`.
- The launcher says plainly which discs work and what they need: an unsupported disc image or file is named with its game, disc ID, region, revision and format before anything is unpacked or built, a wrong file type says which types this download reads, and the identify answer for an unchanged file is kept, so a restart doesn't check the disc again.
- The README has a "Your disc" section near the top: the exact release, disc ID and revision, the file types and what each needs, how to dump your own disc, and how a dump is checked.
- Android: after each rotation, resize or return to the app the swapchain is no longer rebuilt three more times (each with a wait for the GPU, a visible hitch): with the identity pre-transform Android calls every frame suboptimal, which is what is wanted.
- Keep pictures the game copied from the screen (EFB copies) however long they go unused, as long as their memory is unchanged: they were dropped after ten seconds, and couldn't be made again from memory.
- Matrix indices the game writes to the transform unit's registers (XF 0x1018 and 0x1019) now count as the command processor's do, so the vertices that use them are placed with the right matrix.
- Fix textures with a level-of-detail bias being drawn at twice it (blurrier or sharper than they should be): the game's bias was given both by the sampler and by the shader.
- Android: the picture is no longer squeezed when the phone's screen reports its size the portrait way round.
- A memory-card folder that can't be listed (its permissions changed, a network share's hiccup) no longer makes every save disappear, and one unreadable file no longer hides the saves after it.
- Linux: a relative `XDG_DATA_HOME` is ignored, as the launcher already did, so the saves no longer end up under whatever folder the game was started from.
- Linux and macOS: a save interrupted by a signal while being written to disk is tried again rather than reported as failed.
- The game no longer crashes at start when the PC's clock can't be read as a local time.
- The Windows build script works when the folder holding the game has `[ ]` in its name, and no longer lifts the whole game again on every update there.
- `./mkdd.sh` says when the compiler is too old (GCC 12 on Debian 12 or Raspberry Pi OS Bookworm, say) before CMake keeps it in `build-game`, where installing a newer one didn't help.
- The settings menu: the AMD FSR 3 modes follow the render resolution chosen in the same visit, instead of staying greyed out until the menu is opened again.
- The settings menu: *Restore and restart* works when the settings file couldn't be read at start, and says why when the settings can't be saved.
- A save restore that can't finish (the save held by another program) now says how to start the game: close that program, or delete the named restore request.
- `render_resolution`'s error message mentions `auto`; the README gives the macOS version needed (14.5), quotes the by-hand build's path, and says where the settings and saves are on every platform.
- The log says when a disc read worked on a retry, not only that it failed.
- The launcher: a build that fails because the drive filled up says so, naming the drive and its free space (it said only "failed (exit code 1)", with "No space left on device" in build.log), and its text wraps only between words (a file type such as `.wbfs` was split as "(." and "wbfs").
- Windows: the data folder's `.lock` file is no longer left behind after the game closes. It is deleted when it is let go, by the game or by Windows however the game ends, as in Billy Hatcher; a player took the one left there for a sign the game hadn't closed properly.
- Android: every release now has an APK (`-android.apk`) that builds the game on the phone from your own disc image, with no PC needed. It's signed with the same key every release, so updates install over it; the earlier on-device preview APK must be uninstalled first. The runtime is now linked without OpenGL ES (it draws with Vulkan), which the phone's build was missing and couldn't finish without. CI builds the APK and runs its on-device toolchain in an Android emulator before each release.

## [0.7.9] - 2026-12-16

- Let the Controls page's *Add* take a controller's buttons for a player whose controller is chosen by name: the open menu kept those presses from the binding as well as the game, so only a stick or a trigger could be set. Keys, and players on Automatic, were unaffected.
- Read a Switch Pro controller's and Joy-Cons' face buttons by their letters, so the button marked A plays the GameCube's A (and B, X, Y theirs) rather than the one at an Xbox pad's A (Qilin1066/RhythmHeavenFever--QilinRecomp#7). Xbox, PlayStation and GameCube-style pads are unchanged. Face-button bindings saved before with a Switch pad, whether set on the Controls page or by hand in the ini, now land on other buttons: set them again on the Controls page, or go back to the defaults there.
- The settings menu now takes controller and keyboard input every time it is opened, not only the first time.
- Keep a player's chosen controller when it comes back on another USB port or over Bluetooth, and say a controller that can't be opened once rather than every second (forgotten once it is unplugged).
- Try a chosen sound device that refuses to open less and less often (up to every 32 seconds) instead of every second, which could hold up a frame.
- Fix the disc check failing on Windows when the disc's path has characters outside the system's code page. A disc path that can't be reached no longer says "no such file or folder", and a remembered disc that has moved is explained clearly.
- Copy the memory cards (`card-a/`, `card-b/`) with `--save` instead of a Wii-style `nand/` folder, and say why when a memory-card or settings save fails.
- Fix `./mkdd.sh` running one compile per core on macOS with no memory limit, and printing script code after its `--help` text.
- Point the README to the releases that have Android downloads (#1).
- The build's version and platform are now the first line of every log and crash report.

## [0.7.8] - 2026-12-15

- Keep DVD transfer counts in sync with file opens and reads.
- Include the verified runtime and Windows launcher build fixes.

## [0.7.3] - 2026-12-14

- Fix Windows launchers reporting a complete player kit as incomplete
- Fix a compiler error in the desktop launcher build
- Keep guest clock readings consistent across pauses
- Keep Nintendo save restores verifiable and retryable
- Handle long Windows launcher input and tool paths
- Fix Windows launcher reopening player kit files
- Publish display state only after a successful present
- Recover playback across audio device and queue changes
- Keep Nintendo save restores from replaying after a committed replacement
- Keep the active Android game intact until its replacement is ready
- Recover Android on-device builds and serialize game imports
- Preserve offscreen frame dump runs and validate capture output
- Record diagnostics only for successfully presented frames
- Preserve pending F9 reports on exit and track accepted presents
- Finish F9 reports with the readable frames collected
- Keep settings navigation in focus and consume picture preview presses
- Route Escape to active settings widgets and reset menu state between visits
- Track settings shortcuts in event order and honor binding deadlines
- Keep settings menus usable after resizing, reopening and controller changes
- Fix Vulkan settings menu initialization and format recovery
- Select a compute-capable Vulkan queue from complete device lists
- Use FSR only for supported viewport upscaling
- Synchronize frame readback and skip targets without rendered pixels
- Cancel queued texture dumps when their destination changes
- Make texture pack scans resilient and select duplicates consistently

## [0.7.2] - 2026-12-14

### Fixed

- Fixed Windows launchers reporting a complete player kit as incomplete when opening the icon object or another file with an extended-length path.

## [0.7.1] - 2026-12-13

### Added

- **AMD FSR 3** (FidelityFX Super Resolution 3.1.6, from AMD's FidelityFX SDK v2.4.0, MIT): temporal anti-aliasing and upscaling of the 3D scene, before the effects that copy the EFB and the HUD, which are drawn whole after it (`fsr3 = native | quality | balanced | performance`, and the settings menu's AMD FSR 3 list; off by default), and frame generation (`fsr3_frame_generation = on`: a frame made between each two, for a display of 120 Hz). The scene is drawn with AMD's sub-pixel jitter, and smaller in the upscaling modes (1.5, 1.7 or 2 times). A mode is offered only where the scene it is given has twice the console's resolution or more: render resolution 2x for native, 3x for quality, 4x for balanced and performance; below that the menu greys it and says how far to raise the render resolution, and MSAA is used as before. FSR 3 takes MSAA's place and works at the game's own frame rate (with pictures between frames, MSAA is used). The projection comes from GX's projection registers; the motion vectors from the position matrices, which hold the camera's view: each draw of the scene that writes depth is drawn again into the motion image with this frame's matrices and last frame's, paired as for the pictures between frames, so the karts, their drivers and the camera's turns move alike (`mkdd/src/fsr3/`, docs/graphics.md, "FSR 3"). The shaders are AMD's HLSL compiled once with DXC by `tools/fsr3_sdk.py` (pinned files and SHA-256s; the `.inc` files are committed).

### Changed

- **The lifter's speed-ups from Billy Hatcher QilinRecomp** (its 0.4.0 lifter, through Punch-Out!! QilinRecomp's port onto this lifter): loads and stores through `r1`, `r2` and `r13` (the stack and the small-data areas) skip the address checks they can't need (`read32_stack` and the rest, `cpu.hpp`); the GQRs live in locals and a `psq_l`/`psq_st` of whole integers (the movie decoder's `u8` pixels, GQR6) is done inline instead of by `psq_store_quantized_s`; `fctiwz` and the single-precision arithmetic round inline (`to_int`, `single_to_f`); a double stored to the stack and read back in the same block is kept in a local; and `fmr` to itself is dropped. (Billy's cache of replaced functions' lookups is left out: here it was tried before and measured as noise, `docs/recompiler-core.md`.) Every result is the same: `qilin_game_difftest` over the game's own functions (120 trials: 866,165 runs compared in 10,501 functions, 0 differ), `qilin_seqtest` on another 5,000 programs (another seed) and the unit tests (new ones for the GQR locals, the stack accessors and the integer conversions) agree with the reference. Measured side by side in the attract mode (headless, the development PC under load): the title, whose cost is the movie decoder, went from 16.7 ms of work a retrace (all of it) to 5-9 ms; the processes' CPU time over the same stretch of the title fell by 49-57% (35 s to 15-17.5 s in 35 s), and 27% over 40-120 s with the demo race. `mkdd.exe` is 26% smaller (54.2 MB to 39.9 MB).
- **A retrace while the main thread waits for a frame is shown at once** (as Punch-Out!! Wii QilinRecomp's, `next_frame_us`'s stop test and `wake_frame_waiter`): VI's retrace wakes the main thread, which showed that picture only when a frame came or its wait ran out (up to 4 ms). From the retrace to the picture being taken, offscreen in the attract mode: a median of 0.10 ms before and 0.005 ms now, 99th percentile 0.4-3.4 ms before and about 0.01 ms now, and 1-57 retraces in 600 over 1 ms before against 0-3.

### Fixed

- **The Android setup's Build jobs setting (`build-apk.py --jobs`) now limits the native compiles too** (as Billy Hatcher QilinRecomp's): the Android Gradle plugin runs ninja with no `-j`, so the limit reached only Gradle's own workers and a low-memory PC still compiled the lifted code on every core. `app/build.gradle` now puts the compiles in a CMake job pool of that size when `-PqilinJobs` is given, `build-apk.py` passes it, and CI's check APK uses 2.

## [0.7.0] - 2026-12-10

### Added

- HUD placement: Custom moves the HUD in from the screen's edges in a race, its parts at the sides by a horizontal inset and those also at the top or bottom by a vertical one (0-25% of the picture each; `hud_placement`, `hud_inset_x`, `hud_inset_y` in `[display]`), as Simpsons Road Rage QilinRecomp has it. At 4:3 and on wider pictures; the middle, menus and movies stay as the game lays them out.
- Multisample anti-aliasing (MSAA), as Billy Hatcher QilinRecomp has it: `[display] msaa = off, 2, 4 or 8` (the desktop preset 4x; original and low-end off) and "Anti-aliasing (MSAA)" on the Display page, applied between two frames as it changes and kept to what the GPU has. Polygons' edges are smoothed, and cut-outs' too (the alpha test made for each sample, `gx.frag`'s COVERAGE modules, chosen only with `msaa` above off). The draws go into multisampled twins of the EFB; a pass that an EFB copy, a pixel-format conversion or `MKDD_PROBE` reads after resolves into the EFB at its end (colour averaged, depth from sample 0), so every copy, the 2×2 depth copies the CPU reads (`ZCaptureNode`) and the blur, ghost, shimmer and shadow effects read the EFB as without. Multisampled draws interpolate the colours and texture coordinates at the centroid, so no wrong-coloured pixels appear along a mesh's texture seams (seen on Sherbet Land without it). Off, the default, draws exactly as before. `mkdd_render_test` checks a diagonal edge (exact at 1x, mixed at 4x), an alpha-tested edge, a texture copy of the samples, a texture seam and the picture carried over a change both ways.
- A texture LOD bias (`texture_lod_bias`, -2 to 2 in quarters, and a slider on the Display page) added to each mipmapped texture's own, as Billy Hatcher QilinRecomp's: below 0 sharper in the distance. 0, the default, leaves the pictures as they were.
- Sound latency setting (`[sound] latency`, 10-200 ms, and a slider in the menu; 40 ms the default, as before), as Billy Hatcher QilinRecomp has it.
- Controllers: a `gamecontrollerdb.txt` next to the program gives SDL layouts for pads it doesn't know (`SDL_GAMECONTROLLERCONFIG_FILE` still wins).
- `MKDD_PROFILE` on Windows: a sampling profiler (1 kHz of each thread's CPU time, `MKDD_PROFILE_WALL=1` for waits too), named from the PDB that `-DQILIN_PROFILE_SYMBOLS=ON` gives by `tools/analysis/profile_report.py`.
- The log starts with the game and its version, and a fatal error's or crash's report names the build. The system is told the game's name (not "SDL Application").

### Changed

- Launcher 16 (`tools/player-kit/launcher/`): the same launcher folder as every sister project, the union of their copies (Toy Commander's several games per download, Wii Play's Dolphin disc images, Road Rage's image extraction, shader preparation, disc library scan and crash report, Metropolis Street Racer's bounded file reads and safer program swaps, and the shared JSON, version and command parser tests). Each game-specific feature is a `game.txt` key, off by default, so nothing changes for this game's players beyond the shared fixes; ADOPTING.md lists the keys.

### Fixed

- **A sound error no longer ends the game** (as Punch-Out!! QilinRecomp's host): SDL failing on a running stream (the callback queuing samples, a change of rate, speed or volume) stopped the game with a fatal error. The device now counts as lost, the sound goes nowhere meanwhile, and `keep_playing` opens a device again on its next look, within half a second.
- **The settings' sound device, connected but refusing to open, gives the system's default at once** (as Billy Hatcher QilinRecomp's), instead of silence until the next retry.
- **A signalling NaN keeps its bits when a single becomes a double** (from Billy Hatcher QilinRecomp): `to_d` tests the bits for a NaN instead of comparing the float with itself, which can quiet it.
- **iPadOS and iOS: a Vulkan failure before the game's own fatal path is set is shown** (from Punch-Out!! QilinRecomp), not left to an app's stderr, which nobody sees.
- At a render resolution above 1x the frame buffer copy's deflicker filter keeps to the line itself instead of blurring across several rows of the sharper picture (as Wii Sports QilinRecomp does); effect copies with other weights and texture copies keep theirs.
- Function discovery: a pointer to a function built from a register set before a loop (CodeWarrior hoists the `lis` out of the loop that uses it) is followed, as in Wii Sports QilinRecomp. Double Dash's own disc finds the same functions as before.
- Data folder: `QILIN_SAVE_DIR`, the launcher's name for it, is honoured where `MKDD_SAVE_DIR` isn't set, so a launcher download's saves and settings are kept in the folder the launcher uses.
- SDK behaviour checked against the game's own code: a periodic alarm started at the current time fires then, and one held back fires once and goes on from then; alarms due together fire in their times' order; with the scheduler off, a thread that sleeps or suspends itself runs on; the next DVD read starts after the finished read's callback; `VIGetNextFrameBuffer` answers the buffer flushed, not the one set; `CARDProbeEx` answers BUSY only as a mount starts; the pixel engine's token and draw-done interrupts are one per acknowledgement. With `MKDD_DSP_THREAD=1` the game's side never sees the DSP worker idle as it starts a run.
- Memory card: a renamed file takes its save history with it, and the rename waits a moment for a file another program holds; a full host disk is a full card, not an I/O error.
- GX and renderer: vertex colours in formats 6 and 7 are four bytes for the decoder as for the recorder; a fractional maximum LOD keeps the mip level above it; an EFB copy is checked against all the memory under it; a copy's partial clear stays inside the EFB and sets its own topology; the EFB's depth can be cleared whole; a CPU copy with no pixel copies nothing; a draw whose viewport the device can't take is skipped; a frame with more than 4096 textures takes another pool of descriptor sets instead of stopping the game; demote to helper invocation is enabled where the device has it; frC's 25-bit rounding leaves a NaN or an infinity as it is.
- Textures: the cache is bounded in count and size, not only in time (a palette changed every frame no longer fills memory). Texture packs: a picture too large is refused by its PNG header before it is decoded, and a replacement larger than the GPU's textures is halved to fit.
- Renderer: saved pipelines are only used on the device and driver that made them; pipelines that can't be saved (a read-only or full data folder) are said once and not retried.
- Display: a window whose images stop coming costs the wait once, not each picture; presents are fenced where the driver can; the swapchain keeps within the surface's limits; a surface lost while the swapchain is rebuilt is made again; a window with no height isn't drawn into and the picture is never placed at zero size; two monitors of one model can each be chosen; on a display without 8-bit UNORM the window's format is never an sRGB-encoding one.
- Sound: a volume change or the background mute fades over 10 ms instead of clicking; the queue follows the device's period after SDL moves the stream to a new default.
- Saves: the rename that swaps in a new file reaches the disk too, and on macOS and iOS saves are synced to the drive itself (`F_FULLFSYNC`); a replacement held for a moment by another program (a virus scanner, the indexer, a sync client) is tried again for up to a second, for saves, settings and cache files.
- Save history: a read-only save is kept, not refused; an old copy that can't be removed, or one cut short under the next backup's name, doesn't refuse the save; copies cut short are removed at the start; a copy made with the clock set back isn't pruned at once; a restore request is on the disk before the game restarts.
- Reset: the old run's log is kept (it was emptied), files the game opened aren't kept open across it on Linux and macOS, and the save restore waits once.
- Menu and settings: keys are shown as the keyboard's layout labels them; the comma and the keypad's comma can be bound; a controller plugged in while the menu is closed works the menu; the menu follows the display's scale when the window moves and the window's pixel format; Close and Quit get a line of their own in a narrow window.
- Controllers: identical controllers keep their places when plugged in again.
- The log stops taking lines at 64 MiB, but for a crash or fatal error. `MKDD_AUDIO_DUMP` takes any file name and says when a dump can't go on. A capture that fails to be written isn't left half made, and a second one within the same second doesn't replace the first. On iOS a fatal error points to the log only where there is one.
- Tests and CI: the crash handler's report is tested; the native SDK memory paths are checked against step-by-step models of the routines; the lifter's difftest runs four times the encodings and the sequence test 1000 more programs, mostly floating-point and `psq_l`/`psq_st`; `render_test` passes multisampled; new `mkdd_vi_test` and periodic-alarm tests; temporary files are named for the run; the GCC and Clang `-Werror` builds pass.
- Recompiler (from Wii Sports QilinRecomp): two switches sharing one loop are proven, and a switch's bound check is looked for further back (38 instructions).

### Performance

- **Performance**: GX RGB565 and RGB5A3 texture decoding uses vector rows for full tiles on x86-64.
- **Performance**: GX CMPR decompression blends packed colours and writes pixel rows in blocks.
- **Performance**: skip GX texture-cache sweeps until an idle entry can expire.
- **Performance**: GX C4 and C8 textures expand the palette once before decoding large mip levels.
- **Performance**: full GX RGBA8 texture tiles interleave their colour planes in vector rows on x86-64 and AArch64.
- **Performance**: on Windows the game runs at above-normal priority (as Grabbed by the Ghoulies QilinRecomp's), so another program's busy threads (a build) don't take the cores the game's threads, the GPU thread and the drawing wait for. `MKDD_PRIORITY=normal` leaves it normal.
- **Performance**: verified SDK routines now use native host memory operations in cached guest RAM (`memcpy`, `__fill_mem`). Transfers that need the original interrupt or hardware behaviour use the lifted routines.
- **Performance**: paired singles in vector registers (from Billy Hatcher QilinRecomp). A single-mode function with paired-single work keeps each FPR as one vector (`ps::V`: SSE2/SSE4.1/FMA, NEON or plain pairs), bit for bit the scalar helpers' results, `psq_l`/`psq_st` of the integer types included; `qilin lift --no-ps-vectors` lifts as before.
- **Performance**: a fused vertex decoder's steps are forced inline (a four-view frame's recording 4.50 to 4.17 ms; one view 1.78 to 1.64), pictures identical byte for byte.
- **Performance**: while every guest thread waits, only the retrace and alarms are waited for to the microsecond, so audio DMA and other completions no longer spin a core (up to 6% of a core while the game idles).
- **Performance**: input is read with one look at the keyboard a pass and controllers found without copies.

## [0.6.2] - 2026-12-08

### Fixed

- Keep compiler cache entries separate when source paths, compiler arguments, or environment overrides differ.
- Preserve complete launcher records during concurrent writes. Keep both streams when child output and errors share a log.
- Validate update names and sizes, honor cancellation before unpacking, and preserve files when a new launcher name is already in use.

## [0.6.1] - 2026-12-07

- Android setup now guides users from choosing a game to creating the app and installing it on their phone. Tools install automatically, choices are remembered, and build settings/logs stay behind Options & build details. New images and kit versions receive separate managed build folders.
- Personal Android apps use a non-debuggable build with the existing local signing key, and are saved as **DoubleDash-Android.apk**. The Windows download and setup program clearly identify the PC-to-phone workflow. The phone launcher puts choosing a game and Play first, with control instructions available in Help.

## [0.6.0] - 2026-12-07

- Android setup: one Windows download with **Build Android APK.exe** and the matching desktop tools. **Install dependencies** downloads and verifies Python, Java 17 and the Android build tools into the user account, with explicit SDK licence review. The window chooses the disc and build folder, shows progress/logs, resumes failed builds, reveals the APK and can install it on one USB-connected phone. Manual builds remain available.

- Android touch layout priorities: a staggered cluster anchored to the bottom-right safe area, with larger Drift, Item upper-left, Swap lower-left and B above. Item, Swap and B share one size and sit equally far from Drift, with even spacing between adjacent secondary controls. Labels scale with their buttons.

## [0.5.3] - 2026-12-07

- Android touch layout: moved Z below Item, to the lower-left of B, grouping Item, Drift and Z around B.

## [0.5.2] - 2026-12-07

- Simplified Android touch driving: one Item button replaces X/Y. Removed the on-screen Start button and automatic-acceleration label. Driving accelerates automatically; B remains the brake/accelerator override, and Settings provides touch access to the paused F1 menu.

## [0.5.1] - 2026-12-07

- Android: launcher-toggleable touch driving with auto-acceleration. A multi-touch stick, B, one Drift button, X/Y/Z and Start drive player 1; there is no A button while driving, and Confirm appears in the game's menus; the Settings button opens/closes F1 and remains available with driving controls disabled. The F1 menu accepts touch. With auto-acceleration, holding B releases A and releasing B presses A, including during the start countdown; the player chooses the boost timing. Auto A is suppressed in menus, pauses, replays, demos, finished races and the background. Input is released when opening settings or leaving the app.

## [0.5.0] - 2026-12-07

- Experimental Android ARM64 player kit, requested by JimmyMota in #1. Includes the native runtime, disc import, controller-based play, background pause/resume, log export and a desktop script to build a personal APK from the player's own disc. Android 13+ and a Vulkan 1.3 GPU driver are required. Release CI cross-compiles the runtime and assembles a check APK with synthetic tables; no game code or playable APK is published.
- POSIX guest-memory commits use the system's page size, including Android devices with 16 KB pages.

## [0.4.1] - 2026-12-07

- The saver stays alive until shader compiler workers finish, so its final snapshot includes their results.

- Pipeline cache persistence uses Road Rage's checked, synced, unique temporary replacement. Failed writes remain pending for retry without losing concurrent pipeline additions. Shader-key batches are replaced whole so a short write cannot corrupt their journal.

### Changed

- Updated the project code and documentation notices to all rights reserved.

## [0.4.0] - 2026-12-04

### Added

- **Texture packs**, from Billy Hatcher QilinRecomp: `texture_dump = true` saves each texture the game draws once to `textures/dump` in the data folder as `<hash>_<format>_<width>x<height>.png` (palette formats: `_<palette hash>` added, so palette swaps are textures of their own); PNG files so named in `textures/load` (or folders in it) are drawn in those textures' place, at any size, with mip levels made for them (`texture_load`, on by default). Both, and **Reload texture pack** (the folder read again while the game runs; only the textures whose files were added, edited or removed made again), on the menu's Display page. Files are read, decoded and written on a thread of their own, so no frame waits for the disk; a texture is hashed only when it is loaded and only while there is a pack or a dump; a texture rewritten every frame is dumped a few times only; a file that can't be read is named in the log and the game's own texture drawn. On the iPad the folders are in the app's Documents (the Files app). `mkdd_pack_test` checks names, PNG files, dumps, replacements and reloads without a GPU. See the README.

### Changed

- **The players' launcher is launcher 6** (copied from Toy Commander's): Play on iPad builds an app that asks for entitlements again without them when a free team can't sign them, and says what that may cost; this game's iPad app asks for none, so nothing changes for it.

### Fixed

- Widescreen HUD: the end-of-race menu's stars stood far out from its text, at the screen's edges. Each star is drawn at the outer end of its trail, thin lines from the middle of the screen; the star went to the edge on its own, the trail with the menu. A thin line from a view's middle out to a part at a side, inside that part's height, now takes the part with it (`mkdd/src/hud.cpp`; `mkdd_enhance_test` checks it with the draws of a frame captured at that menu). The countdown, which overlaps the map but crosses the middle, still leaves the map at its edge.

## [0.3.0] - 2026-12-03

### Added

- **iPad and iPhone (iOS 16 or newer) through the Mac download**, as Toy Commander's and Billy Hatcher QilinRecomp's: the Mac app carries the runtime built for iPadOS (the iOS kit, `Contents/Resources/ios-kit`: `tools/player-kit/package-ios-kit.sh`, `ios.cmake`, the Xcode project in `tools/player-kit/ios/`), and its launcher's **Play on iPad** builds the game from it with Xcode, signs it with the player's own Apple ID (a free one included: then Reinstall on iPad every 7 days) and installs it with a copy of the disc image. The runtime on iPadOS (`QILIN_IOS`; `docs/runtime.md`, "iPadOS and iOS"): SDL3 for UIKit with the main loop on a 16 MB stack of its own, MoltenVK linked in statically (volk in its own namespace, the surface from a Metal layer), the one disc image found in the app's Documents (none or several: a message and Check again), the data folder and `mkdd.log` there (the Files app shows them), fatal errors shown in a message (`rt::on_fatal`), the game parked and its sound paused while the app is in the background (`Display::in_background`, `request_background_pause`), the menu inside the safe area without the window and refresh-rate settings, and the game's reset closing the app. CI's `ios-kit` job (`player-kit-macos.yml`) builds the kit for a device and for the Simulator, links an app from each (`check-ios-kit.sh`) and runs a self test in an iPad Simulator (the no-disc message, the guest's 4 GB of address space, a window and 60 frames through MoltenVK).
- One copy of the game to a data folder, from Billy Hatcher QilinRecomp: a second one started on the same folder says the game is already running and closes, rather than both overwriting the saves, settings and log (`mkdd.lock` in the folder; the game's reset waits for it). Test runs side by side each take their own folder with `MKDD_SAVE_DIR`.
- `qilin_seqtest`, from Billy Hatcher QilinRecomp: 1,500 generated programs (forward branches, conditional returns, a CTR loop with its safe points, calls and tail calls into a callee) lifted as the game's functions are (call summaries, write-backs cut down to what a callee may touch, single mode with the double version taking over) and each run 32 times from random states against the reference interpreter. `qilin_difftest` lifts one instruction at a time and can't see what the lifter does across instructions; this needs no game data either. Built for AVX2 with Clang it fails with the calling convention the fix above replaced (lost stores, then a crash, at -O2 and -O3) and passes with the new one.

### Changed

- **The game no longer asks "display in progressive scan mode?" at every start.** While `progressive` is saved on (and `component_cable` is on, both the defaults) the game goes into progressive scan as if the question had been answered yes, and on to the opening movie. Holding B at start-up still brings the question up, which is the way to say no. `LogoApp::calc` (`801CFB24`) is the plan's `wrap` (`mkdd/src/vi.cpp`; `docs/enhancements.md`, "The progressive-scan prompt"); the game's code is lifted with a changed plan, so the launcher builds the game again after this update. Finishes work an earlier session left uncommitted.
- `qilin`: a function refused for an invalid instruction word, and `qilin cfg`'s suspects, name the word (`an invalid word (0012ABCD)`), as Billy Hatcher QilinRecomp's do.
- `.gitattributes`: text files are normalised, `.sh` files are checked out with LF and `.bat` files with CRLF on every machine (the shell scripts were unusable from a Windows checkout under WSL), and the launcher's icon is marked binary. `.gitignore` no longer begins with a byte-order mark.
- CI: a job that builds the lifter's tests for AVX2 with Clang at -O2 and -O3, as the downloads build the game (`lifted-avx2`, from Billy Hatcher QilinRecomp: the test of the `preserve_all` fix above); a time limit on every job, in the three download workflows too; a newer push to a branch cancels the run before it (never a version tag's); the check that nothing `.gitignore` names is tracked; compiler messages as annotations on the commit; `permissions: contents: read`; `macos-15` named rather than `macos-latest`. The download workflows retry their downloads, and a version tag that isn't `CMakeLists.txt`'s version stops the build (as APB QilinRecomp's).
- The floating-point estimate tables in `cpu.hpp` and the test vectors beside them name their source and its licence (Dolphin's `FloatUtils.cpp`, `FloatUtilsTest.cpp` and `TestValues.h`, GPL-2.0-or-later), in the code and in `docs/prior-art.md`, which said none of Dolphin's code was used; as Billy Hatcher QilinRecomp's provenance notes.

### Fixed

- Widescreen HUD: a small scissor box (under 45% of its viewport either way) is taken as a J2D pane's clip, not as a view of its own. A draw filling such a box (the item roulette's icon in its slot) was left stretched as if it were a full-width fade, and at 21:9 showed beside its squeezed window; it is now measured against the view it lies in, placed with the parts on its line, and its clip is squeezed with it (`mkdd/src/hud.cpp`; `mkdd_enhance_test` checks it). Finishes work an earlier session left uncommitted.
- **Game code compiled for the player's own x86-64 processor with AVX (the launcher's `-march=native` on Windows and Linux, and `mkdd.sh` with Clang) could lose writes or crash**: Clang (17 to 23 at least) ends a `preserve_all` function built with AVX with a `vzeroupper`, which zeroes the upper halves of the ymm registers its caller kept across the call, and the lifted code's rare floating-point helpers used that convention (`QILIN_RARE`, `runtime/include/qilin/rt/cpu.hpp`). With AVX they now use the usual convention, under a mangled name of their own. From Billy Hatcher QilinRecomp, whose sequence test found it; whether this game's own code met it isn't known. macOS (Apple's Clang) and builds without AVX were not affected.
- `OSCancelThread` of a thread that had already ended unlinked it from the OS's list of active threads a second time, through the neighbours it had when it ended: once those had changed, live threads were cut out of the list at `0x800000DC`, and the thread's join queue was woken again. It now does nothing for such a thread, as the SDK's does (from Billy Hatcher QilinRecomp; `mkdd_threads_test` checks it).
- A primitive with nothing to draw (a triangle list of two vertices, a strip or fan of fewer than three) straight after a change of state let the next primitive join the draw before the change, so the rest of a model could be drawn with the old matrices, textures or blending. Such a primitive now ends the join (from Billy Hatcher QilinRecomp; `mkdd_render_test` checks it).
- Pictures between frames: a position matrix's tag was read after its place in the ring between the game's thread and the GPU thread had been handed back, so with the ring full the game's next load could overwrite it mid-read (a torn view matrix or another load's tag, and a draw blended towards the wrong matrix). The tag is copied out first (from Billy Hatcher QilinRecomp).
- Pictures between frames: a camera's step is weighed against its step in the pair of frames just before only. After frames that weren't paired (no pictures between for them), an older step was still used, and a jump of under six times it passed as a move where it is a cut, so one blended picture could sweep across a change of scene (from Billy Hatcher QilinRecomp; `mkdd_interp_test` checks it). The probe's histogram also no longer converts an infinite ratio to an integer.
- The picture shown last is kept alive while the settings menu or an F9 capture draws it again: an image replaced at a new size (render resolution, widescreen) just before the game paused could be handed out again as a spare or destroyed while the display still showed it (`Renderer::set_shown`). The pictures between frames' slots also give back the images they replaced, which were kept until exit; and integer scaling no longer divides by zero for a picture shape under half a pixel across. From Billy Hatcher QilinRecomp.
- Single mode: `fres` of a double held in the Cpu (the NaN `fctiwz` leaves, say) kept only the 23 fraction bits a single holds of a NaN's payload, where the instruction gives the operand made quiet with its whole fraction in both halves. The estimate now goes to floats where a float holds it; otherwise the double version takes over after the `fres` (from Billy Hatcher QilinRecomp, with its tests of NaN payloads through every single-mode operation).
- `pipelines.keys` with a record cut short (the program stopped or the disk full while it was appended to) no longer feeds out-of-range values to the tables and to Vulkan while pipelines are built at start: a key out of range ends the reading and what came before it is kept (from Billy Hatcher QilinRecomp).
- A frame buffer that VI is given near the end of memory, or with a bad size, is no longer converted from past the end of guest memory (a crash on the main thread with nothing in the log): the game stops and says so. And an error found while decoding the game's graphics commands on the GPU thread is reported without reading the game thread's registers and stack while it runs on; the report's bytes before a bad command are read by index, not through a pointer formed before the buffer. From Billy Hatcher QilinRecomp.
- A PC with no sound output device (none connected, a stuck driver), or where SDL's sound can't start at all, no longer stops the game at start: it plays silent, says so in the log, and looks for a device again every three seconds, as it already did once the last device was unplugged while playing (as Toy Commander QilinRecomp's host; `qilin_audio_callback_test` checks it).
- Moving the window to another monitor while in full screen chooses the full-screen mode on that monitor by its id, not by asking where the window is straight after moving it (it may not be there yet, and a mode of the old monitor's takes the window back), as Billy Hatcher QilinRecomp's host does.

## [0.2.1] - 2026-11-29

### Added

- The launcher supports controller navigation. Use the D-pad or left stick to move and A/Cross to select Play, build options, or updates.

### Fixed

- **Saves, settings and the log with any Windows user name, also where the UTF-8 manifest isn't in effect** (Windows 10 before version 1903, a build without it): the data folder is read from `LOCALAPPDATA` (and `MKDD_SAVE_DIR`) through the wide environment, `_wgetenv`, so a user name in Japanese or Cyrillic on an English Windows, or with accents the code page lacks, no longer puts saves in a mangled folder or fails to write them. The log, the pipeline cache and the settings' temporary file are opened through their Unicode names (`qilin::rt::open_file`, new beside `qilin/path.hpp`'s `utf8_path` and `native_path`, Toy Commander's), and the paths the log, the settings menu, the capture banner and the save history show are UTF-8 rather than `path::string()`, which throws for such a name without the manifest. `qilin_paths_test` sets `MKDD_SAVE_DIR` to a Japanese and accented folder and writes and reads a file there; `mkdd_card_test`, `mkdd_settings_test` and `mkdd_save_history_test` now save and load in such a folder.

## [0.2.0] - 2026-11-28

### Added

- **Downloads for Windows, Linux (x86-64, and ARM64 for the Raspberry Pi 4 and 5) and macOS (one universal app for Apple silicon and Intel)**, with the players' launcher shared by the QilinRecomp projects (`tools/player-kit/launcher/`, copied unchanged from Toy Commander's, launcher 4): unpack, double-click `Play Double Dash`, choose the disc image (`.iso`, `.gcm` or `.ciso`, or drop it onto the window), and the first start builds the game from it; after that Play starts it at once. The launcher checks the image before building, remembers it, runs the three steps (`qilin-disc dol`, `qilin lift` with the library plan into 32 files, `qilin-dsp lift` for the sound processor's microcode), compiles with a cache of compiled files, builds again only what an update changed, and updates itself from GitHub Releases. Windows bundles llvm-mingw, Linux bundles zig, and the Mac uses Apple's command line tools (the launcher offers Apple's installer) with MoltenVK inside the app. Each release is to carry `MarioKartDD--QilinRecomp-X.Y.Z-windows-x64.zip`, `-linux-x86_64.tar.gz`, `-linux-arm64.tar.gz` and `-macos.dmg`, made by three workflows (`player-kit.yml`, `player-kit-linux.yml`, `player-kit-macos.yml`) on every push and attached to the release of a `vX.Y.Z` tag; CI checks each download as a player gets it (`smoke-linux.sh`, `check-macos.sh` on both kinds of Mac).
- **`qilin identify <disc image> --json [--build <title>]`**, the launcher's identify contract (`recomp/src/identify.cpp`, tested by `qilin_identify_test` on images made in the test): one JSON object saying what the image is, and exit 0 for the supported build (GM4E01 revision 0, by its `main.dol`'s SHA-256), 3 for another (another game, region or revision, a changed `main.dol`, a Wii disc), 2 for what can't be used (an RVZ, WIA or GCZ image, with how to convert it in Dolphin; an NKit image; a folder; a file that isn't a GameCube disc; a damaged image), each with a plain sentence for the player.
- `qilin`, `qilin-dsp` (and `qilin-disc`, as before) read their arguments as UTF-8 from Windows' wide command line (`recomp/src/command_line.hpp`, from Toy Commander's), so a disc image or a download folder with an accented or other non-ASCII name works. `qilin lift` and `qilin-dsp lift` also take `--out` for `-o`.

### Changed

- **The Windows download is the launcher's**: `Play Double Dash.exe` replaces `Play Double Dash.bat` and `kit/play.ps1`, and the game is built into `work/`. A new download unzipped over an old folder removes the old `.bat`, `Double Dash.exe`, `play.ps1`, `ninja.exe`, `kit.ninja` and the build's Ninja files, and keeps the disc it remembered (`work/disc-folder.txt`; game.txt's `old_files` and `old_input_file`). A remembered extracted folder is asked for again as an image.
- The player kit's archive is `kit/lib/libmkdd_kit.a` with `kit/build-flags.txt` (was `kit.ninja`), and has Linux (zig) and macOS (universal) builds besides Windows'. The game links the launcher's icon on Windows, beside its manifest.
- macOS: the Vulkan instance asks for the loader's portability enumeration only where it is offered, so the game also starts with MoltenVK's own library and no Vulkan loader (the macOS download's app), as Toy Commander's and Punch-Out's hosts do.
- CMake no longer scans for C++ modules (zig has no `clang-scan-deps`), and puts SDL's own Wayland protocol headers before the system's, so the Linux downloads build with zig on Ubuntu 22.04.

## [0.1.6] - 2026-11-27

### Fixed

- A mistake in `mkdd.ini` (a typo, a setting from another version, one controller named for two players) no longer stops the game at start. Every line that reads is kept and each that doesn't goes back to its default; the file as it was is kept as `mkdd.ini.bad`, the rest is written back, and the problems are shown at the bottom of the window for 20 s and in the log.
- A key in `mkdd.ini` that the keyboard layout doesn't name is left out of its control, with a line in the log, instead of stopping the game.
- A rejected setting no longer leaves part of itself behind: `anisotropy = 3` doesn't store 3 before being refused, and a control's list with one bad input keeps its previous inputs rather than the half read before the bad one.
- Monitor, sound-device, GPU and controller names that begin or end with a tab or other white space are quoted in `mkdd.ini`, so they read back exactly. Before, the chosen device was lost at the next start. A line break in such a name is written as a space.
- Two `.gci` files holding the same save (a downloaded copy beside the game's own) no longer both appear on the memory card, which a real card can't hold. The one under the game's own file name is used and the other is left in the folder, with a line in the log.

### Tests

- The settings parser was fuzzed (strict and keep-going modes, with a save-and-reload round trip of whatever loads) and so was the disc reader (plain and CISO images, FST, DOL and file reads), with AddressSanitizer and UndefinedBehaviorSanitizer. The half-applied setting and the white-space names above were found that way; the disc reader had no problems in about 800,000 runs.
- Added regressions for a file with five kinds of mistake (kept lines, defaults, `mkdd.ini.bad`, the clean rewrite), names ending in white space, and duplicate card files.

### Documentation

- `docs/runtime.md`'s description of `mkdd.ini` was still the Wii project's (the remote's buttons, `internal_scale`, a `settings.ini` migration that no longer exists). It now lists this game's sections and keys and what happens to mistakes.

## [0.1.5] - 2026-11-27

### Fixed

- Full screen switched with F11 or Alt+Enter is remembered for the next start. Before, it was kept only if the settings menu was opened afterwards, and pressing F3 could write back the old full-screen setting.
- Moving the game to another display from the settings menu while in full screen picks that display's own even-refresh mode, rather than reusing the previous display's.
- A save restore that can't be carried out (its backup gone, say) stops that start with the reason once, then is set aside as `restore-save.failed.txt`. Before, the game refused to start every time until the request file was deleted by hand.
- Previous saves are listed with the computer's local time rather than UTC.
- The Windows build compiles again with warnings as errors: the audio transition test filled 16-bit buffers from `int` constants (MSVC C4244).
- The settings menu's frame rate no longer lists "60" beside "60 (original)": the two were the same in this game (it only differed in LAN play, which has no adapter here). `frame_rate = 60` in an existing `mkdd.ini` still loads, as original.
- Controls' "Back to the defaults" also takes the restored inputs off the console's Reset button. A key or button bound to Reset (Return, say) no longer ends up on Start and Reset at once, resetting the game when pressed.
- The Game page's save-recovery message is its own: notes from the Controls page ("X moved here from ...") no longer appear under Save recovery, and a restore error no longer appears on the Controls page.
- `mkdd.ini`'s comment on `aspect` and `hud` no longer says the picture stays 4:3 whatever is set: the wider picture is built and the setting is used.

## [0.1.4] - 2026-11-27

### Fixed

- Partial XF position-matrix writes invalidate every overlapping interpolation tag. Equal-valued untagged writes also replace provenance; a later draw no longer inherits an earlier object's transform or HUD context. Complete tagged loads install fresh provenance afterwards.
- Perspective passes whose projection differs from their tagged camera conservatively keep their native transforms, lights and texture matrices. Screen-space perspective overlays no longer move under an inherited world-camera tag; world passes with a separate projection also use this conservative fallback.
- Texture interpolation checks texgen sources, post-transform selection and matrices, and coordinate scales as well as image bindings. Changed coordinate systems no longer borrow texture transforms from the preceding frame.
- Audio callbacks submit explicit silence while rebuffering, advancing both SDL's resampler and the surround decoder. Old rear-channel delay history no longer waits through a gap and resurfaces when fresh sound arrives.
- Short, 2 ms transitions bridge audio queue trims, underruns and restarts, reducing discontinuity clicks. Continuous stereo samples pass through unchanged after the transition; no extra sound is queued.
- Changing the AI stream's sample rate preserves the current sample counter and counts only subsequent time at the new rate, avoiding a jump in audio timing.

### Tests

- Added regressions for partial matrix writes across slot boundaries, perspective overlays beside a moving camera (including a GPU pixel check), changed texgen/post-transform/coordinate-scale settings, and live AI stream-rate changes.
- Added device-free audio transition checks at 32 and 48 kHz, including short callbacks, stereo polarity, queue trims, underruns, exact continuous samples and surround-history drainage.

## [0.1.3] - 2026-11-27

### Fixed

- Widescreen HUD grouping separates overlapping elements with different anchors, while preserving adjacent text across anchor boundaries. A countdown effect can no longer absorb the right-hand map and its icons into its group. Fully clipped sprites are excluded from grouping.
- A group of small HUD sprites spanning the whole view remains corrected for widescreen; it is no longer mistaken for a full-screen fade and left stretched.
- Audio DMA recovery after a stall of at least 100 ms reloads its source and raises the interrupt that asks JAudio for fresh sound immediately. The stale buffer is discarded, avoiding its delayed replay after the stall.

### Tests

- Added synthetic countdown/map overlap and full-width HUD-group regressions.
- Added a game-data-free test of the actual DSP/AI registers and DMA timer, covering stereo order, buffer completion, stall recovery, source reload and stopping playback. The old HUD and DMA implementations fail the new regression cases.

## [0.1.2] - 2026-11-27

### Fixed

- Recorded frames and their frame buffers retain their own aspect ratio. A queued race picture no longer borrows the shape of a newer menu or movie; captures use the recorded shape too.
- A real-copy confirmation inherits the earlier picture's shape and does not advance camera settings a second time. Interpolation skips pairs recorded at different aspect ratios.
- Texture interpolation matches material-state sequences under each paired model load, with matching counts and image/palette bindings. A second material no longer scrolls towards the first material's texture transform; ambiguous or reordered materials keep their current transform.
- HUD elements in vertically split views are grouped only within the same clipped view. Oversized elements crossing the dividing line no longer pull another player's HUD away from its anchor.
- HUD callbacks are published atomically and sampled once per frame. Repeated settings updates no longer race the recording thread or change the callback between its null check and call.

### Tests

- Added material-count/order, split-view boundary, queued aspect ratio, recycled-frame, incompatible-projection and real-copy confirmation regressions.
- Added a concurrent callback-publication test to the ThreadSanitizer job. The old callbacks reproduce a data race; the corrected code passes the same test.

## [0.1.1] - 2026-11-26

### Fixed

- Widescreen HUD placement preserves each render state's interpolation metadata. Repositioning the HUD no longer silently disables pictures between frames.
- Split-screen matrix pairing counts matching objects separately for each camera. An object appearing or disappearing in one player's view no longer disrupts the other players' interpolation.
- Returning to original frame rate, switching interpolation modes or changing anisotropic filtering clears held frames and replay descriptors after their GPU work finishes. Resuming interpolation starts with consecutive frames rather than blending towards an old race picture or using destroyed samplers.
- The current camera widening is published atomically for the renderer, removing a data race while changing aspect ratio.

### Tests

- Added GPU-free integration checks for widescreen HUD placement with interpolation, and independent visibility changes in two- and four-player frames.
- Added rendered regression checks for switching frame-rate modes, resuming interpolation and changing filtering with a replay in flight.

## [0.1.0] - 2026-11-26

The first release. The project was started from PunchOutWii--QilinRecomp v0.22.0 and converted to the GameCube and to Mario Kart: Double Dash!! (USA, `GM4E01`, revision 0). The game boots and plays in headless and offscreen runs with scripted input: the menus, a whole 50cc Mushroom Cup, time trials with ghosts, split screen, co-op, Versus and Battle, with sound and memory cards. Built and tested on Windows x64 with MSVC.

### Added

- The recompiler for the GameCube and this DOL: the Gekko build of the decoder and lifter, CodeWarrior's switch shapes of this compiler version, data inside the text sections, the GameCube's memory map. All 13,472 functions are accounted for by the library plan: 12,755 lifted, 511 replaced, 206 dropped, 0 stubs. The differential tests, the game's own functions included, find 0 differences (`docs/recompiler-core.md`).
- Faster lifted floating point: single mode across calls and with doubles left in the CPU state (3,100 functions), cheaper helpers, the FMA instruction chosen at run time, and only the registers a callee may touch synchronised around a direct call. The game's threads work about 5.4 ms a frame in a one-view race on a Ryzen 7 5800X.
- Safe points on the back edges of lifted loops, so interrupts (the sound's among them) reach long loops such as loads and the movie decoder; and a fourth kind in the plan, `wrap`, for native code around a lifted function.
- Names for the retail DOL's functions and data, ported from the disc's own linker map of its debug build (`tools/analysis/port_symbols.py`, `port_data.py`), and the library plan made from them (`tools/analysis/make_plan.py`, `data/GM4E01/plan.tsv`, `docs/code-analysis.md`).
- The runtime for the GameCube: boot as `GM4E01`, the Dolphin SDK's OS, threads, DVD with drive timing, NTSC video, the game's SRAM kept in the settings (`docs/runtime.md`). Development switches for runs without a player: `MKDD_THREADS`, `MKDD_DVD_LOG`, `MKDD_WATCH`, `MKDD_DEVICES_LOG`, and a pilot that plays the first port by the game's state and drives a kart along a path (`MKDD_PILOT_STEPS`, `MKDD_PILOT`; `docs/input.md`).
- The disc is read where it lies: `.iso`, `.gcm` and `.ciso` images and extracted folders, through the `qilin-disc` tool and its library (`docs/disc.md`). The launchers (`Play Double Dash.bat`, `mkdd.sh`) and the Windows download take an image or a folder, check it is the supported game, and take `main.dol` from it.
- GameCube controllers, memory cards in slots A and B (as `.gci` files, written safely, with a history of previous saves) and audio RAM in place of the Wii's remotes and NAND (`docs/input.md`, `docs/saves.md`).
- Four controller ports (`mkdd/src/input.hpp`): any SDL3 controller or the keyboard, with every control set per player by pressing it; controllers assigned to ports automatically or by name, remembered, with their places kept while unplugged; a dead zone for the sticks, a threshold for the triggers' click, rumble per player. `MKDD_INPUT` to `MKDD_INPUT4` script a port.
- The game's DSP microcode statically recompiled: `qilin-dsp` lifts it from the player's DOL to C++ at build time, and it runs on a model of the DSP (`docs/audio.md`). The Windows download ships `qilin-dsp` and builds that file with the rest.
- The renderer for the GameCube and this game: its memory and FIFO, primitives of one state joined into one draw, depth copies as the game makes them, Z before texturing with the alpha test, `GXSetClipMode` off as depth clamping; recording a third faster on race frames (about 4.4 ms a frame in a four-player race) (`docs/graphics.md`).
- Wider pictures (`aspect`, `hud`): any shape, Hor+, the game's cameras widened, whole extra columns of the frame at full resolution, the HUD at the screen's edges, in the middle 4:3 or stretched, with marks that follow karts kept in place. Races widen; menus and movies stay 4:3. Tested offscreen (`docs/enhancements.md`).
- Frame rates above the game's own: with `frame_rate = display` or `unlimited` the renderer draws pictures between the game's 59.94 frames, blending positions matched by the matrices' loaders, and the main loop presents them at the display's rate. The game has no time step, so it always computes 59.94 frames a second; these modes add one frame of delay. F3 shows the logic rate, the pictures shown and how many matrices paired. Tested offscreen.
- A shorter response time in every mode, about 16 to 27 ms measured offscreen: the frame ends as soon as the game has drawn it (`JFWDisplay::endRender` wrapped) and the input is read just before the retrace (`docs/runtime.md`, "Response time"; `MKDD_LATENCY` measures it).
- An analysis of the game's frame timing and picture shape from its code (`docs/enhancements.md`).
- The settings file `mkdd.ini` and the settings menu (F1 or Esc; Back + Start) for this game: `[display]`, `[sound]`, `[controls]`, `[player1]` to `[player4]` and `[console]` (the GameCube's own: sound mode, progressive scan). A value may be written in double quotes, which keeps a `#` in it.
- SMAA 1x anti-aliasing and AMD FSR 1 upscaling (EASU and RCAS, with a sharpness setting) before the picture is shown, as in GBTGhoulies--QilinRecomp.
- Sound output as stereo or as 5.1 decoded from the game's Dolby Surround signal, a choice of playback device, and the volume in its own `[sound]` section.
- F9 captures the next frames for a bug report: the pictures as PNG, the log and the settings in one tar under `captures/` in the data folder.
- A low-latency switch (at most one frame waiting for the display, where the graphics driver can wait for a frame to reach the screen).
- The render resolution follows the window while the game runs.
- `-DQILIN_SHADER_COMPILER=ON` builds a pinned glslang for `tools/build_shaders.py`, so regenerating the committed SPIR-V needs nothing installed.

### Changed

- The picture is the GameCube's 640x480 at 4:3 (the Wii project assumed 16:9); the default window is 960x720.
- Frame pacing is for the console's 59.94 Hz: the retraces follow the display where its refresh is a whole multiple of that to within half a percent (59.94, 60, 119.88, 120, 180, 240 Hz, up to eight times), and otherwise run at 59.94 Hz by the clock.
- The render resolution's "auto" goes by the window's size, not the screen's.
- The Windows download builds the game as `work\mkdd.exe` and copies it to `Double Dash.exe` (Ninja splits a target's name at a space).
- The test that opens a window (`qilin_padtest`) runs only when asked (`QILIN_WINDOW_TESTS=1`, or `QILIN_REQUIRE_GRAPHICS=1` as CI sets under a virtual display), so a plain `ctest` opens nothing.
- The game's lifted files are compiled in parallel under MSVC, at most six compilers a target.

### Fixed

- The opening movie stayed black: `LCEnable` now sets HID2's locked-cache bit, which the movie decoder checks, and `VIGetNextField` alternates under progressive scan too.
- The streamed music was noise: the DSP's `LSRN` and `ASRN` shift right.
- A Grand Prix stopped at its start: the GPU's address registers hold 21 bits, so a palette load with a bit set above them is no longer taken as outside memory.
- A busy memory card still answers a probe; a card pulled out in the middle of a change ends the call with NOCARD and leaves its files as they were, instead of writing them and answering READY.
- A DVD cancel's callbacks run with interrupts off, and `OSResetSystem` stops the scheduler first, as the SDK's do.
- CI compiled an analysis script that no longer exists.

### Removed

- The Wii Remote: its sideways mapping, its pointer (mouse and right stick) and its speaker; the Wii's console settings (language list, widescreen); the migration of settings and data folders from older versions of the Wii project.


