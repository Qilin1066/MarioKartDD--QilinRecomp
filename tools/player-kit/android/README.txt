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

BUILD YOUR PERSONAL APK
This download contains the native runtime and app shell, with no Nintendo
game data, lifted code or playable APK. As with the desktop releases, the
game is compiled from your own disc. Build on Windows, Linux or macOS:

1. Download and unpack the matching desktop release. Its kit/ folder
   supplies qilin, qilin-disc and qilin-dsp. Versions must match.
2. Install Python 3.10+, JDK 17, and Android Studio's SDK tools. In SDK
   Manager install Android SDK Platform 35, Build Tools 35.0.0, NDK
   29.0.14206865, and CMake 3.31.6. Review and accept Google's SDK licences
   yourself. Set ANDROID_HOME to your SDK folder and JAVA_HOME to JDK 17.
   Gradle 8.12 downloads automatically on the first build (internet needed).
3. Run (replace the paths; --work must name a new folder):
     python build-apk.py "/path/to/your-disc.iso" --tools "/path/to/desktop/kit" --work "/path/to/android-build"
   Supported disc: USA GM4E01 revision 0, .iso/.gcm/.ciso. Convert RVZ/WIA to
   ISO with Dolphin first. Default: two compiler jobs; allow about 2.4 GB of
   desktop RAM per job plus the OS. --jobs 1 uses less RAM.
4. Install android-build/app/build/outputs/apk/debug/app-debug.apk on your
   device, by USB (adb install -r <APK>) or your device's file manager.
   It is signed with your desktop's personal development key. Keep that key
   for future updates; a different key cannot update the installed app.
5. Open Double Dash, read the notice, and tap Import disc image to choose
   the same disc used to build the APK. Android's document picker grants
   access to that file only. The app copies it locally: allow storage for
   the APK, a full copy of your disc, saves and caches. Choose touch controls
   or connect a controller and press Play. A device without advertised
   Vulkan 1.3 cannot start Play.

Keep your generated sources and APK private: they contain your game's
code. No game files go to GitHub or a build server. The disc is never
uploaded by these tools. APKs and generated code are not release assets.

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
LICENSES/. This project is GPL-3.0; see LICENSE.txt.
Thanks to JimmyMota for requesting Android support in issue #1.
