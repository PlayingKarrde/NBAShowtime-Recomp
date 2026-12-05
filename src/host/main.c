// NBA Showtime host program: runs the recompiled BIOS + game on the Vegas machine model, renders
// the Banshee output with OpenGL in an SDL3 window and plays the DCS2 sound board's audio.
//
// usage: nbashowtime [options]
//   --ram FILE     game entry RAM snapshot      (default data/entry_ram.bin, else work/dumps/entry_ram.bin)
//   --regs FILE    entry register JSON           (default data/entry_regs.json, else work/dumps/entry_regs.json)
//   --disk FILE    hard disk, .chd or raw image  (default data/nbashowt.chd, else work/nbashowt.img)
//   --sound FILE   DCS2 boot ROM (vegassio.bin)  (default data/vegassio.bin, else work/bios/vegassio.bin)
//   --game FILE    game library built by the launcher (default nbagame.so/.dll/.dylib next to the executable)
//   The data/ defaults are next to the executable, where the launcher puts them; the work/ ones
//   are the developer tree (run from the repository root).
//   --save-dir DIR where the game's saved data goes: nvram.bin (the battery-backed CMOS: audits,
//                  operator adjustments) and disk.bin (sectors the game wrote to its hard disk);
//                  default: next to settings.ini
//   --no-save      start from the boot snapshot's state every run and keep nothing
//   --scale S      render scale (x 512x384); default: follow the window size
//   --window WxH   initial window size           (default 1280x960)
//   --fullscreen   desktop fullscreen
//   --aspect A     render aspect ratio: auto (default: match the window, Hor+ widescreen up to
//                  32:9), or a fixed ratio such as 4:3, 16:9 or 21:9 (black bars around)
//   --vsync        present frames on the display's refresh (no tearing; best on 120 Hz+ displays,
//                  on a 60 Hz display a frame can wait almost a whole refresh)
//   --volume P     sound volume in percent (default 300; the board's output is quiet)
//   Window, aspect, scale, vsync and volume default to the saved settings (settings.ini, changed
//   from the in-game menu: Esc or L3+R3); options given here apply to this run only.
//   --no-sound     skip audio output
//   --unthrottled  run as fast as possible
//   --dump DIR     write rendered frames as PNG (with --dump-every N, --dump-start N); with
//                  NBA_DUMP_WINDOW=1 set, the window as shown instead (the online status overlay
//                  included, plus about one a second while held waiting for the other machines)
//   --frames N     quit after N frames; --hidden: no visible window (testing)
//   --record FILE  record the inputs of every vblank (with the clock, DIP switches and aspect
//                  ratio they need); --replay FILE plays one back instead of the controls. A
//                  replay matches only from the same saved data (use --no-save for both).
//   --hash-log FILE write machine state hashes per vblank (--hash-every N): two runs that
//                  diverge show where (see docs/netplay.md)
//   --clock T      fixed game clock starting at T (seconds since 1970, UTC); recordings set it
//   --host [PORT]  host an online game (UDP, default port 7650); --join HOST[:PORT] joins one,
//                  --join CODE joins by room code through the lobby server (--lobby HOST[:PORT],
//                  default port 7660, or online_lobby in settings.ini; "off" for none). With a
//                  lobby, the host also gets a room code, so nobody needs to forward a port.
//                  --guests N (host: machines to wait for, 1-3), --wait-start (host: a waiting
//                  room for up to 3 machines; Enter / A starts the game, what the menu does), --slot N (cabinet player
//                  slot wanted, 1-4), --players N (controllers on this machine that play),
//                  --delay N (input delay in vblanks; default from the ping), --name NAME,
//                  --public (host, with a lobby: list the room in the room browser, with NAME).
//                  --bring NAME[:PIN] brings one of your saved player records (repeat per
//                  local player); in the game it is entered with PIN 0000, and its new stats go
//                  back into your own save when you quit. An online game otherwise starts from
//                  the boot state with the host's operator adjustments, and saves nothing else.
#include <math.h>
#include <stdarg.h>
#if (defined(__linux__) && !defined(__ANDROID__)) || defined(__APPLE__)
#include <execinfo.h>
#endif
#ifdef __ANDROID__
#include <pthread.h>
#endif
#ifdef __APPLE__
#include <mach-o/dyld.h> /* _NSGetExecutablePath */
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <io.h>
#include <process.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h> /* WinMain on Windows, where the engine is a GUI program */

#ifdef _WIN32
/* The engine is built as a GUI program on Windows (no console window behind the game). Run from a
   terminal, it borrows that terminal's console so messages still show; redirected output is
   left alone. */
__declspec(dllimport) int __stdcall AttachConsole(unsigned long process_id);
static void attach_parent_console(void) {
  if (_fileno(stdout) >= 0 && _fileno(stderr) >= 0) return; /* already redirected */
  if (!AttachConsole((unsigned long)-1 /* ATTACH_PARENT_PROCESS */)) return;
  if (_fileno(stdout) < 0) freopen("CONOUT$", "w", stdout);
  if (_fileno(stderr) < 0) freopen("CONOUT$", "w", stderr);
}
#endif

#include "../../runtime/src/dcs2.h"
#include "../../runtime/src/ioasic.h"
#include "../../runtime/src/ide.h"
#include "../../runtime/src/nvram.h"
#include "../../runtime/src/raster_sw.h"
#include "../../runtime/src/widescreen.h"
#ifndef NBA_STATIC_GAME
#include "game_loader.h"
#endif
#include "gl_funcs.h"
#include "input.h"
#include "menu.h"
#include "recomp.h"
#include "renderer_gl.h"
#include "cmos_image.h"
#include "netplay.h"
#include "replay.h"
#include "../../runtime/src/statehash.h"
#include "settings.h"
#include "touch.h"
#include "vegas.h"

/* Exit codes, for launchers (RecompLauncher shows a message for each, see recomplauncher.json). */
enum {
  EXIT_OK = 0,
  EXIT_ERROR = 1,          /* anything else */
  EXIT_USAGE = 2,          /* a bad command-line option */
  EXIT_NO_GAME = 10,       /* the game library (nbagame) is missing: the game has not been built */
  EXIT_OLD_GAME = 11,      /* the game library is from another version: build it again */
  EXIT_NO_DATA = 12,       /* data/ is missing or damaged (boot snapshot, disk image, sound ROM) */
  EXIT_NO_GRAPHICS = 13,   /* no window or OpenGL 3.3 context */
};

static int started_by_launcher(void) {
  const char* v = getenv("RECOMPLAUNCHER");
  return v && !strcmp(v, "1");
}

/* Without a terminal to show them (a launcher, or a double-click on Windows), the messages go to
   logs/nbashowtime.log next to settings.ini; the run before is kept as previous.log. Messages
   already going somewhere on purpose (a terminal, or redirected to a file or pipe: `2> log.txt`)
   stay there, unless RecompLauncher started the game. */
#ifdef _WIN32
__declspec(dllimport) int __stdcall GetConsoleMode(void* console, unsigned long* mode);
__declspec(dllimport) unsigned long __stdcall GetFileType(void* file);
#endif
static void open_log_file(void) {
  if (!started_by_launcher()) {
#ifdef _WIN32
    /* a console (not _isatty, which is also true for NUL), a file or a pipe */
    unsigned long mode;
    if (_fileno(stderr) >= 0) {
      void* h = (void*)_get_osfhandle(_fileno(stderr));
      const unsigned long type = GetFileType(h);
      if (GetConsoleMode(h, &mode) || type == 1 /* FILE_TYPE_DISK */ || type == 3 /* FILE_TYPE_PIPE */) return;
    }
#else
    struct stat st;
    if (isatty(fileno(stderr)) || (fstat(fileno(stderr), &st) == 0 && (S_ISREG(st.st_mode) || S_ISFIFO(st.st_mode)))) return;
#endif
  }
  char dir[1300], path[1400], prev[1400];
  snprintf(dir, sizeof dir, "%slogs", settings_dir());
  SDL_CreateDirectory(dir);
  snprintf(path, sizeof path, "%s/nbashowtime.log", dir);
  snprintf(prev, sizeof prev, "%s/previous.log", dir);
  remove(prev);
  rename(path, prev);
  if (freopen(path, "w", stderr)) setvbuf(stderr, NULL, _IONBF, 0);
}

static struct {
  SDL_Window* window;
  SDL_GLContext gl;
  SDL_AudioStream* audio;
  int throttle, verbose, perf;
  /* vsync, the requested aspect ratio and render scale are in g_settings */
  float aspect;      /* render aspect ratio in use */
  int focused;       /* the window has keyboard focus (mute in background) */
  int menu_request;  /* open the menu at the next buffer swap */
  uint64_t menu_at;
  char disk_path[1300]; /* saved disk sectors ("" = not kept) */  /* NBA_MENU_AT=N: open the menu at swap N (with NBA_MENU_SCRIPT, see menu.c) */
  uint64_t frame; /* buffer swaps so far */
  int boot_ff;               /* running through the boot screen unseen (see boot_ff_begin) */
  uint64_t boot_ff_vblanks;
  const char* dump_dir;
  uint64_t dump_every, dump_start, max_frames;
  uint64_t wall_base_ns;
  double virt_base;
  uint8_t* readback;
  /* recordings (replay.c) */
  const char *record_path, *replay_path, *hash_path;
  uint64_t hash_every, vblank;
  int recording, replaying, have_dip;
  uint16_t dip;
  /* > 0: the game's visibility tests (widescreen.c) use this aspect ratio instead of the view's.
     Those patches change how much work the game does, so runs that must stay identical
     (recordings, netplay) fix it, while each player's view can still be any ratio up to it. */
  float cull_aspect;
  /* online play (netplay.c) */
  int online;
  NetConfig net;
  char net_status[160];
  int net_connecting;     /* in netplay_start: before the game runs */
  uint64_t browse_build;  /* the build hash an online game from here uses (room browser) */
  int net_was_active;     /* to notice the connection dropping */
  uint64_t net_lost_ns;   /* when it dropped: "Connection lost" banner for a while */
  uint64_t net_present_ns; /* net_pump's last re-present */
  int room_pad;           /* the waiting room shows gamepad buttons (the last input was a pad) */
  char room_toast[64];
  uint64_t room_toast_ns;
  int dump_window;        /* NBA_DUMP_WINDOW (tests): --dump writes the window, overlay included */
  /* records brought online (--bring): where they came from in our own save, and where they are
     in the session's image */
  int nbring;
  const char* bring[4];
  int bring_from[4], bring_session[4];
  uint8_t bring_rec[4][CMOS_RECORD_SIZE];
  uint8_t own_img[CMOS_IMAGE_SIZE];
  char own_disk[1300];
} H;

