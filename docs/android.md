# Android

An Android build of the engine: the same runtime, renderer, audio, input and in-game menu as on
the desktop, packaged as an APK with SDL3 and the game library. It is a first port: see
[Status](#status) for what has and hasn't been tested.

Nothing can be compiled on the device, so the game library is built on a computer, from the C code
the launcher generates from your ROM set, and goes into your own APK. **An APK built this way
contains code derived from the ROM: it is for your own devices, not for sharing.** The disk image
and boot data are not in the APK; they are copied to the device once.

## What you need
- A build of the game made by `nbalauncher` on the computer (it writes the recompiled C and
  `data/`), see [launcher.md](launcher.md).
- The Android SDK with a platform (`platforms;android-36`), build tools and an NDK (r21 or newer;
  the newest one installed is used), and a JDK 17 or newer. `ANDROID_HOME` must point at the SDK,
  or `android/local.properties` must have `sdk.dir=...`.
- CMake 3.20+ and Ninja on the `PATH` (the same as for a desktop build).
- A device or emulator with Android 7.0 (API 24) or newer, a 64-bit processor (`arm64-v8a`, or
  `x86_64` for emulators) and OpenGL ES 3.0.
- Nothing else: there are on-screen controls for one player. A game controller or a keyboard
  also works.

## Building
1. Build the game with the launcher, keeping its build folder (the generated C):

       nbalauncher --rom PATH/TO/romset.zip --out build-android/game --keep-build

2. Build the APK (Gradle fetches the SDL3 source on the first run, and builds SDL3, the engine
   and the game library with the NDK):

       cd android
       ./gradlew assembleRelease -Pnba.generated=../build-android/game/.build/generated

   The APK is `android/app/build/outputs/apk/release/app-release.apk`. Options (`-Pname=value`):

   | option | meaning |
   |---|---|
   | `nba.generated` | folder with the recompiled C (default `generated/`, a developer tree) |
   | `nba.abis` | ABIs to build, comma separated: `arm64-v8a` (default), `x86_64` (emulators) |
   | `nba.ndkVersion` | the NDK to use (default: the newest installed) |
   | `nba.sdl3` | an unpacked SDL3 source tree to use instead of downloading one |
   | `nba.keystore`, `nba.keystorePassword`, `nba.keyAlias`, `nba.keyPassword` | a signing key of your own (see below) |
   | `nba.engineOnly` | `true` leaves the game library out: a build check, not a playable APK |

   The release build is signed with a key made for your computer on the first build,
   `android/nbashowtime.keystore` (not in git). **Keep that file:** Android installs an update
   over the app only if it is signed with the same key, and uninstalling the app deletes its
   folder, data and saves included. `assembleDebug` also works (a debuggable app, signed with the
   Android SDK's debug key).

3. Install it, start it once (it makes its folder and says the data is missing), then copy the
   launcher build's `data/` folder to the device:

       adb install -r android/app/build/outputs/apk/release/app-release.apk
       adb shell am start -n io.github.playingkarrde.nbashowtime/.NBAShowtimeActivity
       adb push build-android/game/data /sdcard/Android/data/io.github.playingkarrde.nbashowtime/files/

   The folder can also be copied over USB, to `Android/data/io.github.playingkarrde.nbashowtime/files/data`
   on the device's storage. It holds `nbashowt.chd` (about 570 MB), `entry_ram.bin`,
   `entry_regs.json`, `entry_nile.bin`, `entry_sio.bin` and `vegassio.bin`.

4. Start the game again.

`settings.ini`, the saves (`nvram.bin`, `disk.bin`) and `logs/nbashowtime.log` are in the same
`files/` folder. Uninstalling the app deletes the folder, data included.

## Controls
On-screen controls for player 1 are drawn over the game (`src/host/touch.c`): a stick on the left
(it centres where the thumb lands, anywhere in the lower left of the screen), **A**, **B**
and **Turbo** on the right, and **Coin**, **Start** and **Menu** at
the top. The buttons' touch areas overlap a little, so a thumb between Turbo and A holds both.
They disappear when a key or gamepad button is pressed and come back at the next touch (which
only shows them). The in-game menu takes taps directly.

Gamepads and keyboards work as on the desktop (see the README; the in-game menu changes the
bindings). The menu opens with the Menu button, L3 + R3, Esc, or the device's Back button
(also when Back comes from built-in gamepad controls, where SDL alone would report it as the
pad's Back/Select button, the game's Coin: `NBAShowtimeActivity` hands it over as a key). A change
that needs the game to restart closes the app instead: start it again.

Engine options can be passed for testing:

    adb shell "am start -n io.github.playingkarrde.nbashowtime/.NBAShowtimeActivity --es args '--verbose --perf'"

## How it differs from the desktop builds
- **Graphics:** OpenGL ES 3.0 instead of OpenGL 3.3 (`NBA_GLES` in `src/host/gl_funcs.h`). The
  shaders are the same source with another header; ES lacks `glClearDepth` (`glClearDepthf` is
  used), `noperspective` (not needed: every vertex has w = 1) and the texture LOD bias parameter
  (passed to the shader's `texture()` instead).
- **Game processes:** Android's C library has no `makecontext` / `swapcontext`, so
  `runtime/src/proc.c` switches fibers with a small routine of its own, for arm64 and x86_64.
  Android's Java runtime refuses calls from a thread whose stack pointer is outside that thread's
  own stack, and the game's processes call into SDL (and so into Java) from their fibers: so the
  engine runs on a thread of its own with a very large stack (330 MB reserved, used only as
  touched), and the fiber stacks are carved out of that stack (`recomp_fiber_pool`).
- **Layout:** the engine is `libmain.so` (SDL's activity loads it and calls `SDL_main`), the game
  library `libnbagame.so`, both in the APK. `host_base_path()` (`src/host/settings.c`) is the
  app's folder on shared storage instead of the executable's folder.
- **Lifecycle:** the saves are also written when the app leaves the screen, since Android may end
  it there without notice.
- **App:** it is declared as a game (`isGame`, `appCategory="game"` in the manifest), which is
  what launchers and game modes go by. The icon is a vector drawing made for this project
  (`android/app/src/main/res/drawable/ic_launcher_*.xml`).
- **Build:** `android/app/build.gradle` runs CMake on the repository's `CMakeLists.txt` once per
  ABI with the NDK's toolchain file (`ANDROID` there skips the recompiler, the launcher and the
  lobby server) and packages the result with SDL's Java sources.

## Status
Checked on the Android emulator (Android 14, x86_64, a Pixel 5 profile), built on Windows with
NDK 21.4:

- The APK builds for `arm64-v8a` and `x86_64` and packages SDL3, the engine and the game library,
  with 16 KB page alignment.
- It installs, reports missing data with the folder to copy it to, and with the data boots into
  the attract mode in widescreen with sound.
- A game can be started and played with the on-screen controls alone: Start, team and player
  selection with the stick and A, into the match. The Menu button opens the in-game menu, taps
  work in it, Back goes back, and the app survives being sent to the background and brought back.
- The OpenGL ES renderer was also compared on the desktop: an engine built with `-DNBA_GLES=ON`
  matches the OpenGL 3.3 build to within 2/255 per channel. All shaders pass `glslangValidator`
  as `#version 300 es`.
- The fiber switch for x86_64: on the emulator, and in `tests/fiber_switch/fiber_switch.c`
  (1.6 million process switches and an exec, on Linux).

Checked on a device (AYN Thor, Android 13, arm64):

- It installs, boots and plays, 3D matches included, at full speed (`--perf` reports 1.00x) with
  sound. This also covers the arm64 fiber switch.
- The device's built-in gamepad is seen (it hides the on-screen controls); its buttons were not
  checked one by one. Its Back button opens the menu.
- The status and navigation bars are hidden (`NBAShowtimeActivity.hideSystemBars`; with SDL's own
  request they stayed up there and covered the top and bottom of the picture).
- The release build, signed with a local key, installs and runs there and on the emulator; the
  icon shows in the emulator's launcher.

GitHub builds the app without the game library on every push and pull request
(`.github/workflows/android.yml`), so the port keeps compiling. No APK is published: one that
plays needs the game library, built from your ROM.

Not checked yet:

- Other devices, slower ones in particular. On the emulator the 3D scenes run at well under half
  speed; the time goes to the emulator's OpenGL translation, not to the game.
- How the on-screen controls feel under real thumbs (they were driven with `adb shell input`).
- Whether launchers file the app under games: the manifest says so, but no launcher's game list
  was looked at.
- Android 7 (the icon there is a plain square of the same drawing) and Android TV.

Known limits:

- On-screen controls are for player 1 only, and their layout cannot be changed.
- Online play does not work: the Online page is there and the app has the network permission, but
  hosting or joining restarts the engine, which on Android closes the app instead.
- The launcher is not part of the app: the game is built on a computer, per APK.
