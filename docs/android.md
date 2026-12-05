# Android

An Android build of the engine: the same runtime, renderer, audio, input and in-game menu as on
the desktop, as an app. See [Status](#status) for what has and hasn't been tested.

As on the desktop, the game comes in two parts. The **app** (the APK) is the engine, SDL3, the
setup that builds the game, and the Zig compiler; it holds nothing from the ROM, and is built by
GitHub and attached to each release. The **game files** come from your ROM set: the app builds
them on the device, the first time it starts. **The game files contain code and data derived
from the ROM: they are for your own devices, not for sharing.**

## Installing
You need a device with Android 7.0 (API 24) or newer, a 64-bit ARM processor (`arm64-v8a`) and
OpenGL ES 3.0, about 1 GB of free storage, and your ROM set on the device as one zip file: the
zip that holds `nbashowt.zip` (the BIOS and sound ROM) and `nbashowt.chd` (NBA Showtime: NBA on
NBC, version 2.0), the same file the desktop launcher takes.

1. Install `NBAShowtime-Recomp-<version>-Android.apk` from the release page and start it.
2. Press **Choose ROM set** and pick the zip in the file browser that opens.
3. Wait for the build, with the app open. It unpacks the disk image, rebuilds the boot snapshot,
   recompiles the game and compiles it; on an AYN Thor that takes under a minute. The game
   starts when it is done, and from then on the app starts the game directly.

Everything the build makes stays on the device. The game library is in the app's private
storage; `data/` (`nbashowt.chd`, about 570 MB, and the boot files), `settings.ini`, the saves
(`nvram.bin`, `disk.bin`) and `logs/nbashowtime.log` are in
`Android/data/io.github.playingkarrde.nbashowtime/files/`. The ROM zip is not needed to play; it
is needed again when an update asks for the game to be built again. Uninstalling the app deletes
all of it.

**Updates:** install a newer APK over the app; the game files stay. When a release needs the game
library rebuilt, the app shows the setup screen again instead of the game: **Build again** uses
the zip chosen last time, if it is still where it was.

### Building the game files on a computer instead
The launcher on a computer can make the same files, for a device the build does not work on, or
for the `x86_64` half of the APK (emulators), which has no compiler:

    nbalauncher --rom PATH/TO/romset.zip --out DIR --target android

(or **Build for: Android** in its window). This makes `nbagame-arm64-v8a.so` and `data/` in the
install folder; `--target android-x86_64` makes `nbagame-x86_64.so`. Start the app once, then copy
the `.so` file and the `data` folder to `Android/data/io.github.playingkarrde.nbashowtime/files/`
on the device, over USB or with adb:

    adb push DIR/nbagame-arm64-v8a.so DIR/data /sdcard/Android/data/io.github.playingkarrde.nbashowtime/files/

A `nbagame-<abi>.so` in that folder is used in preference to the library built on the device.

## Building the app yourself
You need the Android SDK with a platform (`platforms;android-36`), build tools and an NDK (r23
or newer, for C++ `std::filesystem`; the newest one installed is used), a JDK 17 or newer, and
CMake 3.20+ and Ninja on the `PATH`. `ANDROID_HOME` must point at the SDK, or
`android/local.properties` must have `sdk.dir=...`.

For an app that builds the game on the device, unpack Zig for Linux on ARM64, the version the
release workflow names (`ZIG_VERSION` in `.github/workflows/release.yml`), into
`toolchain/zig-android/`:

    mkdir -p toolchain/zig-android
    curl -L https://ziglang.org/download/0.17.1/zig-aarch64-linux-0.17.1.tar.xz | tar -xJ -C toolchain/zig-android

Then:

    cd android
    ./gradlew assembleRelease -Pnba.engineOnly=true

Gradle fetches the SDL3 source on the first run and builds SDL3, the engine and the setup with
the NDK. The APK is `android/app/build/outputs/apk/release/app-release.apk`: the same app as the
release's, signed with a key of your own. Without Zig in `toolchain/zig-android/` the APK is
built all the same, without a compiler: its setup screen says to build the game files on a
computer. Options (`-Pname=value`):

| option | meaning |
|---|---|
| `nba.engineOnly` | `true`: the app alone, as in a release. Without it the game library is built with the NDK and packaged in the APK (below) |
| `nba.zig` | folder holding Zig for Android as unpacked (`zig-aarch64-linux-<version>/`, and `zig-x86_64-linux-<version>/` for the `x86_64` ABI); default `toolchain/zig-android` |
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
is copied to the device then. Such an APK contains code derived from the ROM: do not share it.

The release workflow downloads Zig, builds the app with `nba.engineOnly` and signs it with the
project's key, kept in the repository secrets `ANDROID_KEYSTORE` (the keystore file, base64) and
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

    adb shell "am start -n io.github.playingkarrde.nbashowtime/.SetupActivity --es args '--verbose --perf'"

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
- **Setup:** the launcher is not a separate program. The app's icon starts `SetupActivity`, which
  goes straight on to the game (`NBAShowtimeActivity`) when the game library and `data/` are
  there, and is the setup screen when they are not. The build itself is the launcher's
  (`launcher/src/builder.cpp`, `romset.cpp` and the recompiler), compiled without its window as
  `libnbasetup.so` and called from `Setup.java` through `launcher/src/android_setup.cpp`. The
  ROM zip comes from Android's file browser as an open file descriptor, with no path
  (`open_file` in `launcher/src/util.cpp` takes it as `fd:<n>`); a file that cannot be read
  from its end (some cloud folders) is copied into the app's cache first.
- **Compiler:** Zig for Linux runs on Android as it is (it is a static program). An app may
  only start programs from its library folder, so it is packaged there as `libzig.so`. The part
  of Zig's `lib/` folder the build needs (C headers, and the sources of compiler-rt) is an
  asset, `zig-lib.zip`, unpacked into the app's cache for the build and deleted after it, as are
  the generated C code and the object files. The number of compile jobs is one per CPU, but no
  more than one per 900 MB of memory.
- **Game library:** compiled for `aarch64-linux-musl` (or `x86_64-linux-musl`): Zig has no
  Android C library, and none is needed, since the generated code calls nothing but the engine's
  hooks (it is linked with `-nostdlib` and Zig's compiler-rt, and needs no symbol from
  outside). Android does not load code from shared storage, so the library is built into the
  app's private storage, with a marker file named after the interface and codegen revision next
  to it (`built-<abi>.<revision>.txt`): an update that changes either finds no marker of its
  own, and shows the setup. A `nbagame-<abi>.so` copied to the app's folder from a computer is
  copied into the private storage at start and loaded from there (`src/host/game_loader.c`).
- **Lifecycle:** the saves are also written when the app leaves the screen, since Android may end
  it there without notice.
- **App:** it is declared as a game (`isGame`, `appCategory="game"` in the manifest), which is
  what launchers and game modes go by. The icon is a vector drawing made for this project
  (`android/app/src/main/res/drawable/ic_launcher_*.xml`).
- **Build:** `android/app/build.gradle` runs CMake on the repository's `CMakeLists.txt` once per
  ABI with the NDK's toolchain file (`ANDROID` there skips the launcher's window and the lobby
  server, and adds `nbasetup`) and packages the result with SDL's Java sources and Zig.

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

