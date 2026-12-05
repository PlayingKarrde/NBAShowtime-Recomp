package io.github.playingkarrde.nbashowtime;

import android.app.Activity;
import android.content.Intent;
import android.content.SharedPreferences;
import android.graphics.Typeface;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.ParcelFileDescriptor;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/**
 * What the app's icon starts. When the game is built it goes straight on to the game
 * (NBAShowtimeActivity). When it is not - a new install, or an update that needs the game built
 * again - it is the setup screen: the player chooses their ROM set (a zip), and the game is built
 * from it on the device (Setup, libnbasetup.so) with the Zig compiler packaged in the app.
 */
public class SetupActivity extends Activity {
    private static final int PICK_ROM = 1;
    private static final String PREFS = "setup", KEY_ROM = "rom";
    /** Free storage the setup asks for: the disk image (570 MB), the compiler's files and the build. */
    private static final long NEEDED_BYTES = 1100L << 20;

    private TextView message, status, log;
    private Button choose, again;
    private ProgressBar bar;
    private ScrollView logScroll;
    private final Handler ui = new Handler(Looper.getMainLooper());
    private volatile boolean working;
    private volatile String ownStep; // a step of this class's own (before the native build starts)

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        if (gameReady()) {
            startGame();
            return;
        }
        buildScreen();
        showStart(null);
    }

    // ---- is the game there? ----

    private File sharedDir() {
        return getExternalFilesDir(null); // Android/data/<package>/files: data/, settings, saves
    }

    private File zig() {
        return new File(getApplicationInfo().nativeLibraryDir, "libzig.so");
    }

    private boolean gameReady() {
        File shared = sharedDir();
        if (shared == null) return false;
        File data = new File(shared, "data");
        if (!new File(data, "nbashowt.chd").isFile() || !new File(data, "entry_ram.bin").isFile()) return false;
        // A library built on a computer and copied to the folder: the engine takes it from there.
        if (new File(shared, "nbagame-" + Setup.abi() + ".so").isFile()) return true;
        return new File(getFilesDir(), "libnbagame.so").isFile() && new File(getFilesDir(), Setup.marker()).isFile();
    }

    private void startGame() {
        Intent game = new Intent(this, NBAShowtimeActivity.class);
        if (getIntent() != null && getIntent().getExtras() != null) game.putExtras(getIntent().getExtras());
        startActivity(game);
        finish();
        overridePendingTransition(0, 0);
    }

    // ---- the screen ----

    private int dp(float v) {
        return Math.round(TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v, getResources().getDisplayMetrics()));
    }

    private TextView text(float sp, int color) {
        TextView t = new TextView(this);
        t.setTextSize(TypedValue.COMPLEX_UNIT_SP, sp);
        t.setTextColor(color);
        return t;
    }

    private void buildScreen() {
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setPadding(dp(28), dp(20), dp(28), dp(16));
        root.setFitsSystemWindows(true);

        TextView title = text(26, 0xFFFFFFFF);
        title.setTypeface(Typeface.create("sans-serif-condensed", Typeface.BOLD_ITALIC));
        title.setText("NBA SHOWTIME");
        root.addView(title);

        message = text(15, 0xFFD5DAE3);
        message.setPadding(0, dp(8), 0, dp(12));
        root.addView(message);

        LinearLayout buttons = new LinearLayout(this);
        buttons.setOrientation(LinearLayout.HORIZONTAL);
        again = new Button(this);
        again.setText("Build again");
        again.setOnClickListener(v -> {
            String saved = getSharedPreferences(PREFS, MODE_PRIVATE).getString(KEY_ROM, null);
            if (saved != null) build(Uri.parse(saved));
        });
        buttons.addView(again);
        choose = new Button(this);
        choose.setOnClickListener(v -> pickRom());
        buttons.addView(choose);
        root.addView(buttons);

        bar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        bar.setMax(1000);
        root.addView(bar, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        status = text(15, 0xFFFFFFFF);
        status.setPadding(0, dp(6), 0, dp(6));
        root.addView(status);

        log = text(11, 0xFF8E97A8);
        log.setTypeface(Typeface.MONOSPACE);
        logScroll = new ScrollView(this);
        logScroll.addView(log);
        root.addView(logScroll, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1));

        root.setGravity(Gravity.START);
        setContentView(root);
    }

    /** The screen before a build, or after one that failed (with the reason). */
    private void showStart(String error) {
        working = false;
        getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        bar.setVisibility(View.GONE);
        status.setVisibility(error != null ? View.VISIBLE : View.GONE);
        status.setTextColor(0xFFFF8A7A);
        if (error != null) status.setText(error);

        File shared = sharedDir();
        if (shared == null) {
            message.setText("The device's storage is not available. Close the app and try again.");
            again.setVisibility(View.GONE);
            choose.setVisibility(View.GONE);
            return;
        }
        if (!zig().isFile()) {
            // An APK built without Zig (docs/android.md): the game files come from a computer.
            message.setText("This build of the app cannot build the game on the device.\n\n"
                    + "Build the game files on a computer with the launcher (Build for: Android) and copy what it makes "
                    + "(nbagame-" + Setup.abi() + ".so and the data folder) to:\n\n" + shared.getAbsolutePath());
            again.setVisibility(View.GONE);
            choose.setVisibility(View.GONE);
            return;
        }
        boolean rebuild = new File(getFilesDir(), "libnbagame.so").isFile();
        boolean haveSaved = getSharedPreferences(PREFS, MODE_PRIVATE).getString(KEY_ROM, null) != null;
        message.setText((rebuild
                ? "This version of the app needs the game built again from your ROM set. Your saves and settings stay.\n\n"
                : "To play, the app builds the game from your own NBA Showtime ROM set, on this device.\n\n")
                + "Choose the ROM set as one zip file: it holds nbashowt.zip (the BIOS and sound ROM) and nbashowt.chd "
                + "(NBA Showtime: NBA on NBC, version 2.0). The build takes a few minutes and about 1 GB of free storage. "
                + "Keep the app open until it is done.");
        again.setVisibility(haveSaved ? View.VISIBLE : View.GONE);
        choose.setVisibility(View.VISIBLE);
        choose.setText(haveSaved ? "Choose another file" : "Choose ROM set");
        (haveSaved ? again : choose).requestFocus();
    }

    private void pickRom() {
        Intent pick = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        pick.addCategory(Intent.CATEGORY_OPENABLE);
        pick.setType("*/*"); // file browsers disagree on what type a zip is
        pick.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION);
        try {
            startActivityForResult(pick, PICK_ROM);
        } catch (RuntimeException e) {
            showStart("This device has no file browser to choose the ROM set with.");
        }
    }

    @Override
    protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (request != PICK_ROM || result != RESULT_OK || data == null || data.getData() == null) return;
        Uri rom = data.getData();
        try { // so that "Build again" can read it after an update
            getContentResolver().takePersistableUriPermission(rom, Intent.FLAG_GRANT_READ_URI_PERMISSION);
        } catch (RuntimeException e) {
            // not every file browser offers that; the file is readable now
        }
        build(rom);
    }

    // ---- the build ----

    private void build(Uri rom) {
        if (working) return;
        working = true;
        ownStep = "Getting ready";
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        message.setText("Building the game from your ROM set. Keep the app open until it is done: it starts the game.");
        again.setVisibility(View.GONE);
        choose.setVisibility(View.GONE);
        bar.setVisibility(View.VISIBLE);
        bar.setIndeterminate(true);
        status.setVisibility(View.VISIBLE);
        status.setTextColor(0xFFFFFFFF);
        log.setText("");
        ui.post(this::refresh);
        new Thread(() -> {
            String error = run(rom);
            ui.post(() -> {
                refresh();
                if (error == null) {
                    getSharedPreferences(PREFS, MODE_PRIVATE).edit().putString(KEY_ROM, rom.toString()).apply();
                    working = false;
                    startGame();
                } else {
                    showStart(error);
                }
            });
        }, "setup").start();
    }

    /** Everything, on the build's thread. Returns null when the game is ready, else the reason. */
    private String run(Uri rom) {
        File shared = sharedDir();
        File work = new File(getCacheDir(), "setup");
        delete(work);
        ParcelFileDescriptor pfd = null;
        try {
            boolean haveDisk = new File(shared, "data/nbashowt.chd").isFile();
            long needed = haveDisk ? NEEDED_BYTES - (570L << 20) : NEEDED_BYTES;
            if (shared.getUsableSpace() < needed)
                return "Not enough free storage: the build needs about " + (needed >> 20) + " MB.";

            ownStep = "Unpacking the compiler";
            File zigLib = new File(work, "zig-lib");
            try (InputStream in = getAssets().open("zig-lib.zip")) {
                unzip(in, zigLib);
            }

            String path;
            pfd = getContentResolver().openFileDescriptor(rom, "r");
            if (pfd == null) return "The file cannot be opened.";
            if (seekable(pfd)) {
                path = "fd:" + pfd.getFd() + "/romset.zip";
            } else {
                // A file that only streams (some cloud folders): a zip is read from its end, so copy it first.
                ownStep = "Copying the ROM set";
                File copy = new File(work, "romset.zip");
                try (InputStream in = new ParcelFileDescriptor.AutoCloseInputStream(pfd);
                     OutputStream out = new FileOutputStream(copy)) {
                    copy(in, out);
                }
                pfd = null;
                path = copy.getAbsolutePath();
            }
            ownStep = null;
            return Setup.run(path, shared.getAbsolutePath(), getFilesDir().getAbsolutePath(), work.getAbsolutePath(),
                    zig().getAbsolutePath(), zigLib.getAbsolutePath());
        } catch (IOException | RuntimeException e) {
            return "The setup failed: " + e.getMessage();
        } finally {
            if (pfd != null) {
                try {
                    pfd.close();
                } catch (IOException e) {
                    // nothing to do about it
                }
            }
            delete(work);
        }
    }

    private static boolean seekable(ParcelFileDescriptor pfd) {
        try {
            Os.lseek(pfd.getFileDescriptor(), 0, OsConstants.SEEK_END);
            Os.lseek(pfd.getFileDescriptor(), 0, OsConstants.SEEK_SET);
            return true;
        } catch (ErrnoException e) {
            return false;
        }
    }

    private static void copy(InputStream in, OutputStream out) throws IOException {
        byte[] buf = new byte[1 << 16];
        for (int n; (n = in.read(buf)) > 0; ) out.write(buf, 0, n);
    }

    private static void unzip(InputStream zip, File into) throws IOException {
        String root = into.getCanonicalPath() + File.separator;
        try (ZipInputStream in = new ZipInputStream(zip)) {
            for (ZipEntry e; (e = in.getNextEntry()) != null; ) {
                File f = new File(into, e.getName());
                if (!f.getCanonicalPath().startsWith(root)) throw new IOException("bad entry " + e.getName());
                if (e.isDirectory()) {
                    f.mkdirs();
                    continue;
                }
                f.getParentFile().mkdirs();
                try (OutputStream out = new FileOutputStream(f)) {
                    copy(in, out);
                }
            }
        }
    }

    private static void delete(File f) {
        File[] inside = f.listFiles();
        if (inside != null) for (File c : inside) delete(c);
        f.delete();
    }

    /** Shows the build's progress, step and new log lines, five times a second while it runs. */
    private void refresh() {
        if (isFinishing() || isDestroyed()) return;
        String step = ownStep;
        if (step != null) {
            bar.setIndeterminate(true);
        } else {
            step = Setup.step();
            bar.setIndeterminate(false);
            bar.setProgress(Math.round(Setup.progress() * 1000));
            String lines = Setup.log();
            if (!lines.isEmpty()) {
                log.append(lines);
                if (log.length() > 40000) log.setText(log.getText().subSequence(log.length() - 20000, log.length()));
                logScroll.post(() -> logScroll.fullScroll(View.FOCUS_DOWN));
            }
        }
        if (working) {
            status.setText(step);
            ui.postDelayed(this::refresh, 200);
        }
    }

    @Override
    public void onBackPressed() {
        if (working) {
            // Stops after the files being compiled; the screen then shows the start again.
            ownStep = "Cancelling";
            Setup.cancel();
            return;
        }
        super.onBackPressed();
    }
}
