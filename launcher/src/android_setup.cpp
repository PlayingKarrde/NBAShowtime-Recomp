// The Android app's setup (libnbasetup.so, called from Setup.java): the launcher's build, run on
// the device. It takes the ROM set the player picked, installs the data in the app's folder,
// recompiles the game and compiles it with the Zig packaged in the app. See docs/android.md.
#include <jni.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <exception>
#include <thread>

#include "builder.h"
#include "recomp_version.h"

extern "C" {
// What the game library is compiled with, kept inside this library (cmake/embed.cmake).
extern const unsigned char nba_asset_recomp_h[], nba_asset_recomp_version_h[], nba_asset_game_module_c[];
extern const size_t nba_asset_recomp_h_size, nba_asset_recomp_version_h_size, nba_asset_game_module_c_size;
}

namespace {

BuildState g_state;
size_t g_log_sent = 0;  // lines of g_state.log already handed to the screen

#if defined(__aarch64__)
const Target kTarget = Target::AndroidArm64;
#else
const Target kTarget = Target::AndroidX64;
#endif

std::string str(JNIEnv* env, jstring s) {
  if (!s) return {};
  const char* c = env->GetStringUTFChars(s, nullptr);
  std::string out = c ? c : "";
  if (c) env->ReleaseStringUTFChars(s, c);
  return out;
}

// A file named after the game library's interface and codegen revision, written next to the
// library: the app starts the game when it is there, and shows the setup when it is not (a new
// install, or an update that needs the game rebuilt).
std::string marker_name() {
  return "built-" + std::to_string(RECOMP_GAME_ABI) + "." + std::to_string(RECOMP_CODEGEN_REVISION) + ".txt";
}

// One compiler process per CPU, but no more than the memory allows: the largest files take
// several hundred MB each.
int compile_jobs() {
  const int cpus = std::max(1, static_cast<int>(std::thread::hardware_concurrency()));
  const long long mem = static_cast<long long>(sysconf(_SC_PHYS_PAGES)) * sysconf(_SC_PAGESIZE);
  return std::clamp(static_cast<int>(mem / (900ll << 20)), 1, cpus);
}

std::string missing_parts(const RomSet& rs) {
  std::string s = "This is not the NBA Showtime ROM set. Not found in it:";
  if (!rs.bios.found) s += "\n- the BIOS ROM (showtime_mar15_1999.u27)";
  if (!rs.sound.found) s += "\n- the sound ROM (vegassio.bin)";
  if (!rs.disk.found) s += "\n- the hard disk image (nbashowt.chd)";
  for (const auto& n : rs.notes) s += "\n" + n;
  return s;
}

// Returns the reason it failed, or nothing.
std::string run(const std::string& rom, const fs::path& shared, const fs::path& own, const fs::path& work,
                const std::string& zig, const std::string& zig_lib) {
  BuildState& st = g_state;
  std::error_code ec;
  fs::create_directories(work, ec);

  st.set_step("Checking the ROM set", 0.0f);
  BuildOptions opt;
  opt.roms = scan_romset(rom);
  if (!opt.roms.complete()) return missing_parts(opt.roms);

  Toolchain tc;
  tc.include_dir = work / "include";
  tc.module_src = work / "module" / "game_module.c";
  fs::create_directories(tc.include_dir, ec);
  fs::create_directories(tc.module_src.parent_path(), ec);
  if (!write_file(tc.include_dir / "recomp.h", nba_asset_recomp_h, nba_asset_recomp_h_size) ||
      !write_file(tc.include_dir / "recomp_version.h", nba_asset_recomp_version_h, nba_asset_recomp_version_h_size) ||
      !write_file(tc.module_src, nba_asset_game_module_c, nba_asset_game_module_c_size))
    return "cannot write to " + u8(work) + " (is the storage full?)";

  // Zig finds its support files and keeps its cache where it is told to; an app has no home folder.
  const std::string cache = u8(work / "zig-cache");
  setenv("ZIG_LIB_DIR", zig_lib.c_str(), 1);
  setenv("ZIG_GLOBAL_CACHE_DIR", cache.c_str(), 1);
  setenv("ZIG_LOCAL_CACHE_DIR", cache.c_str(), 1);
  setenv("HOME", u8(work).c_str(), 1);
  tc.zig = zig;
  std::string out;
  int code = -1;
  if (!run_process({zig, "version"}, out, code) || code != 0)
    return "The compiler does not run on this device.\n" + out;
  tc.zig_version = out.substr(0, out.find_first_of("\r\n"));

  opt.target = kTarget;
  opt.install_dir = shared;
  opt.work_dir = work / "build";
  opt.library = own / "libnbagame.so";
  opt.jobs = compile_jobs();
  const fs::path marker = own / marker_name();
  fs::remove(marker, ec);
  if (!run_build(opt, tc, st)) {
    std::lock_guard<std::mutex> lk(st.m);
    for (auto it = st.log.rbegin(); it != st.log.rend(); ++it)
      if (it->rfind("ERROR: ", 0) == 0) return it->substr(7);
    return "the build failed";
  }
  const std::string info = "zig " + tc.zig_version + "\n";
  if (!write_file(marker, info.data(), info.size())) return "cannot write " + u8(marker);
  return {};
}

}  // namespace

#define SETUP(ret, name) extern "C" JNIEXPORT ret JNICALL Java_io_github_playingkarrde_nbashowtime_Setup_##name

SETUP(jstring, marker)(JNIEnv* env, jclass) { return env->NewStringUTF(marker_name().c_str()); }

SETUP(jstring, abi)(JNIEnv* env, jclass) { return env->NewStringUTF(android_abi(kTarget)); }

// Runs the whole setup on the calling thread. `rom` is a path, or "fd:<n>/<name>" for an open
// descriptor. Returns null when the game is ready, else the reason.
SETUP(jstring, run)(JNIEnv* env, jclass, jstring rom, jstring shared_dir, jstring own_dir, jstring work_dir,
                    jstring zig, jstring zig_lib) {
  BuildState& st = g_state;
  {
    std::lock_guard<std::mutex> lk(st.m);
    st.log.clear();
    st.step.clear();
    st.progress = 0;
    g_log_sent = 0;
  }
  st.failed = false, st.finished = false, st.cancel = false;
  st.running = true;
  std::string err;
  try {
    err = run(str(env, rom), str(env, shared_dir), str(env, own_dir), str(env, work_dir), str(env, zig),
              str(env, zig_lib));
  } catch (const std::exception& e) {
    err = e.what();
  }
  st.running = false;
  st.finished = true;
  return err.empty() ? nullptr : env->NewStringUTF(err.c_str());
}

SETUP(void, cancel)(JNIEnv*, jclass) { g_state.cancel = true; }

SETUP(jfloat, progress)(JNIEnv*, jclass) {
  std::lock_guard<std::mutex> lk(g_state.m);
  return g_state.progress;
}

SETUP(jstring, step)(JNIEnv* env, jclass) {
  std::lock_guard<std::mutex> lk(g_state.m);
  return env->NewStringUTF(g_state.step.c_str());
}

// The log lines added since the last call, one per line.
SETUP(jstring, log)(JNIEnv* env, jclass) {
  std::string out;
  {
    std::lock_guard<std::mutex> lk(g_state.m);
    for (; g_log_sent < g_state.log.size(); ++g_log_sent) out += g_state.log[g_log_sent] + "\n";
  }
  // Compiler output may hold bytes that are not Java's modified UTF-8.
  for (auto& c : out)
    if (static_cast<unsigned char>(c) >= 0x80 || c == 0) c = '?';
  return env->NewStringUTF(out.c_str());
}