/* ---- aspect ratio ---- */
#define ASPECT_MIN (4.0f / 3.0f)
#define ASPECT_MAX (32.0f / 9.0f)
static const struct { float aspect; const char* name; } k_aspects[] = {
    {0.0f, "Auto"}, {4.0f / 3.0f, "4:3"}, {16.0f / 10.0f, "16:10"}, {16.0f / 9.0f, "16:9"}, {21.0f / 9.0f, "21:9"}, {32.0f / 9.0f, "32:9"},
};
enum { N_ASPECTS = sizeof k_aspects / sizeof k_aspects[0] };

static float clamp_aspect(float a) { return a < ASPECT_MIN ? ASPECT_MIN : a > ASPECT_MAX ? ASPECT_MAX : a; }

static void aspect_name(float a, char* out, size_t n) {
  for (int i = 1; i < N_ASPECTS; ++i)
    if (fabsf(a - k_aspects[i].aspect) < 0.01f) { snprintf(out, n, "%s", k_aspects[i].name); return; }
  snprintf(out, n, "%.2f:1", a);
}

/* The render aspect ratio and scale wanted for the window's current size. */
static void wanted_view(float* aspect, float* scale) {
  int ww, wh;
  SDL_GetWindowSizeInPixels(H.window, &ww, &wh);
  if (ww < 1) ww = 1;
  if (wh < 1) wh = 1;
  /* Widescreen is the game's (its patches, widescreen.c); the operator menu shows at 4:3. */
  const int in_game = !recomp_program_count || recomp_program() == &recomp_programs[0];
  const float a = in_game ? clamp_aspect(g_settings.aspect > 0 ? g_settings.aspect : (float)ww / wh) : 4.0f / 3.0f;
  *aspect = a;
  /* render at the displayed size: the window height, or less when bars go above and below */
  const float shown_h = ww < wh * a ? ww / a : (float)wh;
  *scale = g_settings.render_scale > 0 ? g_settings.render_scale : (shown_h / 384.0f < 1.0f ? 1.0f : shown_h / 384.0f);
}

static void update_title(float aspect) {
  char cur[32], title[256];
  aspect_name(aspect, cur, sizeof cur);
  if (H.net_status[0]) {
    char st[160];
    snprintf(st, sizeof st, "%s", H.net_status);
    for (char* c = st; (c = strchr(c, '\n')) != NULL;) *c = ' ';
    snprintf(title, sizeof title, "NBA Showtime  [%s]", st);
  }
  else if (netplay_active()) snprintf(title, sizeof title, "NBA Showtime  [%s]  Esc: menu", netplay_summary());
  else if (g_settings.aspect > 0) snprintf(title, sizeof title, "NBA Showtime  [%s]  Esc: menu", cur);
  else snprintf(title, sizeof title, "NBA Showtime  [Auto: %s]  Esc: menu", cur);
  SDL_SetWindowTitle(H.window, title);
}

static float cull_aspect(void) { return H.cull_aspect > 0 ? H.cull_aspect : H.aspect; }

/* Follow the window (auto aspect, render scale) and the F2 choice; between frames only. */
static void apply_view(void) {
  float a, sc;
  wanted_view(&a, &sc);
  const int aspect_changed = a != H.aspect;
  if (renderer_gl_set_view(sc, a) || aspect_changed) {
    H.aspect = a;
    widescreen_patch(cull_aspect());
    free(H.readback); /* --dump: the frame size changed */
    H.readback = NULL;
    if (aspect_changed) update_title(a);
  }
}

static void cycle_aspect(void) {
  int cur = 0;
  for (int i = 0; i < N_ASPECTS; ++i)
    if (g_settings.aspect == k_aspects[i].aspect) cur = i;
  g_settings.aspect = k_aspects[(cur + 1) % N_ASPECTS].aspect;
  settings_touched(SET_ASPECT);
  settings_save();
  float a, sc;
  wanted_view(&a, &sc);
  update_title(a); /* the view itself follows at the next frame (apply_view) */
  char name[32];
  aspect_name(a, name, sizeof name);
  fprintf(stderr, "aspect ratio: %s%s%s\n", g_settings.aspect > 0 ? "" : "Auto (", name, g_settings.aspect > 0 ? "" : ")");
}

/* ---- settings ---- */
static void apply_gain(void) {
  if (!H.audio) return;
  const int muted = g_settings.mute_unfocused && !H.focused;
  SDL_SetAudioStreamGain(H.audio, muted ? 0.0f : settings_gain(g_settings.volume));
}

static void apply_vsync(void) {
  if (g_settings.vsync && !SDL_GL_SetSwapInterval(1)) {
    fprintf(stderr, "vsync: %s\n", SDL_GetError());
    g_settings.vsync = 0;
  }
  if (!g_settings.vsync) SDL_GL_SetSwapInterval(0); /* paced by the emulated vblank instead */
}

static void apply_fullscreen(void) {
  const int fs = (SDL_GetWindowFlags(H.window) & SDL_WINDOW_FULLSCREEN) != 0;
  if (fs != g_settings.fullscreen) SDL_SetWindowFullscreen(H.window, g_settings.fullscreen);
}

/* ---- runtime hooks ---- */
static void quiet_log(const char* fmt, ...) {
  if (!H.verbose) return;
  va_list ap;
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  fputc('\n', stderr);
}

static void save_game_data(void) {
  nvram_save();
  if (H.disk_path[0]) ide_overlay_save(H.disk_path);
}

#ifdef __ANDROID__
/* Android can end an app that has left the screen at any time, without telling it: save then. */
static bool SDLCALL android_lifecycle(void* user, SDL_Event* e) {
  (void)user;
  if (e->type == SDL_EVENT_DID_ENTER_BACKGROUND) {
    save_game_data();
    touch_reset(); /* fingers lifted from now on are not ours to see */
  }
  return true;
}
#endif

/* Online: copy the session's updated records back into our own save, with their real PINs. */
static void bring_back(void) {
  if (!H.nbring || !H.online) return; /* --bring only means something online */
  if (H.verbose) /* did the game pick the records up? (its CMOS copy in RAM) */
    for (int k = 0; k < H.nbring; ++k) {
      const int s = H.bring_session[k];
      const int in_ram = s >= 0 && !memcmp(recomp_rdram + 0x2C508 /* CMOS_SHADOW */ + 0xFDC + s * 80, H.bring_rec[k], 6);
      fprintf(stderr, "online: record %.6s: session slot %d, %s in the game's CMOS copy\n", (const char*)H.bring_rec[k], s,
              in_ram ? "present" : "NOT");
    }
  static uint8_t img[CMOS_IMAGE_SIZE];
  if (cmos_read_disk(img) != 0) return;
  int changed = 0;
  for (int k = 0; k < H.nbring; ++k) {
    if (H.bring_from[k] < 0 || H.bring_session[k] < 0) continue;
    uint8_t rec[CMOS_RECORD_SIZE];
    cmos_get_record(img, H.bring_session[k], rec);
    if (memcmp(rec, H.bring_rec[k], 6) != 0) continue; /* not ours any more */
    memcpy(rec + 6, H.bring_rec[k] + 6, 4);              /* the real PIN */
    if (!memcmp(rec, H.bring_rec[k], CMOS_RECORD_SIZE)) continue;
    cmos_set_record(H.own_img, H.bring_from[k], rec);
    changed = 1;
  }
  H.nbring = 0;
  if (changed) {
    if (cmos_write_saved(H.own_disk, H.own_img) == 0) fprintf(stderr, "online: your player records were updated in %s\n", H.own_disk);
    else fprintf(stderr, "online: could not update your player records in %s\n", H.own_disk);
  }
}

static void audio_summary(void);
static void quit(int code) {
  bring_back();
  netplay_stop();
  replay_close();
  save_game_data();
  audio_summary();
  if (H.audio) SDL_DestroyAudioStream(H.audio);
  if (H.gl) SDL_GL_DestroyContext(H.gl);
  if (H.window) SDL_DestroyWindow(H.window);
  SDL_Quit();
  exit(code);
}

void recomp_syscall(RecompContext* ctx, uint32_t code, uint32_t pc) {
  (void)pc;
  if (code == 23) { /* exit() */
    fprintf(stderr, "game called exit(%d)\n", (int)(int32_t)ctx->r[4]);
    quit(1);
  }
  if (!recomp_bios_syscall(ctx, code)) fprintf(stderr, "syscall %u has no BIOS handler\n", code);
  vegas_poll_interrupts(ctx);
}
void recomp_break(RecompContext* ctx, uint32_t code, uint32_t pc) {
  fprintf(stderr, "BREAK %u at %08X (ra %08X)\n", code, pc, (uint32_t)ctx->r[31]);
  quit(2);
}
void recomp_trap(RecompContext* ctx, uint32_t pc) {
  fprintf(stderr, "TRAP at %08X (ra %08X)\n", pc, (uint32_t)ctx->r[31]);
  quit(2);
}
void recomp_unhandled(RecompContext* ctx, uint32_t pc, const char* what) {
  fprintf(stderr, "unhandled %s at %08X (ra %08X)\n", what, pc, (uint32_t)ctx->r[31]);
  quit(3);
}
#ifdef RECOMP_TRACE_CALLS
void recomp_break_hit(RecompContext* ctx, uint32_t addr) { (void)ctx; (void)addr; }
void recomp_watch_hit(RecompContext* ctx, uint32_t addr, uint32_t value) { (void)ctx; (void)addr; (void)value; }
#endif

/* ---- audio ----
   The board's samples come at the emulated clock's pace, which follows the host's wall clock,
   while the sound card plays on its own crystal: the two never quite agree, so a queue left to
   itself either grows without end or runs dry, and a frame that runs long (a driver hitch, a slow
   host) drains it. The queue is therefore kept near audio_buffer_ms by playing up to 0.5% faster
   or slower (8 cents: not audible), with no samples dropped. Only when it does run dry (a stall
   longer than the buffer) is it refilled with silence up to the target at once, and only a queue
   far above the target (which pacing should never let happen) still drops incoming samples. */
#define AUDIO_MAX_SKEW 0.005

