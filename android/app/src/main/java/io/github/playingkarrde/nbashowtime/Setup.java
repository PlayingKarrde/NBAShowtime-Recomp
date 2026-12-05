package io.github.playingkarrde.nbashowtime;

/**
 * The build that makes the game from the ROM set, in libnbasetup.so: the launcher's build
 * (launcher/src/android_setup.cpp), run on the device.
 */
final class Setup {
    static {
        System.loadLibrary("nbasetup");
    }

    private Setup() {}

    /** Name of the file that says the game library is built for this version of the app. */
    static native String marker();

    /** The ABI this app runs as: "arm64-v8a" or "x86_64". */
    static native String abi();

    /**
     * Runs the whole setup on the calling thread. rom is a path, or "fd:&lt;n&gt;/&lt;name&gt;" for an open
     * file descriptor. Returns null when the game is ready, else the reason it is not.
     */
    static native String run(String rom, String sharedDir, String ownDir, String workDir, String zig, String zigLib);

    static native void cancel();

    /** 0..1 over the whole build. */
    static native float progress();

    static native String step();

    /** The log lines added since the last call. */
    static native String log();
}
