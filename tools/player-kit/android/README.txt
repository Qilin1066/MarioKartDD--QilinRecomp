Double Dash for Android — setup guide
====================================

START HERE: ON YOUR WINDOWS PC
Requires a 64-bit Intel/AMD Windows PC, an internet connection, several GB
of free storage, and your own USA game image (GM4E01, revision 0); the
European one (GM4P01, revision 0) is taken too, unchecked: never played here.
Your phone needs Android 13+, ARM64 and a Vulkan 1.3 GPU driver.
This is an experimental Android build; physical-device testing is needed.
Simpler: each release has an APK (-android.apk) that builds the game on
the phone itself, without a PC. Uninstall the older on-device preview APK
before installing it. It is untested on a physical device too.

1. Download android-setup-windows-x64.zip and extract the WHOLE ZIP.
   Not every release has it: v0.7.0 is the latest one that does. Open
   Set up Double Dash for Android.exe on your Windows PC.
2. Choose your game image (.iso, .gcm or .ciso). Convert RVZ/WIA to ISO
   with Dolphin first.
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
for the touch-operated settings menu. Controls & setup help has the details.
Reset and restoring a save close the app; open it again to restart.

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
