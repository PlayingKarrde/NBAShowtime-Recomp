// nbalauncher: builds a playable NBA Showtime from the user's own ROM set. It is only needed
// once: the result is a standalone folder with the game executable and its data.
//
// usage: nbalauncher                                   (window)
//        nbalauncher --rom PATH --out DIR [--target android] [--keep-build] [--jobs N]
//        (no window: prints "progress <0..1> <step>" lines; exit codes below and in
//        docs/launcher.md; --target android makes the game files for the Android app)
#include <algorithm>
#include <cfloat>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <thread>

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include "builder.h"
#include "imgui.h"
#include "imgui_impl_sdl3.h"
#include "imgui_impl_sdlrenderer3.h"

extern "C" {
extern const unsigned char nba_asset_font_body[], nba_asset_font_display[];
extern const size_t nba_asset_font_body_size, nba_asset_font_display_size;
}

namespace {

// A packaged release is built where it was unpacked: the engine is already there, and unpacking
// a newer release over the folder updates it. A developer build installs to ~/Games instead.
fs::path default_install_dir() {
  std::error_code ec;
  if (fs::exists(launcher_dir() / "engine" / "module" / "game_module.c", ec)) return launcher_dir();
  const char* home = SDL_GetUserFolder(SDL_FOLDER_HOME);
  return (home ? from_u8(home) : launcher_dir()) / "Games" / "NBA Showtime";
}

// Command-line exit codes (also listed in docs/launcher.md).
enum : int {
  kExitOk = 0,
  kExitBuildFailed = 1,
  kExitUsage = 2,
  kExitBadRomSet = 3,   // the ROM set is missing a file, or is a different game or version
  kExitNoToolchain = 4, // the release is incomplete: no engine, game library sources or Zig
};

void print_romset(const RomSet& rs) {
  std::printf("BIOS:      %s\n", rs.bios.found ? rs.bios.where.c_str() : "MISSING (showtime_mar15_1999.u27)");
  std::printf("Sound ROM: %s\n", rs.sound.found ? rs.sound.where.c_str() : "MISSING (vegassio.bin)");
  std::printf("Disk:      %s\n", rs.disk.found ? rs.disk.where.c_str() : "MISSING (nbashowt.chd)");
  for (const auto& n : rs.notes) std::printf("note: %s\n", n.c_str());
}

int run_cli(int argc, char** argv) {
  fs::path rom, out = default_install_dir();
  BuildOptions opt;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    const char* next = i + 1 < argc ? argv[i + 1] : nullptr;
    if (a == "--rom" && next) rom = from_u8(argv[++i]);
    else if (a.rfind("--rom=", 0) == 0) rom = from_u8(a.substr(6).c_str());
    else if (a == "--out" && next) out = from_u8(argv[++i]);
    else if (a.rfind("--out=", 0) == 0) out = from_u8(a.substr(6).c_str());
    else if (a == "--jobs" && next) opt.jobs = std::atoi(argv[++i]);
    else if (a == "--keep-build") opt.keep_build_files = true;
    else if ((a == "--target" && next) || a.rfind("--target=", 0) == 0) {
      const std::string t = a == "--target" ? argv[++i] : a.substr(9);
      if (t == "android") opt.target = Target::AndroidArm64;
      else if (t == "android-x86_64") opt.target = Target::AndroidX64;  // emulators
      else if (t != "native") {
        std::fprintf(stderr, "--target is native, android or android-x86_64\n");
        return kExitUsage;
      }
    } else {
      std::fprintf(stderr, "usage: nbalauncher [--rom PATH --out DIR [--target android] [--keep-build] [--jobs N]]\n");
      return kExitUsage;
    }
  }
  if (rom.empty()) {
    std::fprintf(stderr, "--rom is required\n");
    return kExitUsage;
  }
  std::printf("progress 0.00 Checking your ROM set\n");
  std::fflush(stdout);
  const Toolchain tc = find_toolchain();
  for (const auto& p : tc.problems) std::fprintf(stderr, "toolchain: %s\n", p.c_str());
  if (!is_android(opt.target) && !tc.engine_problem.empty()) std::fprintf(stderr, "toolchain: %s\n", tc.engine_problem.c_str());
  if (!(is_android(opt.target) ? tc.ok_for_android() : tc.ok())) return kExitNoToolchain;
  opt.roms = scan_romset(rom);
  print_romset(opt.roms);
  if (!opt.roms.complete()) {
    std::fprintf(stderr,
                 "ERROR: %s is not a complete NBA Showtime ROM set. It needs nbashowt.zip (the BIOS and "
                 "sound ROM) and nbashowt.chd (ver 2.0), for example both in one zip.\n",
                 u8(rom).c_str());
    return kExitBadRomSet;
  }
  opt.install_dir = out;
  BuildState st;
  st.echo_stdout = true;
  if (run_build(opt, tc, st)) return kExitOk;
  {
    std::lock_guard<std::mutex> lk(st.m);
    if (!st.log.empty()) std::fprintf(stderr, "%s\n", st.log.back().c_str());
  }
  return kExitBuildFailed;
}

