Double Dash for Android — setup guide
====================================

START HERE: THE APK (NO PC NEEDED)
Each release has MarioKartDD--QilinRecomp-<version>-android.apk. It builds
the game on the phone itself from your own disc image. Your phone needs
Android 13+, ARM64 and a Vulkan 1.3 GPU driver (the app says which Vulkan
version the phone has if it is older), and free storage for a copy of the
image plus the build's files.
1. Download the APK on the phone and tap it to install (allow installs from
   your browser or file manager if Android asks). Uninstall the older
   on-device preview APK first, if you have it.
2. Open Double Dash, tap Choose game image and pick your image: .iso, .gcm,
   .ciso, .gcz, .rvz or .wia, including bzip2-compressed RVZ and WIA.
   The app copies the image and checks it.
3. Tap Build game. It needs about 600 MB of free storage (the app says
   so first if there isn't), and compiles several files at a time on a
   phone with the cores and memory for it. The build goes on if you switch
   to another app; its notification shows how far it is (allow the app's
   notifications to see it). If the build stops, the message says why
   (another disc, low memory, low space); tap Build game to try again: it
   goes on from where it stopped, without compiling the finished files
   again.
4. Tap Play. In the game, Settings (or Back) opens the settings menu, which
   has Quit the game.

The start screen has the touch controls' settings: whether they show, their
size and strength, a tick at each press, and "Arrange the touch controls",
where each is dragged to where your thumb is. The app speaks English, German,
French, Spanish, Italian, Dutch or Portuguese, as the phone does.
In Android's battery saver, or the system's battery game mode, the game draws
no pictures between its own 60 frames; a hot phone gets fewer.

For the lightest default graphics load, Settings > Display should show
Auto (1x) for Render resolution and 60 (original) for Frame rate. Auto now
uses 1x on Android. If you already have an mkdd.ini, check the frame rate
setting after updating: the app keeps your selected settings. After
installing an APK update, tap Build game to use the new runtime: only the
files the update changed are compiled again, unless the phone has cleared
the app's cache.

Your saves are in the app's private storage and go with it if you uninstall
it: tap Export saves first to keep them (a zip with the memory card's .gci
files, which Dolphin reads too, the previous saves and your settings).
The APK is experimental: please report
how it goes (REPORTING RESULTS below).

OLDER: BUILD THE APP ON A WINDOWS PC
Requires a 64-bit Intel/AMD Windows PC, an internet connection, several GB
of free storage, and your own USA game image (GM4E01, revision 0); the
European one (GM4P01, revision 0) is taken too.
Your phone needs Android 13+, ARM64 and a Vulkan 1.3 GPU driver.
This is an experimental Android build; physical-device testing is needed.
Simpler: each release has an APK (-android.apk) that builds the game on
the phone itself, without a PC. Uninstall the older on-device preview APK
before installing it. It is experimental too.

1. Download android-setup-windows-x64.zip and extract the WHOLE ZIP.
   Not every release has it: v0.7.0 is the latest one that does. Open
   Set up Double Dash for Android.exe on your Windows PC.
2. Choose your game image: .iso, .gcm, .ciso, .gcz, .rvz, .wia or .tgc, also in
   an archive (.zip, .7z) or in parts (.001, .part1, .z01). Releases up to
   v0.7.0 take .iso, .gcm and .ciso only. For the phone,
   unpack an archive and put parts together before step 4.
3. Click Create Android app. Missing tools are installed automatically.
   Review the Android SDK licences when asked. This first setup downloads
   Python, Java and the Android build tools; allow time for it to finish.
4. When the app is ready, click Save Android app. Save DoubleDash-Android.apk
   somewhere easy to find, then copy it AND your game image to your phone.
5. On the phone, tap DoubleDash-Android.apk to install it. Allow installation
   from your file manager if Android asks.
6. Open Double Dash on the phone, tap Choose game image and select the same
   image used on your PC. Wait for the copy to finish, then tap Play.

The PC creates the Android app; the phone installs and plays it.
Your game and the finished app stay local. No game data is uploaded.

OPTIONAL: INSTALL BY USB
After creating the app, connect one phone, enable USB debugging in its
Developer options and accept the phone's authorisation prompt. Click Install
by USB in the Windows window. Then open Double Dash on the phone and choose
its game image as above. Save Android app is the simpler file-copy option.

IF YOU STOP OR SOMETHING FAILS
Your game selection is remembered. Click Create Android app again to retry;
completed work is reused. New game images and kit versions get their own
build folder automatically. Options & build details contains logs, manual
Install dependencies, a custom build-folder option and the build-job limit.
Use one build job on a low-memory PC (about 2.4 GB RAM per compiler job).
If reporting a problem, include the log and say which step stopped.

WINLATOR TROUBLESHOOTING (EXPERIMENTAL)
If the Windows builder stops during SDK installation with
NoClassDefFoundError for com/android/repository/Revision$Precision, there
is an interpreter-mode workaround to try. Close the builder. Open Command
Prompt inside the Winlator container, change to the extracted setup folder,
then run:

   set "JAVA_TOOL_OPTIONS=-Xint"
   start "" "Set up Double Dash for Android.exe"

Click Create Android app again. Java should log "Picked up JAVA_TOOL_OPTIONS:
-Xint". The option applies to this launch and its child processes. Java
build steps will take longer. This workaround still needs a Winlator test.
If setup stops again, include the full builder.log, the Winlator version
and the phone model in your report.

PLAYING ON YOUR PHONE
Use touch controls or connect a controller. Touch driving auto-accelerates;
hold B during the countdown to release the accelerator, then let B go at your
boost timing. Drift handles drifting, Item uses an item and Swap changes
characters. Confirm selects in game menus; B goes back. Tap Settings in-game
(or use Android's Back) for the touch-operated settings menu, which pauses
the game and has Quit the game. Controls & setup help has the details.
The game's reset and restoring a save close the game for a moment and open
it again.

MANUAL BUILD: WINDOWS, LINUX OR MACOS
Advanced users can download android-arm64.zip instead of the Windows setup.
1. Unpack the matching desktop release. Its kit/ folder supplies qilin,
   qilin-disc and qilin-dsp. Use the same kit version on both platforms.
2. Install Python 3.10+, JDK 17 and Android SDK tools: Platform 35,
   Build Tools 35.0.0, NDK 29.0.14206865 and CMake 3.31.6. Review the SDK
   licences yourself. Set ANDROID_HOME and JAVA_HOME. Gradle 8.12 downloads
   on the first build. A separate NDK r29 can be supplied with --ndk.
3. From the folder containing build-apk.py:
   python build-apk.py "/path/to/your-disc.iso" --tools "/path/to/desktop/kit" --work "/path/to/android-build"
   Choose a new/empty build folder. To retry, add --resume with the same
   disc, kit and folder. --jobs 1 reduces memory use.
4. Your finished app is android-build/DoubleDash-Android.apk. Install it
   on your phone, choose the same game image in the app and tap Play.

BUILDS, UPDATES AND PRIVACY
Build folders and verified tools live under
%LOCALAPPDATA%/qilin/mkdd-android-builder. The app is a non-debuggable personal
build signed with your PC's local Android key. The same key used by older
versions is reused (normally %USERPROFILE%/.android/debug.keystore). Keep
that key for future app updates. No shared key is supplied in the download.
Generated code and personal APKs contain your game's code: keep them private.
Public downloads contain only the runtime, setup app, tools and notices.

DOWNLOADED TOOLS
The Windows setup uses the pinned URLs and SHA-256 digests in
dependencies.json. Python is from python.org (PSF licence), Java is Eclipse
Temurin OpenJDK 17 (GPL with the Classpath Exception), and the SDK tools are
from Google (Android SDK terms, shown by the installer). Their own notices
remain in their installations. These dependencies are downloaded on your
PC; they are not included in the ZIP. Android SDK Manager verifies the SDK
packages it installs. Gradle's download also has its pinned checksum.

REPORTING RESULTS
Tap Save troubleshooting log on the app's start screen and attach the saved
file: it has the phone's details, the build's log and the game's log. Report the phone/tablet
model, Android version, chipset/GPU, driver version if known, kit version,
and what worked or failed. Test launching, racing, sound, touch steering,
multi-finger button presses, B-release starts, controller input, touching
the settings menu, background/resume, saving, and reopening the app.
Disc imports are in the app's external files folder; saves, settings and
logs are private app files. Uninstalling clears them. Back them up first.

Source: https://github.com/Qilin1066/MarioKartDD--QilinRecomp
The release's matching source archive/tag includes the runtime and build
scripts; dependency versions and licences are in CMakeLists.txt and
LICENSES/. See LICENSE.txt for this project's terms; third-party components retain
their own licence terms.
Thanks to JimmyMota for requesting Android support in issue #1.