static struct {
  int rate;         /* frames per second the stream was opened with */
  int started;      /* the device is playing (it waits for the first target's worth) */
  double level_ms;  /* smoothed queue level */
  double ratio;     /* playback speed set on the stream */
  SDL_AtomicInt starved, starved_bytes; /* from the audio thread: pulls the queue could not fill */
  /* totals for the session; --perf reports the change since its last report */
  uint64_t underruns, short_bytes, refills, refill_bytes, dropped_bytes, idle;
  double last_virt; /* game time at the previous pump */
  double qmin, qmax, qsum, rmin, rmax;
  int qn;
  /* --perf: sum of squares and peak of the samples played */
  double sq;
  uint64_t n;
  int peak;
} A = {.ratio = 1.0};

static double audio_bytes_per_ms(void) { return A.rate * 4 / 1000.0; }

/* Audio thread, every time the device pulls from the stream: additional_amount is what the
   stream could not provide. Starvation before the device starts is impossible (it is paused). */
static void SDLCALL audio_pulled(void* user, SDL_AudioStream* st, int additional_amount, int total_amount) {
  (void)user, (void)st, (void)total_amount;
  if (additional_amount > 0) {
    SDL_AddAtomicInt(&A.starved, 1);
    SDL_AddAtomicInt(&A.starved_bytes, additional_amount);
  }
}

/* Start over (boot, after the menu): wait for a full buffer again. */
static void audio_restart(void) {
  if (!H.audio) return;
  SDL_PauseAudioStreamDevice(H.audio);
  SDL_ClearAudioStream(H.audio);
  A.started = 0;
  A.level_ms = 0;
  A.ratio = 1.0;
  SDL_SetAudioStreamFrequencyRatio(H.audio, 1.0f);
  SDL_SetAtomicInt(&A.starved, 0);
  SDL_SetAtomicInt(&A.starved_bytes, 0);
}

static void pump_audio(void) {
  int16_t buf[4096 * 2];
  int n;
  uint64_t produced = 0;
  const double per_ms = audio_bytes_per_ms();
  const double target = g_settings.audio_buffer_ms;
  const int max_queued = (int)(per_ms * (target * 3 + 100));
  while ((n = dcs2_audio_read(buf, 4096)) > 0) {
    if (H.perf)
      for (int i = 0; i < n * 2; ++i) {
        const int v = buf[i];
        A.sq += (double)v * v;
        if (abs(v) > A.peak) A.peak = abs(v);
      }
    A.n += (uint64_t)n * 2;
    produced += (uint64_t)n;
    if (!H.audio || H.boot_ff) continue;
    if (SDL_GetAudioStreamQueued(H.audio) < max_queued) SDL_PutAudioStreamData(H.audio, buf, n * 4);
    else A.dropped_bytes += (uint64_t)n * 4;
  }
  if (!H.audio || H.boot_ff) return;

  int starved = SDL_SetAtomicInt(&A.starved, 0);
  const int short_bytes = SDL_SetAtomicInt(&A.starved_bytes, 0);
  /* The board itself goes quiet at times (while its program is loaded at boot): running dry
     then is not the host's doing, so only starvation while it kept its rate counts. */
  const double virt = g_vegas.cop0.cycles / 125e6;
  const double expected = (virt - A.last_virt) * A.rate;
  A.last_virt = virt;
  const int board_idle = produced < expected / 2;
  if (starved && board_idle) A.idle += starved;
  else {
    A.underruns += starved;
    A.short_bytes += short_bytes;
  }
  int queued = SDL_GetAudioStreamQueued(H.audio);
  if (!A.started) {
    if (queued < per_ms * target) return;
    A.started = 1;
    A.level_ms = queued / per_ms;
    SDL_ResumeAudioStreamDevice(H.audio);
  }
  else if (starved && queued < per_ms * target / 2) {
    /* ran dry: there is a gap already, so make it one gap and get the full margin back now
       instead of over the many seconds the speed adjustment would take */
    static const int16_t silence[1024 * 2];
    int pad = ((int)(per_ms * target) - queued) & ~3;
    A.refills++;
    A.refill_bytes += pad;
    while (pad > 0) {
      const int k = pad < (int)sizeof silence ? pad : (int)sizeof silence;
      SDL_PutAudioStreamData(H.audio, silence, k);
      pad -= k;
    }
    queued = SDL_GetAudioStreamQueued(H.audio);
    A.level_ms = queued / per_ms;
  }

  /* the level jumps by a vblank's worth here and by a device period on the other side: follow
     its average over about a third of a second */
  const double q = queued / per_ms;
  A.level_ms += 0.05 * (q - A.level_ms);
  double r = 1.0 + AUDIO_MAX_SKEW * (A.level_ms - target) / target;
  r = SDL_clamp(r, 1.0 - AUDIO_MAX_SKEW, 1.0 + AUDIO_MAX_SKEW);
  if (fabs(r - A.ratio) > 1e-5) {
    A.ratio = r;
    SDL_SetAudioStreamFrequencyRatio(H.audio, (float)r);
  }
  if (!A.qn || q < A.qmin) A.qmin = q;
  if (!A.qn || q > A.qmax) A.qmax = q;
  if (!A.qn || A.ratio < A.rmin) A.rmin = A.ratio;
  if (!A.qn || A.ratio > A.rmax) A.rmax = A.ratio;
  A.qsum += q;
  A.qn++;
}

/* --perf: the queue since the last report. */
static void audio_perf_report(void) {
  static uint64_t lu, ls, lr, lrb, ld;
  const double per_ms = audio_bytes_per_ms();
  fprintf(stderr, "[perf]   audio: rms %.0f, peak %d; queue %.0f/%.0f/%.0f ms min/avg/max (target %d), speed %.4f-%.4f\n",
          A.n ? sqrt(A.sq / A.n) : 0.0, A.peak, A.qmin, A.qn ? A.qsum / A.qn : 0.0, A.qmax, g_settings.audio_buffer_ms,
          A.rmin, A.rmax);
  if (A.underruns != lu || A.refills != lr || A.dropped_bytes != ld)
    fprintf(stderr, "[perf]   audio: %llu underruns (%.0f ms short), %llu refills (%.0f ms silence), %.0f ms dropped\n",
            (unsigned long long)(A.underruns - lu), (A.short_bytes - ls) / per_ms, (unsigned long long)(A.refills - lr),
            (A.refill_bytes - lrb) / per_ms, (A.dropped_bytes - ld) / per_ms);
  lu = A.underruns, ls = A.short_bytes, lr = A.refills, lrb = A.refill_bytes, ld = A.dropped_bytes;
  A.sq = 0, A.n = 0, A.peak = 0, A.qn = 0, A.qsum = 0;
}

/* At exit, whether or not --perf was given: enough to tell from a log what went wrong. */
static void audio_summary(void) {
  if (!H.audio || !A.started) return;
  const double per_ms = audio_bytes_per_ms();
  fprintf(stderr, "audio: %llu underruns (%.0f ms short), %llu while the board was quiet, %llu refills, %.0f ms dropped; "
          "buffer %d ms, speed %.4f\n",
          (unsigned long long)A.underruns, A.short_bytes / per_ms, (unsigned long long)A.idle, (unsigned long long)A.refills,
          A.dropped_bytes / per_ms, g_settings.audio_buffer_ms, A.ratio);
}

/* The waiting room (while connecting): copy the room code (or address) to the clipboard. */
static void room_copy(void) {
  NetWaitView v;
  if (!netplay_wait_view(&v)) return;
  const char* what = v.code[0] ? v.code : v.address;
  if (!what[0] || !strncmp(what, "port ", 5)) return;
  SDL_SetClipboardText(what);
  snprintf(H.room_toast, sizeof H.room_toast, "%s copied", v.code[0] ? "Room code" : "Address");
  H.room_toast_ns = SDL_GetTicksNS();
}

static void room_event(const SDL_Event* e) {
  if (e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat) {
    H.room_pad = 0;
    if ((e->key.key == SDLK_RETURN || e->key.key == SDLK_KP_ENTER) && !(e->key.mod & SDL_KMOD_ALT)) netplay_request_start();
    if (e->key.key == SDLK_C) room_copy();
  } else if (e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
    H.room_pad = 1;
    switch (e->gbutton.button) {
      case SDL_GAMEPAD_BUTTON_SOUTH:
      case SDL_GAMEPAD_BUTTON_START: netplay_request_start(); break;
      case SDL_GAMEPAD_BUTTON_NORTH: room_copy(); break;
      case SDL_GAMEPAD_BUTTON_EAST: H.menu_request = 1; break; /* leave */
      default: break;
    }
  }
}

/* ---- per frame (called from the game's buffer swap) ---- */
static void handle_events(void) {
  SDL_Event e;
  while (SDL_PollEvent(&e)) {
    input_event(&e);
    if (H.net_connecting) room_event(&e);
    switch (e.type) {
      case SDL_EVENT_QUIT: quit(0); break;
      case SDL_EVENT_KEY_DOWN:
        if (e.key.key == SDLK_F11 || (e.key.key == SDLK_RETURN && (e.key.mod & SDL_KMOD_ALT))) {
          g_settings.fullscreen = !((SDL_GetWindowFlags(H.window) & SDL_WINDOW_FULLSCREEN) != 0);
          settings_touched(SET_FULLSCREEN);
          apply_fullscreen();
          settings_save();
        }
        if (e.key.key == SDLK_F2) cycle_aspect();
        /* not a repeat: a held Esc that just closed the menu must not reopen it */
        if ((e.key.key == SDLK_ESCAPE || e.key.key == SDLK_AC_BACK) && !e.key.repeat) H.menu_request = 1;
        break;
      case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        if (e.gbutton.button == SDL_GAMEPAD_BUTTON_LEFT_STICK || e.gbutton.button == SDL_GAMEPAD_BUTTON_RIGHT_STICK) {
          /* L3 + R3 together open the menu */
          SDL_Gamepad* g = SDL_GetGamepadFromID(e.gbutton.which);
          if (g && SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_LEFT_STICK) && SDL_GetGamepadButton(g, SDL_GAMEPAD_BUTTON_RIGHT_STICK))
            H.menu_request = 1;
        }
        break;
      case SDL_EVENT_WINDOW_FOCUS_GAINED:
      case SDL_EVENT_WINDOW_FOCUS_LOST:
        H.focused = e.type == SDL_EVENT_WINDOW_FOCUS_GAINED;
        apply_gain();
        break;
      case SDL_EVENT_WINDOW_ENTER_FULLSCREEN:
      case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN:
        g_settings.fullscreen = e.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN;
        break;
      default: break;
    }
  }
  if (touch_take_menu()) H.menu_request = 1; /* the on-screen Menu button */
}

/* Keep game time in step with wall time: the arcade's 57 Hz. This is the only clock; with
   --vsync the swap also waits for the display's next refresh, which only delays a frame by up to
   one refresh (pacing then sleeps less). Vsync is not used as the clock because what drivers do
   with swap intervals varies (on Wayland an interval of 2 is ignored, the reported refresh rate
   can differ from the real one), and two clocks fighting hold frames for extra refreshes. */