/* ---- window ---- */
// The look follows the in-game menu (src/host/menu.c): navy, blue, gold, and Noto Sans with
// Condensed Black Italic for titles.
constexpr uint32_t kText = 0xE6ECFA, kDim = 0x8D9BBB, kNavy = 0x071233, kGold = 0xFFD23C, kBlueHi = 0x3F82FF,
                   kBlue = 0x2456D8, kBlueLo = 0x0B2E9E, kRed = 0xF0484A, kGreen = 0x5FD068, kAmber = 0xF2B84B;

ImU32 col(uint32_t rgb, float a = 1.0f) {
  return IM_COL32((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255, int(a * 255.0f + 0.5f));
}
ImVec4 colv(uint32_t rgb, float a = 1.0f) { return ImGui::ColorConvertU32ToFloat4(col(rgb, a)); }

ImFont* g_display = nullptr;  // titles and the main buttons

void apply_theme(float scale) {
  ImGuiIO& io = ImGui::GetIO();
  ImFontConfig cfg;
  cfg.FontDataOwnedByAtlas = false;
  io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(nba_asset_font_body), int(nba_asset_font_body_size), 0, &cfg);
  g_display = io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(nba_asset_font_display),
                                             int(nba_asset_font_display_size), 0, &cfg);

  ImGui::StyleColorsDark();
  ImGuiStyle& s = ImGui::GetStyle();
  s.WindowPadding = ImVec2(22, 18);
  s.FramePadding = ImVec2(11, 7);
  s.ItemSpacing = ImVec2(10, 9);
  s.ItemInnerSpacing = ImVec2(8, 6);
  s.FrameRounding = 6;
  s.ChildRounding = 10;
  s.GrabRounding = 6;
  s.PopupRounding = 8;
  s.ScrollbarRounding = 8;
  s.ScrollbarSize = 12;
  s.WindowBorderSize = 0;
  s.ChildBorderSize = 1;
  s.FrameBorderSize = 1;
  s.DisabledAlpha = 0.45f;

  ImVec4* c = s.Colors;
  c[ImGuiCol_Text] = colv(kText);
  c[ImGuiCol_TextDisabled] = colv(kDim);
  c[ImGuiCol_WindowBg] = colv(kNavy);
  c[ImGuiCol_ChildBg] = colv(0x0E1C4C, 0.72f);
  c[ImGuiCol_PopupBg] = colv(0x0A1438);
  c[ImGuiCol_Border] = colv(0x2B3D80);
  c[ImGuiCol_FrameBg] = colv(0x050D28);
  c[ImGuiCol_FrameBgHovered] = colv(0x0A1840);
  c[ImGuiCol_FrameBgActive] = colv(0x0E2052);
  c[ImGuiCol_Button] = colv(0x1B2F6E);
  c[ImGuiCol_ButtonHovered] = colv(0x2748A8);
  c[ImGuiCol_ButtonActive] = colv(kBlue);
  c[ImGuiCol_CheckMark] = colv(kGold);
  c[ImGuiCol_Separator] = colv(0x2B3D80);
  c[ImGuiCol_ScrollbarBg] = colv(0x000000, 0);
  c[ImGuiCol_ScrollbarGrab] = colv(0x2B3D80);
  c[ImGuiCol_ScrollbarGrabHovered] = colv(0x3A52A8);
  c[ImGuiCol_ScrollbarGrabActive] = colv(kBlueHi);
  c[ImGuiCol_TextSelectedBg] = colv(kBlueHi, 0.45f);
  c[ImGuiCol_NavCursor] = colv(kGold);

  s.ScaleAllSizes(scale);
  s.FontScaleDpi = scale;
  s.FontSizeBase = 16.0f;
}

