Double Dash — experimental Android kit (arm64)
=============================================

DEVICE REQUIREMENTS AND TESTING DISCLAIMER
Requires Android 13 or newer, a 64-bit ARM device (arm64-v8a), and a GPU
driver supporting Vulkan 1.3, including dynamic rendering and
synchronization2. No physical Android device has
been tested by the maintainer. This is an experimental build for testing.

The launcher has a saved Touch driving controls toggle (on by default).
Touch controls play player 1: steer with the left stick and use B, Drift,
Item (the shared X/Y action) and Swap (Z, switch characters). Drift is the
largest main thumb control. The staggered cluster sits in the bottom-right
safe area: Item upper-left of Drift, Swap lower-left, and B above. The three
secondary controls are the same size and evenly spaced around Drift.
One Drift control
replaces the shoulder buttons. There is no A button in the driving layout. Confirm
appears in the game's menus; use the stick to choose, Confirm to select,
and B to go back.
Switch touch driving off to use a controller. The separate Settings button
stays available either way: tap it to open F1, then tap/drag the menu itself.
Close returns to driving. A controller's Back + Start also opens settings.
There is no on-screen accelerator or Start button. Settings pauses the game
through F1; acceleration remains automatic while driving.

Touch driving auto-accelerates during a playable race and its countdown.
Hold B before the countdown to release the accelerator, then release B at
your normal boost timing. The timing is still yours; no automatic boost is
performed. B also brakes while driving. Automatic acceleration is
off in pauses, results, replays, demos, F1 and the background. Opening F1 or
leaving the app releases held touch input.
Reset and restoring a save close the app; open it again to restart.

WINDOWS - GUIDED SETUP (ONE DOWNLOAD)
Download MarioKartDD--QilinRecomp-<version>-android-windows-x64.zip from the
release's Assets list. Extract the whole ZIP before opening anything.

1. Open Build Android APK.exe. You do not need to install Python, Java or
   Android Studio first. This is a Windows program; it runs on your PC.
2. Click Install dependencies. The builder downloads and checks Python,
   Java 17, the Android SDK, NDK and CMake in your user account. It does not
   change your system PATH or Java installation and does not need admin.
   Allow several GB of free space and an internet connection. Read each
   Google SDK licence in the window and choose whether to accept it.
3. Choose your own USA GM4E01 revision 0 disc image (.iso, .gcm or .ciso).
   An RVZ or WIA must first be converted to ISO with Dolphin. The builder
   checks the disc before recompiling it.
4. Choose a build folder and click Build APK. The first build can take
   several minutes and downloads Gradle and Android build plug-ins. Keep the
   internet connection available. The log shows progress. Use one build job on a
   low-memory PC (about 2.4 GB of RAM per compiler job, plus the OS).
   Stop cancels the operation and its background tools. Build APK resumes
   your previous build; completed recompilation is reused after a failure.
   A different disc or kit needs a different build folder. Unrelated files
   in an existing folder are never overwritten.
5. Click Open APK folder. Copy app-debug.apk to your phone, open it there
   and allow installation from that file manager when Android asks.
   Alternatively, connect one phone with USB debugging enabled, accept its
   USB authorisation prompt and click Install on phone.
6. Open Double Dash on the phone, read the notice, then tap Import disc
   image and choose the same disc used for the build. The app copies it
   locally; allow storage for the APK, a full copy of the disc and saves.
   Choose touch driving or connect a controller, then tap Play.

Open log shows the setup/build log if something fails. Downloads are
SHA-256 checked, and verified downloads are reused when you retry. Build
tools live in %LOCALAPPDATA%/qilin/mkdd-android-builder. The app's personal
Android debug-signing key stays in Android's existing user key location
(normally %USERPROFILE%/.android/debug.keystore). Keep that key: future APK
updates must use the same key. No game data is uploaded by the builder.

Older releases without Build Android APK.exe use the manual steps below.

MANUAL BUILD (WINDOWS, LINUX OR MACOS)
The platform-neutral android-arm64.zip remains available for advanced use.
It contains the runtime and application shell, without a playable APK.

1. Download and unpack the matching desktop release (on Windows, the
   Android desktop-tools ZIP is sufficient). Its kit/ folder supplies
   qilin, qilin-disc and qilin-dsp. Kit versions must match.
2. Install Python 3.10+, JDK 17 and Android SDK tools. Install Android SDK
   Platform 35, Build Tools 35.0.0, NDK 29.0.14206865 and CMake 3.31.6.
   Review and accept the required SDK licences yourself. Set ANDROID_HOME
   to your SDK folder and JAVA_HOME to JDK 17. Gradle 8.12 downloads on the
   first build. For a separately installed NDK r29, add --ndk <folder>.
3. In the folder containing build-apk.py, run (replace these example paths):
     python build-apk.py "/path/to/your-disc.iso" --tools "/path/to/desktop/kit" --work "/path/to/android-build"
   Use a new or empty build folder. To retry a build made by this version
   of the script, add --resume with the same disc, kit and folder. Add
   --jobs 1 to use less memory. The script never accepts SDK licences.
4. Your APK is android-build/app/build/outputs/apk/debug/app-debug.apk.
   Install it on the phone, open Double Dash and import the same disc.

Keep generated sources and APKs private: they contain your game's code.
They are not release assets. The public downloads contain the game's
runtime, app shell, build tools, source and dependency notices only.

DOWNLOADED TOOLS
The Windows setup uses the pinned URLs and SHA-256 digests in
dependencies.json. Python is from python.org (PSF licence), Java is Eclipse
Temurin OpenJDK 17 (GPL with the Classpath Exception), and the SDK tools are
from Google (Android SDK terms, shown by the installer). Their own notices
remain in their installations. These dependencies are downloaded on your
PC; they are not included in the ZIP. Android SDK Manager verifies the SDK
packages it installs. Gradle's download also has its pinned checksum.

REPORTING RESULTS
Use Export last run's log on the start screen. Report the phone/tablet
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