static double g_pace_sleep_ms; /* --perf */

static void pace(void) {
  /* online: time spent waiting for the others' inputs moves our clock back. This machine was
     ahead of them; catching up would put it ahead again, so it waits again, every few frames */
  H.wall_base_ns += netplay_take_wait();
  const double virt = g_vegas.cop0.cycles / 125e6;
  const uint64_t now = SDL_GetTicksNS();
  const double wall = (now - H.wall_base_ns) / 1e9;
  const double ahead = (virt - H.virt_base) - wall;
  if (ahead > 0) {
    /* online: keep handling the others' packets while we wait for the next frame */
    if (netplay_active()) netplay_sleep_until(now + (uint64_t)(ahead * 1e9));
    else SDL_DelayPrecise((uint64_t)(ahead * 1e9));
    g_pace_sleep_ms += ahead * 1e3;
  }
  else if (ahead < -0.25) { /* fell behind (loading, slow host): don't try to catch up */
    H.wall_base_ns = now;
    H.virt_base = virt;
  }
}

static uint64_t g_frame_done_ns; /* --perf: end of the previous present */
static double g_emu_worst, g_present_worst;

/* Where the rendered image goes in the window: its aspect ratio kept, black bars around. */
static void frame_rect(int ww, int wh, int* dx, int* dy, int* dw, int* dh) {
  int rw, rh;
  renderer_gl_size(&rw, &rh);
  const float ra = (float)rw / rh;
  *dw = ww, *dh = wh, *dx = 0, *dy = 0;
  if (ww > wh * ra) { *dw = (int)lroundf(wh * ra); *dx = (ww - *dw) / 2; }
  else { *dh = (int)lroundf(ww / ra); *dy = (wh - *dh) / 2; }
}

/* ---- the in-game menu: runs inside the buffer swap, the game is paused meanwhile ---- */
static void menu_present(int ww, int wh, float rect[4]) {
  int dx, dy, dw, dh;
  frame_rect(ww, wh, &dx, &dy, &dw, &dh);
  renderer_gl_present(ww, wh, dx, dy, dw, dh, g_settings.sharp_scaling);
  rect[0] = (float)dx, rect[1] = (float)dy, rect[2] = (float)dw, rect[3] = (float)dh;
}

static unsigned menu_frame_texture(int* w, int* h) {
  renderer_gl_size(w, h);
  return renderer_gl_display_texture();
}

static void menu_apply(unsigned what) {
  if (what & APPLY_DISPLAY) apply_fullscreen();
  if (what & APPLY_VSYNC) apply_vsync();
  if (what & APPLY_AUDIO) apply_gain();
  if (what & APPLY_VIEW) { /* the renderer follows when the game runs again (apply_view) */
    float a, sc;
    wanted_view(&a, &sc);
    update_title(a);
  }
}

static void menu_quit(void) { quit(0); }

/* Start the program again with the same arguments (the DIP switches are read at boot). */
static char** g_argv;

/* The online options (see the top of this file) and whether each takes a value. */
static int online_arg(const char* a, const char* next) {
  if (!strcmp(a, "--host")) return next && next[0] >= '0' && next[0] <= '9' ? 2 : 1;
  static const char* const flags[] = {"--wait-start", "--public"};
  for (size_t i = 0; i < sizeof flags / sizeof flags[0]; ++i)
    if (!strcmp(a, flags[i])) return 1;
  static const char* const with_value[] = {"--join", "--guests", "--slot", "--players", "--delay", "--name", "--bring"};
  for (size_t i = 0; i < sizeof with_value / sizeof with_value[0]; ++i)
    if (!strcmp(a, with_value[i])) return next ? 2 : 1;
  return 0;
}

#ifdef _WIN32
/* _execv joins the arguments with spaces: quote the ones that need it. */
static char* win_quote(const char* a) {
  if (a[0] && !strpbrk(a, " \t\"")) return (char*)a;
  char* q = malloc(strlen(a) * 2 + 3);
  char* o = q;
  *o++ = '"';
  for (const char* p = a; *p; ++p) {
    if (*p == '"') *o++ = '\\';
    *o++ = *p;
  }
  if (o[-1] == '\\') *o++ = '\\';
  *o++ = '"';
  *o = 0;
  return q;
}
#endif

/* Start the program again with its arguments, minus any online ones, plus `extra` (NULL-ended).
   Everything quit() does first: records back to our save, goodbye to the other machines. */
static void restart_with(const char* const* extra) {
  int n = 0, nextra = 0;
  while (g_argv[n]) ++n;
  while (extra && extra[nextra]) ++nextra;
  char** av = calloc((size_t)(n + nextra + 1), sizeof *av);
  int m = 0;
  av[m++] = g_argv[0];
  for (int i = 1; i < n; ++i) {
    const int k = online_arg(g_argv[i], g_argv[i + 1]);
    if (k) { i += k - 1; continue; }
    av[m++] = g_argv[i];
  }
  for (int i = 0; i < nextra; ++i) av[m++] = (char*)extra[i];
  av[m] = NULL;
  if (H.verbose) {
    fprintf(stderr, "restarting:");
    for (int i = 0; i < m; ++i) {
      const int pin = i > 0 && !strcmp(av[i - 1], "--bring") && strchr(av[i], ':');
      if (pin) fprintf(stderr, " %.*s:****", (int)(strchr(av[i], ':') - av[i]), av[i]);
      else fprintf(stderr, " %s", av[i]);
    }
    fprintf(stderr, "\n");
  }
  bring_back();
  netplay_stop();
  replay_close();
  save_game_data();
  audio_summary();
  if (H.audio) SDL_DestroyAudioStream(H.audio);
  if (H.gl) SDL_GL_DestroyContext(H.gl);
  if (H.window) SDL_DestroyWindow(H.window);
  SDL_Quit();
  fflush(NULL);
#if defined(_WIN32)
  for (int i = 0; i < m; ++i) av[i] = win_quote(av[i]);
  _execv(g_argv[0], (const char* const*)av);
#elif defined(__ANDROID__)
  /* An app cannot start itself again: close, and the next start picks the settings up. */
  fprintf(stderr, "closing; start the game again\n");
  exit(0);
#elif defined(__linux__)
  execv("/proc/self/exe", av);
#elif defined(__APPLE__)
  {
    char self[4096];
    uint32_t size = sizeof self;
    execv(_NSGetExecutablePath(self, &size) == 0 ? self : g_argv[0], av);
  }
#else
  execv(g_argv[0], av);
#endif
  fprintf(stderr, "restart failed; start the game again\n");
  exit(1);
}

static void menu_restart(void) {
  if (netplay_active()) { fprintf(stderr, "online: the change applies after this game\n"); return; }
  restart_with(NULL); /* a game that was online and dropped restarts offline */
}

/* The menu's Online page: restart hosting / joining with the online settings, or offline. */
static void menu_online(int what) {
  static char port[16], slot[8], delay[8], bring[24];
  const char* av[24];
  int n = 0;
  if (what == MENU_ONLINE_HOST) {
    snprintf(port, sizeof port, "%d", g_settings.net_port);
    av[n++] = "--host", av[n++] = port, av[n++] = "--wait-start"; /* the waiting room: Enter starts */
    if (g_settings.net_public) av[n++] = "--public";
  } else if (what == MENU_ONLINE_JOIN) {
    av[n++] = "--join", av[n++] = g_settings.net_address;
  }
  if (what != MENU_ONLINE_LEAVE) {
    av[n++] = "--name", av[n++] = g_settings.net_name[0] ? g_settings.net_name : "Player";
    if (g_settings.net_slot) { snprintf(slot, sizeof slot, "%d", g_settings.net_slot); av[n++] = "--slot", av[n++] = slot; }
    if (g_settings.net_delay) { snprintf(delay, sizeof delay, "%d", g_settings.net_delay); av[n++] = "--delay", av[n++] = delay; }
    if (g_settings.net_bring[0]) {
      if (g_settings.net_pin[0]) snprintf(bring, sizeof bring, "%s:%s", g_settings.net_bring, g_settings.net_pin);
      else snprintf(bring, sizeof bring, "%s", g_settings.net_bring);
      av[n++] = "--bring", av[n++] = bring;
    }
  }
  av[n] = NULL;
  restart_with(av);
}

static const char* menu_online_summary(void) { return netplay_summary(); }
static uint64_t menu_online_build(void) { return H.browse_build; }

/* Online, the menu pauses everyone: keep answering the other machines meanwhile. */
static void net_check_lost(void);
static void menu_idle(int open) {
  netplay_idle(open);
  net_check_lost();
}

static void run_menu(void) {
  H.menu_request = 0;
  if (H.audio) SDL_PauseAudioStreamDevice(H.audio);
  const MenuHost host = {H.window, menu_present, menu_frame_texture, menu_apply, menu_quit, menu_restart, menu_idle, menu_online,
                         menu_online_summary, menu_online_build};
  if (menu_run(&host) != 0) fprintf(stderr, "the menu is unavailable (see above)\n");
  touch_reset(); /* the menu took the events: a finger lifted in there would stay down here */
  audio_restart(); /* resumes once a full buffer is queued again */
  /* game time continues from here: no catching up on the time spent paused */
  H.wall_base_ns = SDL_GetTicksNS();
  H.virt_base = g_vegas.cop0.cycles / 125e6;
  g_frame_done_ns = 0;
}

/* ---- online status over the game ---- */
#define NET_LOST_BANNER_NS 5000000000ull

/* Netplay went offline by itself (the others left or stopped answering). */
static void net_check_lost(void) {
  const int active = netplay_active();
  if (H.net_was_active && !active && !H.net_connecting) {
    H.net_lost_ns = SDL_GetTicksNS();
    if (H.window) update_title(H.aspect);
  }
  H.net_was_active = active;
}

static void draw_net_overlay(int ww, int wh) {
  NetWaitView v;
  if (H.net_connecting && netplay_wait_view(&v)) {
    const int toast = H.room_toast_ns && SDL_GetTicksNS() - H.room_toast_ns < 2000000000ull;
    menu_draw_room(ww, wh, &v, H.room_pad, toast ? H.room_toast : NULL);
    return;
  }
  const char *banner = NULL, *hint = NULL, *corner = NULL;
  if (H.net_status[0]) {
    banner = H.net_status;
    hint = H.net_connecting ? "Cancel" : ""; /* a hint: the game is held */
  } else if (H.net_lost_ns && SDL_GetTicksNS() - H.net_lost_ns < NET_LOST_BANNER_NS) {
    banner = "Connection lost: playing offline";
  } else if (netplay_active() && g_settings.net_show_info) {
    corner = netplay_summary();
  }
  if (banner || corner) menu_draw_overlay(ww, wh, banner, hint, corner);
}