struct App {
  SDL_Window* window = nullptr;
  std::mutex m;  // guards the fields below that dialogs and threads write
  std::string rom_input, install_dir;
  bool rom_dirty = false, install_dirty = false;

  std::unique_ptr<RomSet> roms;
  bool scanning = false;
  std::thread scan_thread;

  std::unique_ptr<Toolchain> tc;
  bool tc_loading = true;
  std::thread tc_thread;

  std::unique_ptr<BuildState> build;
  std::thread build_thread;
  bool keep_build = false;
  int target = 0;        // 0 this computer, 1 Android (chosen in the window)
  int built_target = 0;  // what the last build was for
  bool show_log = false, failure_shown = false;
  std::string status;

  char rom_buf[1024] = {}, dir_buf[1024] = {};
};

void SDLCALL on_rom_picked(void* ud, const char* const* files, int) {
  App* app = static_cast<App*>(ud);
  if (files && files[0]) {
    std::lock_guard<std::mutex> lk(app->m);
    app->rom_input = files[0];
    app->rom_dirty = true;
  }
}

void SDLCALL on_dir_picked(void* ud, const char* const* files, int) {
  App* app = static_cast<App*>(ud);
  if (files && files[0]) {
    std::lock_guard<std::mutex> lk(app->m);
    app->install_dir = files[0];
    app->install_dirty = true;
  }
}

void start_scan(App& app, const std::string& path) {
  if (app.scan_thread.joinable()) app.scan_thread.join();
  app.scanning = true;
  app.roms.reset();
  app.scan_thread = std::thread([&app, path] {
    auto rs = std::make_unique<RomSet>(scan_romset(from_u8(path)));
    std::lock_guard<std::mutex> lk(app.m);
    app.roms = std::move(rs);
    app.scanning = false;
  });
}

void start_build(App& app) {
  if (app.build_thread.joinable()) app.build_thread.join();
  app.build = std::make_unique<BuildState>();
  app.build->running = true;
  app.failure_shown = false;
  app.status.clear();
  BuildOptions opt;
  {
    std::lock_guard<std::mutex> lk(app.m);
    opt.roms = *app.roms;
  }
  opt.install_dir = from_u8(app.dir_buf);
  opt.keep_build_files = app.keep_build;
  opt.target = app.target == 1 ? Target::AndroidArm64 : Target::Native;
  app.built_target = app.target;
  const Toolchain tc = *app.tc;
  BuildState* st = app.build.get();
  app.build_thread = std::thread([st, opt, tc] {
    run_build(opt, tc, *st);
    st->finished = true;
    st->running = false;
  });
}

void draw_check(ImDrawList* dl, ImVec2 c, float r, ImU32 color) {
  const ImVec2 pts[3] = {{c.x - r * 0.45f, c.y + r * 0.02f}, {c.x - r * 0.13f, c.y + r * 0.34f}, {c.x + r * 0.46f, c.y - r * 0.3f}};
  dl->AddPolyline(pts, 3, color, 0, r * 0.24f);
}

