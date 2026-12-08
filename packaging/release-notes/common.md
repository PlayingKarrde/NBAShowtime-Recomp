A static recompilation of the arcade game **NBA Showtime: NBA on NBC** for Windows, Linux, macOS (Apple Silicon) and Android. No game data is included: you need your own ROM set.

**Your ROM set:** one zip holding MAME's `nbashowt.zip` and `nbashowt/nbashowt.chd`.

**With RecompLauncher:** install NBA Showtime Recomp, pick your ROM zip on the setup screen and press Play.

**On its own:** download the `Windows-x64.zip`, `Linux-x64.tar.gz` or `macOS-arm64.zip` file and unpack it anywhere. On macOS, run `xattr -dr com.apple.quarantine` on the unpacked folder first (the programs are not notarized). Run `nbalauncher`, choose your ROM zip, press **Build**, then **Play**.

**On Android:** install the `Android.apk` file, start the app, press **Choose ROM set** and pick your ROM zip. The app builds the game on the device and starts it. To update, install a newer APK over the app.

To update on a computer, unpack a new release over the old folder. Your build, settings and saves stay.

See the [README](https://github.com/PlayingKarrde/NBAShowtime-Recomp#readme) for controls and options.