/* NBA_DUMP_WINDOW (tests): write the window as shown, before the swap. */
static void dump_window(const char* path, int ww, int wh) {
  uint8_t* px = malloc((size_t)ww * wh * 4);
  uint8_t* flip = malloc((size_t)ww * wh * 4);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  glReadPixels(0, 0, ww, wh, GL_RGBA, GL_UNSIGNED_BYTE, px);
  for (int y = 0; y < wh; ++y) memcpy(flip + (size_t)y * ww * 4, px + (size_t)(wh - 1 - y) * ww * 4, (size_t)ww * 4);
  raster_sw_write_png(path, flip, ww, wh);
  fprintf(stderr, "[frame] %s\n", path);
  free(px);
  free(flip);
}

static void on_frame(void* user, uint64_t frame) {
  (void)user;
  const uint64_t t_emu_end = SDL_GetTicksNS();
  if (H.perf && g_frame_done_ns) {
    const double e = (t_emu_end - g_frame_done_ns) / 1e6;
    if (e > g_emu_worst) g_emu_worst = e;
  }
  const int dump = H.dump_dir && frame >= H.dump_start && (frame - H.dump_start) % H.dump_every == 0;
  if (!H.boot_ff) { /* nothing is shown while skipping the boot screen */
    int ww, wh, dx, dy, dw, dh;
    SDL_GetWindowSizeInPixels(H.window, &ww, &wh);
    frame_rect(ww, wh, &dx, &dy, &dw, &dh);
    renderer_gl_present(ww, wh, dx, dy, dw, dh, g_settings.sharp_scaling);
    draw_net_overlay(ww, wh);
    if (!H.net_connecting) touch_draw(H.window); /* the on-screen controls, when in use */
    if (dump && H.dump_window) {
      char path[1024];
      snprintf(path, sizeof path, "%s/win_%06llu.png", H.dump_dir, (unsigned long long)frame);
      dump_window(path, ww, wh);
    }
    SDL_GL_SwapWindow(H.window);
    if (g_settings.vsync) glFinish(); /* wait for this vblank here: don't let the driver queue frames (latency) */
  }
  g_frame_done_ns = SDL_GetTicksNS();
  if (H.perf && (g_frame_done_ns - t_emu_end) / 1e6 > g_present_worst) g_present_worst = (g_frame_done_ns - t_emu_end) / 1e6;

  if (dump && !H.dump_window) {
    int w, h;
    renderer_gl_size(&w, &h);
    if (!H.readback) H.readback = malloc((size_t)w * h * 4);
    renderer_gl_read_display(H.readback);
    char path[1024];
    snprintf(path, sizeof path, "%s/gl_%06llu.png", H.dump_dir, (unsigned long long)frame);
    raster_sw_write_png(path, H.readback, w, h);
    fprintf(stderr, "[frame] %s\n", path);
  }
  if (H.max_frames && frame + 1 >= H.max_frames) {
    RendererGlStats* s = renderer_gl_stats();
    fprintf(stderr, "%llu frames, %llu triangles, %llu draw calls, %llu texture uploads, virtual %.2f s\n",
            (unsigned long long)s->frames, (unsigned long long)s->triangles, (unsigned long long)s->draw_calls,
            (unsigned long long)s->texture_uploads, g_vegas.cop0.cycles / 125e6);
    quit(0);
  }
  H.frame = frame + 1;
  if (H.menu_at && H.frame == H.menu_at) H.menu_request = 1; /* NBA_MENU_AT (tests) */
  if (H.menu_request) run_menu();
  apply_view(); /* the next frame renders at the window's current aspect ratio / size */
  if (H.perf) { /* frame pacing: wall time between presented frames */
    static uint64_t prev;
    static double worst;
    static int late;
    const uint64_t t = SDL_GetTicksNS();
    if (prev) {
      const double dt = (t - prev) / 1e6;
      if (dt > worst) worst = dt;
      if (dt > 1.25 * 1000.0 / 57.0) late++;
    }
    prev = t;
    if (H.frame % 60 == 0) {
      fprintf(stderr, "[perf]   present: worst gap %.1f ms, %d late frames; worst emulation %.1f ms, worst present+swap %.1f ms\n",
              worst, late, g_emu_worst, g_present_worst);
      fprintf(stderr, "[perf]   paced sleep %.0f ms\n", g_pace_sleep_ms);
      g_pace_sleep_ms = 0;
      g_emu_worst = g_present_worst = 0;
      worst = 0;
      late = 0;
    }
  }
  if (H.perf && H.frame % 60 == 0) { /* speed report: game frames vs host time */
    static uint64_t last_ns, last_cyc;
    const uint64_t now = SDL_GetTicksNS(), cyc = g_vegas.cop0.cycles;
    if (last_ns)
      fprintf(stderr, "[perf] swap %llu: 60 swaps in %.0f ms host, %.0f ms game (%.2fx)\n", (unsigned long long)H.frame,
              (now - last_ns) / 1e6, (cyc - last_cyc) / 125e3, ((cyc - last_cyc) / 125e3) / ((now - last_ns) / 1e6));
    static Dcs2Stats ld;
    const Dcs2Stats* ds = &g_dcs2_stats;
    fprintf(stderr, "[perf]   dcs2: %llu host words, %llu replies, %llu samples, %llu irq1, %.1f M dsp insns\n",
            (unsigned long long)(ds->host_writes - ld.host_writes), (unsigned long long)(ds->output_writes - ld.output_writes),
            (unsigned long long)(ds->samples - ld.samples), (unsigned long long)(ds->irq1 - ld.irq1),
            (ds->instructions - ld.instructions) / 1e6);
    ld = *ds;
    audio_perf_report();
    {
      static uint64_t lv[VT_COUNT];
      static const char* names[VT_COUNT] = {"insn", "count", "ide", "banshee", "ioasic", "mmio"};
      fprintf(stderr, "[perf]   vtime ms:");
      for (int k = 0; k < VT_COUNT; ++k) { fprintf(stderr, " %s %.0f", names[k], (g_vtime[k] - lv[k]) / 125e3); lv[k] = g_vtime[k]; }
      fprintf(stderr, "\n");
    }
    if (H.frame % 600 == 0) dcs2_debug_dump();
    last_ns = now;
    last_cyc = cyc;
  }
}

/* Every emulated vblank, also during loading screens where the game does not swap buffers. */
static void stall_report(void) {
  fprintf(stderr, "-- no buffer swap for 10 s of game time (virtual %.1f s, swaps %llu) --\n",
          g_vegas.cop0.cycles / 125e6, (unsigned long long)H.frame);
  fprintf(stderr, "IDE: %llu commands, %llu sectors read; DCS2: %llu host words in, %llu replies out\n",
          (unsigned long long)g_ide_stats.commands, (unsigned long long)g_ide_stats.sectors_read,
          (unsigned long long)g_dcs2_stats.host_writes, (unsigned long long)g_dcs2_stats.output_writes);
#ifdef RECOMP_TRACE_CALLS
  fprintf(stderr, "recent guest functions (newest first):");
  for (int k = 0; k < 96; ++k) fprintf(stderr, "%s%08X", k % 12 ? " " : "\n  ", recomp_call_ring[(recomp_call_pos - 1 - (uint32_t)k) & (RECOMP_CALL_RING - 1)]);
  fprintf(stderr, "\n");
#endif
#if (defined(__linux__) && !defined(__ANDROID__)) || defined(__APPLE__)
  {
    /* host stack: the generated func_XXXXXXXX frames show where the game is waiting */
    void* frames[64];
    const int n = backtrace(frames, 64);
    backtrace_symbols_fd(frames, n, 2);
  }
#endif
  if (getenv("NBA_STALL_EXIT")) quit(5);
}

/* ---- skipping the boot screen ---- */
/* The game starts on a screen with its version and the sound board's self-tests, run a line at a
   time (80114EF0 calls 801148C8): about 3.5 s. With skip_boot_screen the host runs through it as
   fast as it can, presenting nothing, playing no sound and not pacing. The game does exactly the
   same work either way (the tests also set the board up), so recordings and state hashes don't
   change. It ends when the game prints INITIALIZING GAME and calls 801B5460, which sets this word
   (the only store of 1 to it; 801B5474 clears it). */
#define BOOT_DONE_FLAG 0x003597D8u
#define BOOT_FF_MAX_VBLANKS 1140 /* 20 s of game time: a game image without the flag still shows up */

static void boot_ff_begin(void) {
  H.boot_ff = g_settings.skip_boot_screen && !netplay_active() && !H.net_connecting;
  H.boot_ff_vblanks = 0;
}

static void boot_ff_check(void) {
  if (!H.boot_ff) return;
  uint32_t done;
  memcpy(&done, recomp_rdram + BOOT_DONE_FLAG, 4);
  if (!done && ++H.boot_ff_vblanks < BOOT_FF_MAX_VBLANKS) return;
  if (H.verbose)
    fprintf(stderr, "boot screen skipped: %.2f s of game time in %.2f s\n", g_vegas.cop0.cycles / 125e6 - H.virt_base,
            (SDL_GetTicksNS() - H.wall_base_ns) / 1e9);
  H.boot_ff = 0;
  audio_restart();
  H.wall_base_ns = SDL_GetTicksNS(); /* game time runs at 57 Hz again from here */
  H.virt_base = g_vegas.cop0.cycles / 125e6;
}

static void on_vblank(void) {
  hashlog_write(H.vblank); /* the state this vblank's inputs are applied to */
  static uint64_t last_swap_frame, vblanks_since;
  if (H.frame != last_swap_frame) { last_swap_frame = H.frame; vblanks_since = 0; }
  else if (++vblanks_since == 570) stall_report();
  boot_ff_check();
  pump_audio();
  handle_events();
  { /* keep the CMOS (scores, audits, adjustments) on disk: at most every 5 s */
    static uint64_t last_save;
    const uint64_t now = SDL_GetTicksNS();
    if (now - last_save > 5000000000ull) { save_game_data(); last_save = now; }
  }
  InputFrame in;
  input_sample(H.frame, &in);
  if (netplay_active()) {
    netplay_frame(H.vblank, &in);
    if (H.vblank % 57 == 0) update_title(H.aspect);
    net_check_lost();
  }
  if (H.replaying && !replay_next(&in)) {
    fprintf(stderr, "replay: finished at vblank %llu (swap %llu)\n", (unsigned long long)H.vblank, (unsigned long long)H.frame);
    quit(0);
  }
  if (H.recording) replay_record(&in);
  input_apply(&in);
  H.vblank++;
  if (H.throttle && !H.boot_ff) pace();
}