// A line with a round tick (ok) or cross, a label and a dimmed detail.
void status_line(bool ok, const char* label, const std::string& detail) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float h = ImGui::GetTextLineHeight(), r = h * 0.5f;
  const ImVec2 c = {p.x + r, p.y + r};
  dl->AddCircleFilled(c, r, col(ok ? kGreen : kRed, 0.22f));
  if (ok) {
    draw_check(dl, c, r, col(kGreen));
  } else {
    const float d = r * 0.36f;
    dl->AddLine({c.x - d, c.y - d}, {c.x + d, c.y + d}, col(kRed), r * 0.24f);
    dl->AddLine({c.x - d, c.y + d}, {c.x + d, c.y - d}, col(kRed), r * 0.24f);
  }
  ImGui::Dummy(ImVec2(h, h));
  ImGui::SameLine();
  ImGui::TextUnformatted(label);
  if (!detail.empty()) {
    ImGui::SameLine();
    ImGui::TextDisabled("%s", detail.c_str());
  }
}

// Width of a row of buttons with these labels, including spacing before each.
float buttons_width(std::initializer_list<const char*> labels) {
  const ImGuiStyle& st = ImGui::GetStyle();
  float w = 0;
  for (const char* l : labels) w += ImGui::CalcTextSize(l).x + st.FramePadding.x * 2 + st.ItemSpacing.x;
  return w;
}

// The window's backdrop and title band; returns the band's height.
float draw_backdrop(const ImGuiViewport* vp, float em) {
  ImDrawList* dl = ImGui::GetBackgroundDrawList();
  const ImVec2 a = vp->Pos, b = {vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y};
  const float h = em * 5.0f;
  dl->AddRectFilledMultiColor(a, b, col(0x0B1D52), col(0x0B1D52), col(0x040A1C), col(0x040A1C));
  dl->AddRectFilledMultiColor(a, {b.x, a.y + h}, col(kBlueLo), col(kNavy), col(kNavy), col(kBlueLo));

  // Slanted stripes on the right, leaning like the italic title.
  if (vp->Size.x > em * 40) {
    const float skew = h * 0.36f;
    float x = b.x - em * 7.5f;
    const struct { float w; ImU32 c; } stripes[] = {{em * 1.5f, col(kRed)}, {em * 0.45f, col(0xFFFFFF)}, {em * 1.5f, col(kBlueHi)}};
    for (const auto& s : stripes) {
      dl->AddQuadFilled({x + skew, a.y}, {x + s.w + skew, a.y}, {x + s.w, a.y + h}, {x, a.y + h}, s.c);
      x += s.w + em * 0.45f;
    }
  }
  dl->AddRectFilled({a.x, a.y + h - em * 0.14f}, {b.x, a.y + h}, col(kGold));

  const float title_px = em * 2.3f;
  const ImVec2 tp = {a.x + em * 1.4f, a.y + em * 0.55f};
  const float w = g_display->CalcTextSizeA(title_px, FLT_MAX, 0, "NBA SHOWTIME ").x;
  dl->AddText(g_display, title_px, {tp.x + em * 0.12f, tp.y + em * 0.12f}, col(0x020818, 0.8f), "NBA SHOWTIME SETUP");
  dl->AddText(g_display, title_px, tp, col(0xFFFFFF), "NBA SHOWTIME");
  dl->AddText(g_display, title_px, {tp.x + w, tp.y}, col(kGold), "SETUP");
  dl->AddText(nullptr, em * 0.95f, {tp.x, a.y + em * 3.15f}, col(0xC3CEEC),
              "Build a playable copy from your own ROM set. You only need to do this once.");
  return h;
}