- The app built on Windows with NDK 27.3 and Zig 0.17.1 for `aarch64-linux` (a 68 MB APK). From
  a state with no game files: the setup screen, the ROM zip (566 MB) picked in the device's file
  browser, the build, and the game starting, 45 seconds after the pick with 8 compile jobs. A 3D
  match was not played on that library; the same code built on a computer runs at 1.00x there.
- Starting the app again goes straight to the game.

Checked on the emulator (x86_64, no compiler in the APK):

- The game files made by the launcher's Android build on Windows (`nbagame-x86_64.so`), copied
  to the app's folder: the app goes straight to the game. Without the library, the setup screen
  says the game files have to be built on a computer.

GitHub builds the app without the game library and without Zig on every push and pull request
(`.github/workflows/android.yml`), so the port keeps compiling.

Not checked yet:

- The release workflow's Android job and an APK made by it.
- The setup on any other device: one with less memory, an older or newer Android (Android 13 was
  used), or a file browser that hands over a file that cannot be read from its end.
- The setup's messages for a wrong zip or a full storage, cancelling a build with Back, and
  **Build again** after an update.
- Leaving the app during the build. Android may stop the compiler when the app is not on
  screen; the screen is kept on while it runs.
- The launcher's Android build on Linux and macOS, and its **Build for** choice in the window
  (the command line was used).
- Other devices, slower ones in particular. On the emulator the 3D scenes run at well under half
  speed; the time goes to the emulator's OpenGL translation, not to the game.
- How the on-screen controls feel under real thumbs (they were driven with `adb shell input`).
- Whether launchers file the app under games: the manifest says so, but no launcher's game list
  was looked at.
- Android 7 (the icon there is a plain square of the same drawing) and Android TV (the setup
  screen needs a file browser, which many TV devices lack).

Known limits:

- On-screen controls are for player 1 only, and their layout cannot be changed.
- Online play does not work: the Online page is there and the app has the network permission, but
  hosting or joining restarts the engine, which on Android closes the app instead.
- The app is large (about 68 MB) because it carries the compiler, and the build needs about
  1 GB of free storage while it runs.
- The setup takes the ROM set as one zip only, not a folder or loose files.