/* ---- boot ---- */
static const char* gpr_names[32] = {"zero", "at", "v0", "v1", "a0", "a1", "a2", "a3", "t0", "t1", "t2",
                                    "t3",   "t4", "t5", "t6", "t7", "s0", "s1", "s2", "s3", "s4", "s5",
                                    "s6",   "s7", "t8", "t9", "k0", "k1", "gp", "sp", "fp", "ra"};

static int json_u64(const char* json, const char* key, uint64_t* out) {
  char pat[64];
  snprintf(pat, sizeof pat, "\"%s\": \"", key);
  const char* p = strstr(json, pat);
  if (!p) return 0;
  *out = strtoull(p + strlen(pat), NULL, 16);
  return 1;
}

static int load_entry(RecompContext* ctx, const char* ram_path, const char* regs_path) {
  if (!recomp_rdram) recomp_rdram = calloc(1, RECOMP_RAM_SIZE);
  FILE* f = fopen(ram_path, "rb");
  if (!f || fread(recomp_rdram, 1, RECOMP_RAM_SIZE, f) != RECOMP_RAM_SIZE) {
    fprintf(stderr, "cannot read RAM snapshot %s (dump it with tools/mame/run_dump.sh)\n", ram_path);
    if (f) fclose(f);
    return -1;
  }
  fclose(f);
  static char json[65536];
  f = fopen(regs_path, "rb");
  if (!f) { fprintf(stderr, "cannot read %s\n", regs_path); return -1; }
  json[fread(json, 1, sizeof json - 1, f)] = 0;
  fclose(f);
  memset(ctx, 0, sizeof *ctx);
  for (int i = 1; i < 32; ++i) json_u64(json, gpr_names[i], &ctx->r[i]);
  json_u64(json, "HI", &ctx->hi);
  json_u64(json, "LO", &ctx->lo);
  for (int i = 0; i < 32; ++i) {
    char k[16];
    uint64_t v = 0;
    snprintf(k, sizeof k, "FPR%d", i);
    if (json_u64(json, k, &v)) ctx->f[i] = (uint32_t)v;
  }
  uint64_t v = 0;
  if (json_u64(json, "CCR31", &v)) ctx->fcsr = (uint32_t)v;
  if (json_u64(json, "SR", &v)) g_vegas.cop0.sr = (uint32_t)v;
  if (json_u64(json, "Count", &v)) g_vegas.cop0.count_base = (uint32_t)v;
  if (json_u64(json, "Compare", &v)) g_vegas.cop0.compare = (uint32_t)v;
  return 0;
}

/* The BIOS keeps a RAM copy of the CMOS records (NVRAM offsets 0x800-0x7FF0, at RAM 0x2C508 +
   offset) and only writes changed bytes back to the chip. It fills that copy at power-on
   (0x80008968), which happened before the boot snapshot was taken, so do it here: from the saved
   NVRAM if there is one, else save the snapshot's copy as the starting NVRAM contents. */
#define CMOS_SHADOW 0x0002C508u
#define CMOS_FROM 0x800u
#define CMOS_TO 0x7FF0u
static void sync_cmos_shadow(int loaded) {
  uint32_t insn;
  memcpy(&insn, recomp_rdram + 0x8968, 4);
  if (insn != 0x24030800u) { fprintf(stderr, "nvram: unknown BIOS, CMOS not restored\n"); return; }
  uint8_t* nv = nvram_mem();
  if (loaded) memcpy(recomp_rdram + CMOS_SHADOW + CMOS_FROM, nv + CMOS_FROM, CMOS_TO - CMOS_FROM);
  else {
    memcpy(nv + CMOS_FROM, recomp_rdram + CMOS_SHADOW + CMOS_FROM, CMOS_TO - CMOS_FROM);
    nvram_touch();
  }
}

/* Cabinet DIP switches (free play, 2 or 4 players): the game reads them as it starts. */
static void apply_dip_switches(void) {
  g_settings_at_boot = g_settings;
  ioasic_set_input(IOASIC_IN_DIP, H.have_dip ? H.dip /* a replay: the recording's */
                                   : getenv("NBA_DIP") ? (uint16_t)strtoul(getenv("NBA_DIP"), NULL, 16) /* tests */
                                                       : settings_dip_switches(&g_settings));
}

/* ---- exec: the operator menu and back ---- */
static struct { const char *ram, *regs; } g_boot;

static void on_exec_started(RecompContext* ctx, const RecompProgram* p) {
  (void)ctx;
  fprintf(stderr, "exec: %s\n", p == &recomp_programs[0] ? "back to the game" : p->name);
  if (p == &recomp_programs[0]) { /* a fresh game image: patch it again */
    widescreen_reset();
    widescreen_patch(cull_aspect());
  }
}

/* The operator menu (DIAG.EXE) leaves by exec("BOOT.COM"), the disk's boot loader, which goes on
   to load GAME.EXE through more programs that aren't recompiled. Start the game the way the boot
   snapshot does instead: a warm reboot into the RAM and CPU state at the game's entry point, with
   the BIOS's CMOS copy taken from the NVRAM (where the menu saved its adjustments). The disk
   overlay, sound board and video keep running; the game resets them as it starts. */
static void reboot_to_game(RecompContext* ctx, uint32_t entry) {
  (void)entry;
  fprintf(stderr, "exec: rebooting into the game\n");
  save_game_data();
  if (load_entry(ctx, g_boot.ram, g_boot.regs) != 0) quit(1);
  sync_cmos_shadow(1);
  apply_dip_switches(); /* a restart: DIP changes from the settings menu take effect now */
  recomp_set_program(&recomp_programs[0]);
  on_exec_started(ctx, &recomp_programs[0]);
  boot_ff_begin();
  recomp_proc_exec(ctx, RECOMP_PROGRAM_BASE);
}

static int file_exists(const char* path) {
  FILE* f = fopen(path, "rb");
  if (f) fclose(f);
  return f != NULL;
}

/* Online, before the game runs: what this machine brings from its own save. */
static int setup_online_save(void) {
  static uint8_t factory[CMOS_IMAGE_SIZE];
  if (cmos_read_disk(factory) != 0) {
    if (H.nbring) { fprintf(stderr, "online: the disk's CMOS image is unreadable: --bring is not available\n"); return -1; }
    return 0;
  }
  H.net.build ^= state_hash(factory, sizeof factory, 1); /* the disk's records and adjustments too */
  const int have_own = cmos_read_saved(H.own_disk, H.own_img) == 0;
  if (!have_own) memcpy(H.own_img, factory, sizeof factory);
  if (H.net.hosting && have_own) {
    const uint8_t* adj = H.own_img + CMOS_ADJ_OFFSET;
    const uint32_t ck = adj[400] | adj[401] << 8 | adj[402] << 16 | (uint32_t)adj[403] << 24;
    if (cmos_cksum(adj, 400) == ck) { memcpy(H.net.adj, adj, CMOS_ADJ_SIZE); H.net.have_adj = 1; }
  }
  for (int k = 0; k < H.nbring; ++k) {
    char name[16], *pin;
    snprintf(name, sizeof name, "%s", H.bring[k]);
    if ((pin = strchr(name, ':')) != NULL) *pin++ = 0;
    const int slot = cmos_find_record(H.own_img, name, pin);
    H.bring_from[k] = slot;
    H.bring_session[k] = -1;
    if (slot < 0) { fprintf(stderr, "online: no saved player record \"%s\" (see tools/records/nbarecords.py list)\n", H.bring[k]); return -1; }
    cmos_get_record(H.own_img, slot, H.bring_rec[k]);
    memcpy(H.net.rec[k], H.bring_rec[k], CMOS_RECORD_SIZE);
    memcpy(H.net.rec[k] + 6, "0000", 4); /* the real PIN stays here */
  }
  H.net.nrec = H.nbring;
  if (H.net.local_players < H.nbring) H.net.local_players = H.nbring;
  return 0;
}

/* Online, once the session is agreed: the image every machine boots from. */
static void build_session_cmos(const NetSession* ns) {
  static uint8_t img[CMOS_IMAGE_SIZE];
  if (cmos_read_disk(img) != 0) return;
  if (ns->have_adj) cmos_copy_adjustments(img, ns->adj);
  int mine = 0;
  for (int r = 0; r < ns->nrec; ++r) {
    const int slot = cmos_insert_record(img, ns->rec[r]);
    char name[7];
    memcpy(name, ns->rec[r], 6);
    name[6] = 0;
    for (int i = 5; i >= 0 && name[i] == ' '; --i) name[i] = 0;
    if ((ns->my_slots >> ns->rec_slot[r]) & 1) {
      if (mine < H.nbring) H.bring_session[mine] = slot;
      mine++;
      fprintf(stderr, "online: your record %s is in this game: enter %s with PIN 0000\n", name, name);
    } else fprintf(stderr, "online: %s brought the record %s\n", ns->names[ns->rec_slot[r]], name);
  }
  if (ns->have_adj || ns->nrec) cmos_write_disk(img);
}

/* While connecting or waiting for the other machines: keep the window responsive, show why. */
static void net_pump(void) {
  handle_events();
  if (H.net_connecting && H.menu_request) { /* Esc while connecting: never mind, play offline */
    H.menu_request = 0;
    fprintf(stderr, "online: cancelled\n");
    restart_with(NULL);
  }
  net_check_lost();
  if (!H.window || !H.net_status[0]) return;
  /* the game is held: show the last frame (or black before the first) with the status, ~30 Hz */
  const uint64_t now = SDL_GetTicksNS();
  if (now - H.net_present_ns < 33000000ull) return;
  H.net_present_ns = now;
  int ww, wh;
  SDL_GetWindowSizeInPixels(H.window, &ww, &wh);
  if (H.frame) {
    int dx, dy, dw, dh;
    frame_rect(ww, wh, &dx, &dy, &dw, &dh);
    renderer_gl_present(ww, wh, dx, dy, dw, dh, g_settings.sharp_scaling);
  } else {
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDisable(GL_SCISSOR_TEST);
    glViewport(0, 0, ww, wh);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
  }
  draw_net_overlay(ww, wh);
  static unsigned presents;
  if (H.dump_window && H.dump_dir && presents++ % 30 == 15) { /* tests: about one a second */
    char path[1024];
    snprintf(path, sizeof path, "%s/win_wait_%04u.png", H.dump_dir, presents / 30);
    dump_window(path, ww, wh);
  }
  SDL_GL_SwapWindow(H.window);
}
static void net_status(const char* text) {
  if (!strcmp(text, H.net_status)) return;
  snprintf(H.net_status, sizeof H.net_status, "%s", text);
  if (text[0]) {
    const char* nl = strchr(text, '\n'); /* "Room code: X\nWaiting for ..." */
    if (nl) fprintf(stderr, "online: %.*s: %s\n", (int)(nl - text), text, nl + 1);
    else fprintf(stderr, "online: %s\n", text);
  }
  if (H.window) update_title(H.aspect);
}