// A panel for one step: a numbered badge (a tick once the step is done) and a title.
// height 0 fits the content.
void begin_card(const char* id, int number, const char* title, bool done, float height = 0) {
  const float em = ImGui::GetFontSize();
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(em * 1.1f, em * 0.9f));
  ImGui::BeginChild(id, ImVec2(0, height),
                    ImGuiChildFlags_Borders | ImGuiChildFlags_NavFlattened | (height > 0 ? 0 : ImGuiChildFlags_AutoResizeY));
  ImGui::PopStyleVar();

  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float h = em * 1.7f, r = h * 0.5f;
  const ImVec2 c = {p.x + r, p.y + r};
  if (done) {
    dl->AddCircleFilled(c, r, col(kGreen));
    draw_check(dl, c, r, col(kNavy));
  } else {
    char n[4];
    std::snprintf(n, sizeof n, "%d", number);
    const float px = em * 1.15f;
    const ImVec2 ts = g_display->CalcTextSizeA(px, FLT_MAX, 0, n);
    dl->AddCircleFilled(c, r, col(kBlue));
    dl->AddText(g_display, px, {c.x - ts.x * 0.5f - px * 0.04f, c.y - ts.y * 0.5f}, col(0xFFFFFF), n);
  }
  const float px = em * 1.3f;
  dl->AddText(g_display, px, {p.x + h + em * 0.6f, p.y + (h - px) * 0.5f}, col(kText), title);
  ImGui::Dummy(ImVec2(ImGui::GetContentRegionAvail().x, h));
}
void end_card() { ImGui::EndChild(); }

// A checkbox the height of a line of text, not of a button.
bool checkbox(const char* label, bool* v) {
  const ImGuiStyle& st = ImGui::GetStyle();
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(st.FramePadding.x * 0.4f, st.FramePadding.y * 0.4f));
  const bool changed = ImGui::Checkbox(label, v);
  ImGui::PopStyleVar();
  return changed;
}

// The big buttons (Build, Play): solid colour, title font.
bool accent_button(const char* label, uint32_t base, uint32_t hover, uint32_t active, uint32_t text) {
  const float em = ImGui::GetFontSize();
  ImGui::PushStyleColor(ImGuiCol_Button, colv(base));
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, colv(hover));
  ImGui::PushStyleColor(ImGuiCol_ButtonActive, colv(active));
  ImGui::PushStyleColor(ImGuiCol_Text, colv(text));
  ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0);
  ImGui::PushFont(g_display, ImGui::GetStyle().FontSizeBase * 1.3f);
  const bool pressed = ImGui::Button(label, ImVec2(em * 9.0f, em * 2.5f));
  ImGui::PopFont();
  ImGui::PopStyleVar();
  ImGui::PopStyleColor(4);
  return pressed;
}

void progress_bar(float fraction, const std::string& step, uint32_t fill) {
  const float em = ImGui::GetFontSize();
  ImGui::TextUnformatted(step.c_str());
  char pct[8];
  std::snprintf(pct, sizeof pct, "%d%%", int(fraction * 100.0f + 0.5f));
  ImGui::SameLine();
  ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(pct).x));
  ImGui::TextDisabled("%s", pct);

  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float w = ImGui::GetContentRegionAvail().x, h = em * 0.6f;
  dl->AddRectFilled(p, {p.x + w, p.y + h}, col(0x050D28), h * 0.5f);
  dl->AddRect(p, {p.x + w, p.y + h}, col(0x2B3D80), h * 0.5f);
  if (fraction > 0) dl->AddRectFilled(p, {p.x + std::max(h, w * std::min(fraction, 1.0f)), p.y + h}, col(fill), h * 0.5f);
  ImGui::Dummy(ImVec2(w, h));
}

