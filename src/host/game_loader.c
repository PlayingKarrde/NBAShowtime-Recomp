#include "game_loader.h"

#include <stdio.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "recomp.h"

#if defined(_WIN32)
#define GAME_LIB "nbagame.dll"
#elif defined(__APPLE__)
#define GAME_LIB "nbagame.dylib"
#elif defined(__ANDROID__)
#define GAME_LIB "libnbagame.so" /* when packaged in the APK with the engine: found by name */
#else
#define GAME_LIB "nbagame.so"
#endif

#ifdef __ANDROID__
#include <sys/stat.h>
#include <unistd.h>

#include "settings.h"

#if defined(__aarch64__)
#define ANDROID_ABI "arm64-v8a"
#elif defined(__x86_64__)
#define ANDROID_ABI "x86_64"
#else
#define ANDROID_ABI "unknown"
#endif

/* The app's setup screen builds the game library into the app's private folder (libnbagame.so)
   and leaves a marker file next to it, named after the interface and codegen revision. A library
   that does not load is not to be offered again: without the marker the app shows the setup. */
static void forget_built_marker(void) {
  const char* own = SDL_GetAndroidInternalStoragePath();
  char path[1200];
  if (!own) return;
  snprintf(path, sizeof path, "%s/built-%u.%u.txt", own, (unsigned)RECOMP_GAME_ABI, (unsigned)RECOMP_CODEGEN_REVISION);
  remove(path);
}

/* The launcher's Android build (on a computer) makes nbagame-<abi>.so, which can be copied to
   the app's folder on shared storage instead. Android does not load code from shared storage, so
   the file is copied into the app's private folder, and loaded from there. Returns 1 when `dst` is
   there to load (an earlier copy stays in use when the player's file is gone or unreadable). */
static int same_file(const char* a, const char* b) {
  FILE* fa = fopen(a, "rb");
  FILE* fb = fopen(b, "rb");
  int same = fa && fb;
  static char ba[1 << 16], bb[1 << 16];
  while (same) {
    const size_t na = fread(ba, 1, sizeof ba, fa), nb = fread(bb, 1, sizeof bb, fb);
    if (na != nb || memcmp(ba, bb, na) != 0) same = 0;
    if (na < sizeof ba) break;
  }
  if (fa) fclose(fa);
  if (fb) fclose(fb);
  return same;
}

static int import_game_library(const char* src, const char* dst) {
  struct stat a, b;
  const int have_dst = stat(dst, &b) == 0;
  if (stat(src, &a) != 0) return have_dst;
  /* compared by content: file times on shared storage are not to be relied on */
  if (have_dst && a.st_size == b.st_size && same_file(src, dst)) return 1;
  char tmp[1200];
  snprintf(tmp, sizeof tmp, "%s.new", dst);
  FILE* in = fopen(src, "rb");
  FILE* out = in ? fopen(tmp, "wb") : NULL;
  int ok = in && out;
  static char buf[1 << 16];
  for (size_t n; ok && (n = fread(buf, 1, sizeof buf, in)) > 0;) ok = fwrite(buf, 1, n, out) == n;
  if (in) { ok = ok && !ferror(in); fclose(in); }
  if (out) ok = (fclose(out) == 0) && ok;
  if (ok) ok = rename(tmp, dst) == 0;
  if (!ok) remove(tmp);
  SDL_Log("game library: %s %s", ok ? "installed from" : "could not copy", src);
  return ok || have_dst;
}
#endif

void game_library_default_path(char* out, size_t n) {
#ifdef __ANDROID__
  /* The player's own library if there is one, else the one packaged in the APK (found by name). */
  const char* shared = host_base_path();
  const char* own = SDL_GetAndroidInternalStoragePath();
  if (shared && own) {
    char src[1200];
    snprintf(src, sizeof src, "%snbagame-" ANDROID_ABI ".so", shared);
    snprintf(out, n, "%s/libnbagame.so", own);
    if (import_game_library(src, out)) return;
  }
  snprintf(out, n, "%s", GAME_LIB);
#else
  const char* base = SDL_GetBasePath();
  snprintf(out, n, "%s%s", base ? base : "", GAME_LIB);
#endif
}

int game_library_load(const char* path, char* why, size_t n) {
  SDL_SharedObject* so = SDL_LoadObject(path);
  if (!so) {
    SDL_Log("game library: %s", SDL_GetError()); /* the system's reason, for the log */
#ifdef __ANDROID__
    forget_built_marker();
    snprintf(why, n,
             "The game could not be loaded.\n\nStart the app again: it builds the game from your ROM set. "
             "(If you copied nbagame-" ANDROID_ABI ".so to the app's folder from a computer, replace or delete it.)");
#else
    snprintf(why, n, "The game files are missing (%s).\n\nRun the launcher to build them from your ROM.", path);
#endif
    return -1;
  }
  RecompGameInitFn init = (RecompGameInitFn)SDL_LoadFunction(so, RECOMP_GAME_INIT_SYMBOL);
  if (!init) {
    snprintf(why, n, "%s is not an NBA Showtime game library.", path);
    SDL_UnloadObject(so);
    return -1;
  }
  static RecompHostApi api = {
      RECOMP_GAME_ABI, sizeof(RecompHostApi),
#define FIELD(ret, name, args) name,
      RECOMP_HOST_FUNCS(FIELD)
#undef FIELD
  };
  const RecompGameExports* ex = init(&api);
  if (!ex || ex->abi_version != RECOMP_GAME_ABI || ex->codegen_revision != RECOMP_CODEGEN_REVISION ||
      !ex->func_table) {
#ifdef __ANDROID__
    forget_built_marker();
#endif
    snprintf(why, n,
             "This version of NBA Showtime needs its game files rebuilt.\n\n"
#ifdef __ANDROID__
             "Start the app again: it builds the game from your ROM set. (If you copied nbagame-" ANDROID_ABI
             ".so to the app's folder from a computer, build it again with this version's launcher, or delete it.) "
#else
             "Run the launcher that came with this version and build into the same folder. "
#endif
             "(game files: interface %u, revision %u; this version expects %u, %u)",
             ex ? ex->abi_version : 0, ex ? ex->codegen_revision : 0, RECOMP_GAME_ABI,
             RECOMP_CODEGEN_REVISION);
    SDL_UnloadObject(so);
    return -2;
  }
  recomp_game = ex; /* the library stays loaded for the life of the process */
  return 0;
}
