# Android

An Android build of the engine: the same runtime, renderer, audio, input and in-game menu as on
the desktop, as an app. See [Status](#status) for what has and hasn't been tested.

As on the desktop, the game comes in two parts. The **app** (the APK) is the engine and SDL3 and
holds nothing from the ROM: it is built by GitHub and attached to each release. The **game
files** come from your ROM set: nothing can be compiled on the device, so the launcher makes them
on a computer and you copy them to the device once. **The game files contain code and data
derived from the ROM: they are for your own devices, not for sharing.**

## Installing
You need a device with Android 7.0 (API 24) or newer, a 64-bit processor (`arm64-v8a`; the app
also has `x86_64` for emulators) and OpenGL ES 3.0, and a computer with a release of this project
(Windows, Linux or macOS) and your ROM set.

1. Install `NBAShowtime-Recomp-<version>-Android.apk` from the release page on the device, and
   start it once. It makes its folder and says the game files are missing.
2. On the computer, run `nbalauncher`, choose your ROM set and an install folder, set **Build
   for** to **Android** and press **Build**. Or on the command line:

       nbalauncher --rom PATH/TO/romset.zip --out DIR --target android

   This makes `nbagame-arm64-v8a.so` (the game library) and `data/` in the install folder. If the
   folder already holds a build for the computer, its `data/` is used as it is: the data is the
   same for both. `--target android-x86_64` makes `nbagame-x86_64.so`, for emulators.
3. Copy `nbagame-arm64-v8a.so` and the `data` folder to
   `Android/data/io.github.playingkarrde.nbashowtime/files/` on the device, over USB or with adb:

       adb push DIR/nbagame-arm64-v8a.so DIR/data /sdcard/Android/data/io.github.playingkarrde.nbashowtime/files/

   `data` holds `nbashowt.chd` (about 570 MB), `entry_ram.bin`, `entry_regs.json`,
   `entry_nile.bin`, `entry_sio.bin` and `vegassio.bin`.
4. Start the app again.

`settings.ini`, the saves (`nvram.bin`, `disk.bin`) and `logs/nbashowtime.log` are in the same
`files/` folder. Uninstalling the app deletes the folder, game files included.

**Updates:** install a newer APK over the app; the game files stay. When a release needs the game
library rebuilt (the app says so at start), build for Android again with that release's launcher
and copy the new `nbagame-arm64-v8a.so` over the old one.

## Building the app yourself
You need the Android SDK with a platform (`platforms;android-36`), build tools and an NDK (r21 or
newer; the newest one installed is used), a JDK 17 or newer, and CMake 3.20+ and Ninja on the
`PATH`. `ANDROID_HOME` must point at the SDK, or `android/local.properties` must have
`sdk.dir=...`.

    cd android
    ./gradlew assembleRelease -Pnba.engineOnly=true

Gradle fetches the SDL3 source on the first run and builds SDL3 and the engine with the NDK. The
APK is `android/app/build/outputs/apk/release/app-release.apk`: the same app as the release's,
signed with a key of your own, and it takes its game files from the device's folder as above.
Options (`-Pname=value`):

| option | meaning |
|---|---|
| `nba.engineOnly` | `true`: the app alone, as in a release. Without it the game library is built with the NDK and packaged in the APK (below) |
| `nba.generated` | folder with the recompiled C, for an APK with the game library in it (default `generated/`, a developer tree) |
| `nba.abis` | ABIs to build, comma separated: `arm64-v8a` (default), `x86_64` (emulators) |
| `nba.ndkVersion` | the NDK to use (default: the newest installed) |
| `nba.sdl3` | an unpacked SDL3 source tree to use instead of downloading one |
| `nba.keystore`, `nba.keystorePassword`, `nba.keyAlias`, `nba.keyPassword` | a signing key of your own (see below) |

The release build is signed with a key made for your computer on the first build,
`android/nbashowtime.keystore` (not in git). **Keep that file:** Android installs an update over
the app only if it is signed with the same key, and uninstalling the app deletes its folder,
game files and saves included. For the same reason an APK you built and the release's APK don't
install over each other. `assembleDebug` also works (a debuggable app, signed with the Android
SDK's debug key).

**An APK with the game in it.** Without `nba.engineOnly`, the game library is compiled with the
NDK from the C code the launcher generates (`nbalauncher --rom ... --out DIR --keep-build`, then
`-Pnba.generated=DIR/.build/generated`) and packaged in the APK as `libnbagame.so`. Only `data/`
is copied to the device then. Such an APK contains code derived from the ROM: do not share it. A
`nbagame-<abi>.so` in the device's folder is used in preference to the packaged library.

The release workflow builds the app with `nba.engineOnly` and signs it with the project's key,
kept in the repository secrets `ANDROID_KEYSTORE` (the keystore file, base64) and
`ANDROID_KEYSTORE_PASSWORD` (key alias `nbashowtime`). Without the secrets it publishes no APK.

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
- **Layout:** the engine is `libmain.so` in the APK (SDL's activity loads it and calls
  `SDL_main`). `host_base_path()` (`src/host/settings.c`) is the app's folder on shared storage
  instead of the executable's folder.
- **Game library:** the launcher compiles it with the bundled Zig, as on the desktop, for
  `aarch64-linux-musl` or `x86_64-linux-musl`: Zig has no Android C library, and none is needed,
  since the generated code calls nothing but the engine's hooks (it is linked with `-nostdlib`
  and Zig's compiler-rt, and needs no symbol from outside). Android does not load code from
  shared storage, so at start the engine copies `nbagame-<abi>.so` from the app's folder into
  the app's private storage when it has changed, and loads it from there
  (`src/host/game_loader.c`).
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

- The players' route: the app built without a game library, and `nbagame-arm64-v8a.so` made by
  the launcher's Android build on Windows and copied to the app's folder. A 3D match runs at
  1.00x there. The same on the emulator with `nbagame-x86_64.so`, from a clean install.

GitHub builds the app without the game library on every push and pull request
(`.github/workflows/android.yml`), so the port keeps compiling.

Not checked yet:

- The release workflow's Android job and an APK made by it.
- The launcher's Android build on Linux and macOS, and its **Build for** choice in the window
  (the command line was used).
- Android 14 and newer on a device: loading the game library from the app's private storage
  works on the Thor (Android 13) and on the Android 14 emulator.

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
- The launcher is not part of the app: the game files are built on a computer and copied over.