void draw(App& app) {
  const ImGuiViewport* vp = ImGui::GetMainViewport();
  const float em = ImGui::GetFontSize();
  const float header = draw_backdrop(vp, em);
  ImGui::SetNextWindowPos(ImVec2(vp->Pos.x, vp->Pos.y + header));
  ImGui::SetNextWindowSize(ImVec2(vp->Size.x, vp->Size.y - header));
  ImGui::Begin("##main", nullptr,
               ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse |
                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground);

  {
    std::lock_guard<std::mutex> lk(app.m);
    if (app.rom_dirty) {
      std::snprintf(app.rom_buf, sizeof app.rom_buf, "%s", app.rom_input.c_str());
      app.rom_dirty = false;
      start_scan(app, app.rom_input);
    }
    if (app.install_dirty) {
      std::snprintf(app.dir_buf, sizeof app.dir_buf, "%s", app.install_dir.c_str());
      app.install_dirty = false;
    }
  }
  const bool building = app.build && app.build->running;
  const bool built = app.build && app.build->finished && !app.build->failed;
  const bool failed = app.build && app.build->finished && app.build->failed;
  bool scanning, have_roms, roms_ok, tc_loading, tc_ok;
  {
    std::lock_guard<std::mutex> lk(app.m);
    scanning = app.scanning;
    have_roms = app.roms != nullptr;
    roms_ok = have_roms && app.roms->complete();
    tc_loading = app.tc_loading;
    tc_ok = app.tc && (app.target == 1 ? app.tc->ok_for_android() : app.tc->ok());
  }

  begin_card("rom", 1, "ROM SET", roms_ok);
  if (!roms_ok) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("The NBA Showtime zip, a MAME rom folder (nbashowt.zip + nbashowt/nbashowt.chd), or any folder "
                       "with those files. You can also drop it on this window.");
    ImGui::PopStyleColor();
  }
  ImGui::BeginDisabled(building);
  ImGui::SetNextItemWidth(-buttons_width({"Choose file...", "Choose folder..."}));
  if (ImGui::InputTextWithHint("##rom", "Path to your ROM set", app.rom_buf, sizeof app.rom_buf,
                               ImGuiInputTextFlags_EnterReturnsTrue) ||
      ImGui::IsItemDeactivatedAfterEdit())
    start_scan(app, app.rom_buf);
  ImGui::SameLine();
  if (ImGui::Button("Choose file...")) {
    static const SDL_DialogFileFilter filters[] = {{"ROM set (zip, chd)", "zip;chd"}, {"All files", "*"}};
    SDL_ShowOpenFileDialog(on_rom_picked, &app, app.window, filters, 2, nullptr, false);
  }
  ImGui::SameLine();
  if (ImGui::Button("Choose folder...")) SDL_ShowOpenFolderDialog(on_rom_picked, &app, app.window, nullptr, false);
  ImGui::EndDisabled();
  {
    std::lock_guard<std::mutex> lk(app.m);
    if (app.scanning) ImGui::TextDisabled("Looking for the ROM files...");
    else if (app.roms) {
      const RomSet& rs = *app.roms;
      // Where each file was found, without repeating the path in the box above.
      const std::string base = app.rom_buf;
      const auto where = [&base](const auto& f) -> std::string {
        if (!f.found) return "not found";
        std::string w = f.where;
        if (!base.empty() && w.compare(0, base.size(), base) == 0) w.erase(0, base.size());
        const size_t start = w.find_first_not_of(" >/\\");
        return start == std::string::npos ? "found" : "in " + w.substr(start);
      };
      status_line(rs.bios.found, "BIOS (showtime_mar15_1999.u27)", where(rs.bios));
      status_line(rs.sound.found, "Sound ROM (vegassio.bin)", where(rs.sound));
      status_line(rs.disk.found, "Hard disk (nbashowt.chd)", where(rs.disk));
      for (const auto& n : rs.notes) ImGui::TextColored(colv(kAmber), "%s", n.c_str());
    }
  }
  end_card();

  begin_card("dir", 2, "INSTALL FOLDER", app.dir_buf[0] != 0);
  ImGui::BeginDisabled(building);
  ImGui::SetNextItemWidth(-buttons_width({"Choose..."}));
  ImGui::InputTextWithHint("##dir", "Where to put the game", app.dir_buf, sizeof app.dir_buf);
  ImGui::SameLine();
  if (ImGui::Button("Choose...")) SDL_ShowOpenFolderDialog(on_dir_picked, &app, app.window, app.dir_buf, false);
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted("Build for");
  ImGui::SameLine();
  ImGui::RadioButton("This computer", &app.target, 0);
  ImGui::SameLine();
  ImGui::RadioButton("Android", &app.target, 1);
  if (app.target == 1) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("Makes the game files for the NBA Showtime app (the APK from the release page): "
                       "nbagame-arm64-v8a.so and the data folder, which you copy to the device.");
    ImGui::PopStyleColor();
  }
  checkbox("Keep build files (generated C code and objects, for debugging)", &app.keep_build);
  ImGui::EndDisabled();
  end_card();

  if (failed && !app.failure_shown) {
    app.show_log = true;
    app.failure_shown = true;
  }
  // With the log open, the last panel takes the rest of the window.
  begin_card("build", 3, "BUILD", built,
             app.build && app.show_log ? std::max(ImGui::GetContentRegionAvail().y, em * 17.0f) : 0);
  {
    std::lock_guard<std::mutex> lk(app.m);
    if (app.tc) {
      for (const auto& p : app.tc->problems) status_line(false, p.c_str(), "");
      if (app.target == 0 && !app.tc->engine_problem.empty()) status_line(false, app.tc->engine_problem.c_str(), "");
    }
  }
  const bool ready = tc_ok && roms_ok && app.dir_buf[0] && !building;
  const float row_y = ImGui::GetCursorPosY(), row_h = em * 2.5f;
  const ImVec2 tall(0, row_h);
  if (built) {
    if (app.built_target == 1) {
      ImGui::TextWrapped("Built for Android. Install the NBA Showtime APK on the device and start it once. Then "
                         "copy nbagame-arm64-v8a.so and the data folder from the install folder to "
                         "Android/data/io.github.playingkarrde.nbashowtime/files/ on the device, and start the app again.");
    } else if (accent_button("PLAY", kGold, 0xFFE07A, 0xE0B020, kNavy)) {
      const fs::path dir = from_u8(app.dir_buf);
      if (!spawn_detached({u8(game_executable(dir))}, dir)) app.status = SDL_GetError();
    }
    if (app.built_target != 1) ImGui::SameLine();
    if (ImGui::Button("Open folder", tall)) SDL_OpenURL(("file://" + std::string(app.dir_buf)).c_str());
    ImGui::SameLine();
    ImGui::BeginDisabled(!ready);
    if (ImGui::Button("Build again", tall)) start_build(app);
    ImGui::EndDisabled();
  } else {
    ImGui::BeginDisabled(!ready);
    if (accent_button(building ? "BUILDING..." : "BUILD", kBlue, kBlueHi, 0x1B44B0, 0xFFFFFF)) start_build(app);
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (building) {
      if (ImGui::Button("Cancel", tall)) app.build->cancel = true;
    } else {
      const char* hint = tc_loading   ? "Checking the compiler..."
                         : !tc_ok     ? "This release is incomplete: download it again."
                         : scanning   ? "Looking for the ROM files..."
                         : !have_roms ? "Choose your ROM set to begin."
                         : !roms_ok   ? "The ROM set is incomplete."
                         : !app.dir_buf[0] ? "Choose an install folder."
                         : failed     ? "Fix the problem below, then try again."
                                      : "Ready to build.";
      ImGui::SetCursorPosY(row_y + (row_h - ImGui::GetTextLineHeight()) * 0.5f);
      ImGui::TextDisabled("%s", hint);
    }
  }

  if (app.build) {
    BuildState& st = *app.build;
    std::string step;
    float progress;
    {
      std::lock_guard<std::mutex> lk(st.m);
      step = st.step;
      progress = st.progress;
    }
    ImGui::Spacing();
    progress_bar(progress, step, built ? kGreen : failed ? kRed : kGold);
    if (built) {
      status_line(true, "NBA Showtime is ready", app.dir_buf);
      ImGui::TextDisabled("You can start it from that folder from now on; the launcher is no longer needed.");
      if (!app.status.empty()) ImGui::TextColored(colv(kRed), "%s", app.status.c_str());
    } else if (failed) {
      status_line(false, "The build failed", "see the log below");
    }
    checkbox("Show build log", &app.show_log);
    if (app.show_log) {
      ImGui::PushStyleColor(ImGuiCol_ChildBg, colv(0x030818));
      ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.85f);
      ImGui::BeginChild("log", ImVec2(0, 0), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
      {
        std::lock_guard<std::mutex> lk(st.m);
        ImGuiListClipper clip;
        clip.Begin(static_cast<int>(st.log.size()));
        while (clip.Step())
          for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i) ImGui::TextUnformatted(st.log[i].c_str());
      }
      if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 4) ImGui::SetScrollHereY(1.0f);
      ImGui::EndChild();
      ImGui::PopFont();
      ImGui::PopStyleColor();
    }
  }
  end_card();
  ImGui::End();
}