#ifdef __ANDROID__
/* Android keeps the process after the activity has closed and can run main() in it again, with
   everything static as the last run left it: always end the process, so each start is a new one. */
static int host_main(int argc, char** argv);

/* The game does not run on the thread SDL starts main() on, but on one of its own with a very
   large stack (address space only: untouched pages cost nothing). Its top is the thread's working
   stack, far more than the 1 MB of SDL's thread; the rest is the pool the game processes' fiber
   stacks are taken from, so that calls into Java (SDL makes them for events, sound and the
   window) always come from inside the calling thread's stack, which Android's runtime checks. */
#define HOST_STACK_LOW (2u << 20)    /* left alone: the runtime's guard pages are at the bottom */
#define HOST_STACK_POOL (296u << 20) /* 256 processes of 1 MB, and the 8 MB main stacks exec makes */
#define HOST_STACK_OWN (32u << 20)
static struct { int argc; char** argv; } g_host_args;

static int SDLCALL host_thread(void* arg) {
  (void)arg;
  pthread_attr_t attr;
  void* base;
  size_t size;
  if (pthread_getattr_np(pthread_self(), &attr) == 0) {
    if (pthread_attr_getstack(&attr, &base, &size) == 0 && size >= HOST_STACK_LOW + HOST_STACK_POOL + HOST_STACK_OWN / 2)
      recomp_fiber_pool((char*)base + HOST_STACK_LOW, HOST_STACK_POOL);
    pthread_attr_destroy(&attr);
  }
  exit(host_main(g_host_args.argc, g_host_args.argv));
}

int main(int argc, char** argv) {
  g_host_args.argc = argc, g_host_args.argv = argv;
  const SDL_PropertiesID props = SDL_CreateProperties();
  SDL_SetPointerProperty(props, SDL_PROP_THREAD_CREATE_ENTRY_FUNCTION_POINTER, (void*)host_thread);
  SDL_SetStringProperty(props, SDL_PROP_THREAD_CREATE_NAME_STRING, "game");
  SDL_SetNumberProperty(props, SDL_PROP_THREAD_CREATE_STACKSIZE_NUMBER, (Sint64)HOST_STACK_LOW + HOST_STACK_POOL + HOST_STACK_OWN);
  SDL_Thread* t = SDL_CreateThreadWithProperties(props);
  SDL_DestroyProperties(props);
  if (!t) exit(host_main(argc, argv)); /* no such thread: as before, on SDL's */
  SDL_WaitThread(t, NULL);
  return 0;
}

static int host_main(int argc, char** argv) {
#else
int main(int argc, char** argv) {
#endif
#ifdef _WIN32
  attach_parent_console();
#endif
  const char* ram = "work/dumps/entry_ram.bin";
  const char* regs = "work/dumps/entry_regs.json";
  const char* disk = "work/nbashowt.img";
  const char* sound = "work/bios/vegassio.bin";
  static char data_ram[1100], data_regs[1100], data_disk[1100], data_sound[1100];
  {
    /* A launcher build keeps its data in data/ next to the executable. */
    const char* base = host_base_path();
    if (base) {
      snprintf(data_ram, sizeof data_ram, "%sdata/entry_ram.bin", base);
#ifdef __ANDROID__
      if (!file_exists(data_ram)) {
        /* Nowhere else to look. The app's icon starts the setup screen, which builds them and only
           then starts the game: this is reached when the game is started some other way. */
        char why[1500];
        snprintf(why, sizeof why, "The game files are missing.\n\nStart the app from its icon: it builds them from your "
                 "ROM set. (They go in %s)", base);
        fprintf(stderr, "%s\n", why);
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "NBA Showtime", why, NULL);
        return EXIT_NO_DATA;
      }
#endif
      if (file_exists(data_ram)) {
        snprintf(data_regs, sizeof data_regs, "%sdata/entry_regs.json", base);
        snprintf(data_disk, sizeof data_disk, "%sdata/nbashowt.chd", base);
        snprintf(data_sound, sizeof data_sound, "%sdata/vegassio.bin", base);
        ram = data_ram, regs = data_regs, disk = data_disk, sound = data_sound;
      }
    }
  }
  const char* game_lib = NULL;
  int clock_fixed = 0;
  const char* lobby_arg = NULL; /* --lobby: this run only (settings.ini has online_lobby) */
  int64_t clock_start = 0;
  const char* save_dir = NULL;
  int no_save = 0;
  int win_w = 1280, win_h = 960, hidden = 0, no_sound = 0;
  settings_load();
  open_log_file();
  {
    /* Started from RecompLauncher's Big Picture mode (a controller, maybe no keyboard): full
       screen for this run, without changing the saved setting. */
    const char* mode = getenv("RECOMPLAUNCHER_MODE");
    if (mode && !strcmp(mode, "bigpicture")) { g_settings.fullscreen = 1; settings_override(SET_FULLSCREEN); }
  }
  g_argv = argv;
  H.throttle = 1;
  H.dump_every = 60;
  for (int i = 1; i < argc; ++i) {
    const char* a = argv[i];
    const char* next = i + 1 < argc ? argv[i + 1] : NULL;
#define ARG(name) (!strcmp(a, name) && next && (++i, 1))
    if (ARG("--ram")) ram = next;
    else if (ARG("--regs")) regs = next;
    else if (ARG("--disk")) disk = next;
    else if (ARG("--sound")) sound = next;
    else if (ARG("--game")) game_lib = next;
    else if (ARG("--save-dir")) save_dir = next;
    else if (ARG("--scale")) { g_settings.render_scale = (float)atof(next); settings_override(SET_SCALE); }
    else if (ARG("--window")) sscanf(next, "%dx%d", &win_w, &win_h);
    else if (ARG("--aspect")) {
      float a = 0, b = 0;
      if (!SDL_strcasecmp(next, "auto")) g_settings.aspect = 0;
      else if (sscanf(next, "%f:%f", &a, &b) == 2 && b > 0) g_settings.aspect = clamp_aspect(a / b);
      else if (atof(next) > 0) g_settings.aspect = clamp_aspect((float)atof(next));
      else { fprintf(stderr, "--aspect: expected auto, W:H or a number, got %s\n", next); return EXIT_USAGE; }
      settings_override(SET_ASPECT);
    }
    else if (ARG("--dump")) H.dump_dir = next;
    else if (ARG("--volume")) { g_settings.volume = settings_volume_from_gain((float)atof(next) / 100.0f); settings_override(SET_VOLUME); }
    else if (ARG("--dump-every")) H.dump_every = strtoull(next, NULL, 0);
    else if (ARG("--dump-start")) H.dump_start = strtoull(next, NULL, 0);
    else if (ARG("--frames")) H.max_frames = strtoull(next, NULL, 0);
    else if (ARG("--record")) H.record_path = next;
    else if (ARG("--replay")) H.replay_path = next;
    else if (ARG("--hash-log")) H.hash_path = next;
    else if (ARG("--hash-every")) H.hash_every = strtoull(next, NULL, 0);
    else if (ARG("--clock")) { clock_fixed = 1; clock_start = strtoll(next, NULL, 0); }
    else if (!strcmp(a, "--host")) {
      H.online = 1, H.net.hosting = 1;
      if (next && next[0] >= '0' && next[0] <= '9') H.net.port = (uint16_t)atoi(next), ++i;
    }
    else if (ARG("--join")) H.online = 1, H.net.hosting = 0, H.net.join = next;
    else if (ARG("--lobby")) lobby_arg = next;
    else if (ARG("--guests")) H.net.guests = atoi(next);
    else if (!strcmp(a, "--wait-start")) H.net.wait_start = 1;
    else if (!strcmp(a, "--public")) H.net.listed = 1;
    else if (ARG("--slot")) H.net.slot = atoi(next);
    else if (ARG("--players")) H.net.local_players = atoi(next);
    else if (ARG("--delay")) H.net.delay = atoi(next);
    else if (ARG("--name")) snprintf(H.net.name, sizeof H.net.name, "%s", next);
    else if (ARG("--bring")) { if (H.nbring < 4) H.bring[H.nbring++] = next; }
    else if (!strcmp(a, "--fullscreen")) { g_settings.fullscreen = 1; settings_override(SET_FULLSCREEN); }
    else if (!strcmp(a, "--vsync")) { g_settings.vsync = 1; settings_override(SET_VSYNC); }
    else if (!strcmp(a, "--no-sound")) no_sound = 1;
    else if (!strcmp(a, "--unthrottled")) H.throttle = 0;
    else if (!strcmp(a, "--hidden")) hidden = 1;
    else if (!strcmp(a, "--no-save")) no_save = 1;
    else if (!strcmp(a, "--verbose")) H.verbose = 1;
    else if (!strcmp(a, "--perf")) H.perf = 1;
    else { fprintf(stderr, "unknown option %s (see the comment at the top of src/host/main.c)\n", a); return EXIT_USAGE; }
#undef ARG
  }
  if (!H.dump_every) H.dump_every = 1;
  if (H.record_path && H.replay_path) { fprintf(stderr, "--record and --replay can't be used together\n"); return 2; }
  if (H.online) {
    if (H.replay_path) { fprintf(stderr, "--replay can't be used online\n"); return 2; }
    no_save = 1; /* every machine starts from the same state: the boot snapshot's */
    if (!H.net.port) H.net.port = NETPLAY_DEFAULT_PORT;
    if (!H.net.guests) H.net.guests = 1;
    if (!H.net.local_players) H.net.local_players = 1;
    if (!H.net.name[0]) snprintf(H.net.name, sizeof H.net.name, "%s", H.net.hosting ? "Host" : "Guest");
    H.net.lobby = lobby_arg ? lobby_arg : settings_lobby();
    if (H.net.lobby && (!SDL_strcasecmp(H.net.lobby, "off") || !SDL_strcasecmp(H.net.lobby, "none"))) H.net.lobby = NULL;
  }
  ReplayHeader rh = {0};
  if (H.replay_path) {
    if (replay_play_open(H.replay_path, &rh) != 0) return 1;
    if (rh.codegen != RECOMP_CODEGEN_REVISION)
      fprintf(stderr, "replay: recorded with game code revision %u (this is %u); it may not play back the same\n",
              rh.codegen, RECOMP_CODEGEN_REVISION);
    H.replaying = 1;
    H.have_dip = 1, H.dip = rh.dip;
    H.cull_aspect = rh.aspect;
    clock_fixed = 1, clock_start = rh.clock;
  }
  H.dump_window = getenv("NBA_DUMP_WINDOW") != NULL;
  if (getenv("NBA_MENU_AT")) {
    H.menu_at = strtoull(getenv("NBA_MENU_AT"), NULL, 0);
    SDL_unsetenv_unsafe("NBA_MENU_AT"); /* not again after a restart from the menu */
  }

#ifndef NBA_STATIC_GAME
  {
    /* The recompiled game lives in a library the launcher built from the player's ROM. */
    static char lib_path[1200], why[1024];
    if (!game_lib) {
      game_library_default_path(lib_path, sizeof lib_path);
      game_lib = lib_path;
    }
    const int r = game_library_load(game_lib, why, sizeof why);
    if (r != 0) {
      fprintf(stderr, "%s\n", why);
      /* A launcher shows its own message for the exit code. */
      if (!hidden && !started_by_launcher()) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "NBA Showtime", why, NULL);
      return r == -2 ? EXIT_OLD_GAME : EXIT_NO_GAME;
    }
  }