int run_window() {
  if (!SDL_Init(SDL_INIT_VIDEO)) {
    std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
    return 1;
  }
  SDL_InitSubSystem(SDL_INIT_GAMEPAD);  // optional: the window also works with a gamepad
  const float scale = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
  App app;
  app.window = SDL_CreateWindow("NBA Showtime Setup", int(880 * scale), int(700 * scale),
                                SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
  if (!app.window) {
    std::fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError());
    return 1;
  }
  SDL_SetWindowMinimumSize(app.window, int(640 * scale), int(480 * scale));
  SDL_Renderer* renderer = SDL_CreateRenderer(app.window, nullptr);
  SDL_SetRenderVSync(renderer, 1);

  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
  apply_theme(scale);
  ImGui_ImplSDL3_InitForSDLRenderer(app.window, renderer);
  ImGui_ImplSDLRenderer3_Init(renderer);

  std::snprintf(app.dir_buf, sizeof app.dir_buf, "%s", u8(default_install_dir()).c_str());
  app.tc_thread = std::thread([&app] {
    auto tc = std::make_unique<Toolchain>(find_toolchain());
    std::lock_guard<std::mutex> lk(app.m);
    app.tc = std::move(tc);
    app.tc_loading = false;
  });

  bool quit = false;
  while (!quit) {
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
      ImGui_ImplSDL3_ProcessEvent(&e);
      if (e.type == SDL_EVENT_QUIT) quit = true;
      if (e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && e.window.windowID == SDL_GetWindowID(app.window)) quit = true;
      if (e.type == SDL_EVENT_DROP_FILE && e.drop.data) on_rom_picked(&app, &e.drop.data, 0);
    }
    if (SDL_GetWindowFlags(app.window) & SDL_WINDOW_MINIMIZED) {
      SDL_Delay(20);
      continue;
    }
    ImGui_ImplSDLRenderer3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
    draw(app);
    ImGui::Render();
    SDL_SetRenderScale(renderer, io.DisplayFramebufferScale.x, io.DisplayFramebufferScale.y);
    SDL_SetRenderDrawColorFloat(renderer, 0.02f, 0.04f, 0.11f, 1.0f);
    SDL_RenderClear(renderer);
    ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);
    SDL_RenderPresent(renderer);
  }
  if (app.build) app.build->cancel = true;
  if (app.build_thread.joinable()) app.build_thread.join();
  if (app.scan_thread.joinable()) app.scan_thread.join();
  if (app.tc_thread.joinable()) app.tc_thread.join();
  ImGui_ImplSDLRenderer3_Shutdown();
  ImGui_ImplSDL3_Shutdown();
  ImGui::DestroyContext();
  SDL_DestroyRenderer(renderer);
  SDL_DestroyWindow(app.window);
  SDL_Quit();
  return 0;
}

}  // namespace

#ifdef _WIN32
// The launcher is a GUI program on Windows. In command-line mode, run from a terminal, it borrows
// that terminal's console so the build log shows; redirected output is left alone.
extern "C" __declspec(dllimport) int __stdcall AttachConsole(unsigned long process_id);
static void attach_parent_console() {
  if (_fileno(stdout) >= 0 && _fileno(stderr) >= 0) return;
  if (!AttachConsole(static_cast<unsigned long>(-1) /* ATTACH_PARENT_PROCESS */)) return;
  if (_fileno(stdout) < 0) std::freopen("CONOUT$", "w", stdout);
  if (_fileno(stderr) < 0) std::freopen("CONOUT$", "w", stderr);
}
#endif

int main(int argc, char** argv) {
#ifdef _WIN32
  if (argc > 1) attach_parent_console();
#endif
  if (argc > 1) return run_cli(argc, argv);
  return run_window();
}