#else
  (void)game_lib;
#endif
  vegas_log = quiet_log;
  {
    extern int ide_trace;
    ide_trace = getenv("TRACE_IDE") != NULL; /* with --verbose */
  }
  RecompContext ctx;
  {
    /* the VRC5074 / SIO dumps live next to the register JSON */
    char dir[1200], nile[1300], sio[1300];
    snprintf(dir, sizeof dir, "%s", regs);
    char* slash = strrchr(dir, '/');
#ifdef _WIN32
    char* bslash = strrchr(dir, '\\');
    if (bslash && (!slash || bslash > slash)) slash = bslash;
#endif
    if (slash) slash[1] = 0; else dir[0] = 0;
    snprintf(nile, sizeof nile, "%sentry_nile.bin", dir);
    snprintf(sio, sizeof sio, "%sentry_sio.bin", dir);
    if (vegas_init(disk, nile, sio, sound) != 0) { fprintf(stderr, "cannot open disk image %s\n", disk); return EXIT_NO_DATA; }
    g_boot.ram = ram, g_boot.regs = regs;
  }
  if (load_entry(&ctx, ram, regs) != 0) return EXIT_NO_DATA;
  /* online peers must run the same game: the boot snapshot, code revision and protocol */
  H.net.build = state_hash(recomp_rdram, RECOMP_RAM_SIZE, (uint64_t)RECOMP_CODEGEN_REVISION << 32 | NETPLAY_PROTOCOL);
  { /* what an online game here would use (setup_online_save adds the same): the room browser
       lists the rooms of this build only */
    static uint8_t factory[CMOS_IMAGE_SIZE];
    H.browse_build = H.net.build ^ (cmos_read_disk(factory) == 0 ? state_hash(factory, sizeof factory, 1) : 0);
  }
  apply_dip_switches();
  recomp_exec_started_hook = on_exec_started;
  recomp_exec_unknown_hook = reboot_to_game;
  char dir[1200];
  if (save_dir) {
    const size_t n = strlen(save_dir);
    snprintf(dir, sizeof dir, "%s%s", save_dir, n && (save_dir[n - 1] == '/' || save_dir[n - 1] == '\\') ? "" : "/");
  } else snprintf(dir, sizeof dir, "%s", settings_dir());
  if (H.online) {
    /* our own save is only read (adjustments, --bring) and, at the end, given back our records */
    snprintf(H.own_disk, sizeof H.own_disk, "%sdisk.bin", dir);
    if (setup_online_save() != 0) return 1;
  }
  if (no_save) sync_cmos_shadow(0); /* the NVRAM starts as the snapshot's CMOS copy */
  else {
    static char nv_path[1300];
    snprintf(nv_path, sizeof nv_path, "%snvram.bin", dir);
    snprintf(H.disk_path, sizeof H.disk_path, "%sdisk.bin", dir);
    sync_cmos_shadow(nvram_init(nv_path));
    const int n = ide_overlay_load(H.disk_path);
    if (n > 0 && H.verbose) fprintf(stderr, "%d saved disk sectors from %s\n", n, H.disk_path);
  }

  if (H.replaying) {
    if (rh.nvram_hash != replay_nvram_hash() || rh.disk_hash != ide_overlay_hash())
      fprintf(stderr, "replay: the saved data differs from the recording's (NVRAM %s, disk %s); it will likely play back "
                      "differently (record and replay with --no-save, or the same --save-dir copy)\n",
              rh.nvram_hash == replay_nvram_hash() ? "same" : "differs", rh.disk_hash == ide_overlay_hash() ? "same" : "differs");
  }
  if (H.hash_path && hashlog_open(H.hash_path, H.hash_every) != 0) return 1;

  if (!SDL_Init(SDL_INIT_VIDEO | (no_sound ? 0 : SDL_INIT_AUDIO))) {
    fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
    return EXIT_NO_GRAPHICS;
  }
#ifdef __ANDROID__
  SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1"); /* Back opens the menu (as Esc does) */
  SDL_AddEventWatch(android_lifecycle, NULL);
  /* Set here rather than in the manifest: turning a portrait phone at launch from there makes
     Android close and reopen the activity, which SDL takes as the end of the program. */
  SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
#endif
#ifdef NBA_GLES
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
#else
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
#endif
  SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
  SDL_WindowFlags flags = SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
  if (g_settings.fullscreen) flags |= SDL_WINDOW_FULLSCREEN;
#ifdef __ANDROID__
  flags |= SDL_WINDOW_FULLSCREEN; /* always: hides the status and navigation bars */
#endif
  if (hidden) flags |= SDL_WINDOW_HIDDEN;
  H.window = SDL_CreateWindow("NBA Showtime", win_w, win_h, flags);
  if (!H.window) { fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError()); return EXIT_NO_GRAPHICS; }
  H.gl = SDL_GL_CreateContext(H.window);
  if (!H.gl) { fprintf(stderr, "SDL_GL_CreateContext: %s\n", SDL_GetError()); return EXIT_NO_GRAPHICS; }
  SDL_SyncWindow(H.window); /* let fullscreen take effect before sizing the render target */
  if (nba_gl_load() != 0) return EXIT_NO_GRAPHICS;
  apply_vsync();
  H.focused = 1;
  {
    float scale;
    wanted_view(&H.aspect, &scale);
    if (renderer_gl_init(scale, H.aspect, on_frame, NULL) != 0) return EXIT_NO_GRAPHICS;
    widescreen_patch(cull_aspect());
    update_title(H.aspect);
    int w, h;
    renderer_gl_size(&w, &h);
    char name[32];
    aspect_name(H.aspect, name, sizeof name);
    fprintf(stderr, "OpenGL %s; rendering at %dx%d (%s%s)\n", (const char*)glGetString(GL_VERSION), w, h,
            g_settings.aspect > 0 ? "" : "auto ", name);
  }
  if (!no_sound) {
    SDL_AudioSpec spec = {SDL_AUDIO_S16, 2, dcs2_audio_rate()};
    H.audio = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
    if (H.audio) {
      apply_gain();
      A.rate = spec.freq;
      SDL_SetAudioStreamGetCallback(H.audio, audio_pulled, NULL);
      /* the device opens paused; pump_audio starts it once a full buffer is queued */
    }
    else fprintf(stderr, "no audio: %s\n", SDL_GetError());
  }
  input_init();
  if (H.online) {
    /* agree on the session before the game runs: clock, DIP switches, culling aspect ratio */
    H.net.aspect = H.aspect;
    H.net.dip = ioasic_get_input(IOASIC_IN_DIP);
    NetSession ns;
    H.net_connecting = 1;
    const int started = netplay_start(&H.net, &ns, net_pump, net_status);
    H.net_connecting = 0;
    if (started != 0) {
      if (hidden) quit(1);
      /* tell why, then carry on offline */
      char why[300];
      const int known = !strncmp(H.net_status, "No answer", 9) || !strncmp(H.net_status, "The host", 8) ||
                        !strncmp(H.net_status, "Lobby", 5);
      snprintf(why, sizeof why, "Could not start the online game%s%s\n\nThe game starts offline instead.", known ? ": " : " (see the console for details).",
               known ? H.net_status : "");
      SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "NBA Showtime", why, H.window);
      restart_with(NULL);
    }
    H.net_was_active = 1;
    H.have_dip = 1, H.dip = ns.dip;
    ioasic_set_input(IOASIC_IN_DIP, ns.dip);
    clock_fixed = 1, clock_start = ns.clock;
    H.cull_aspect = ns.aspect;
    widescreen_patch(cull_aspect());
    build_session_cmos(&ns);
    update_title(H.aspect);
  }
  if (H.record_path) {
    /* the widescreen patches change what the game does: keep the culling ratio for the whole run */
    if (H.cull_aspect <= 0) H.cull_aspect = H.aspect;
    if (!clock_fixed) clock_fixed = 1, clock_start = (int64_t)time(NULL);
    rh.codegen = RECOMP_CODEGEN_REVISION;
    rh.clock = clock_start;
    rh.dip = ioasic_get_input(IOASIC_IN_DIP);
    rh.aspect = H.cull_aspect;
    rh.nvram_hash = replay_nvram_hash();
    rh.disk_hash = ide_overlay_hash();
    if (replay_record_open(H.record_path, &rh) != 0) return 1;
    H.recording = 1;
  }
  if (clock_fixed) nvram_set_clock(1, clock_start);
  vegas_vblank_hook = on_vblank;
  boot_ff_begin();
  if (H.boot_ff && H.window) { /* black until the game's first screen after it */
    int ww, wh;
    SDL_GetWindowSizeInPixels(H.window, &ww, &wh);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, ww, wh);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    SDL_GL_SwapWindow(H.window);
  }
  H.wall_base_ns = SDL_GetTicksNS();
  H.virt_base = g_vegas.cop0.cycles / 125e6;

  recomp_lookup(&ctx, 0x80100000)(&ctx); /* game entry; never returns: the host work happens at each buffer swap */
  quit(0);
  return 0;
}
