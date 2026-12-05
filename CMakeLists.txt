cmake_minimum_required(VERSION 3.20)
project(NBAShowtimeRecomp LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

if(MSVC)
  add_compile_options(/W4)
else()
  add_compile_options(-Wall -Wextra)
endif()
if(MINGW)
  # Link the C/C++ runtime (libstdc++/libc++, libgcc/libunwind, winpthread) statically, so the
  # engine and launcher need no DLLs besides SDL3.dll.
  add_link_options(-static)
endif()

# Android (see docs/android.md, android/): the engine is built as libmain.so for the APK, and the
# launcher's build (without its window) as libnbasetup.so, which the app runs on the device to
# make the game library from the player's ROM.
if(ANDROID)
  # 16 KB pages (Android 15 and newer devices) need libraries aligned for them.
  add_link_options(-Wl,-z,max-page-size=16384)
  set(NBA_BUILD_LAUNCHER OFF CACHE BOOL "" FORCE)
endif()
add_subdirectory(tools/recomp)

# The online lobby server (room codes, hole punching, relay): standalone, POSIX only.
if(NOT WIN32 AND NOT ANDROID)
  add_executable(nbalobby tools/lobby/nbalobby.c)
endif()

# libchdr (third_party/libchdr, a git submodule) as one unity build: the game reads its CHD with
# it, and the launcher also uses its bundled miniz for zip archives.
set(CHDR_DIR ${CMAKE_SOURCE_DIR}/third_party/libchdr)
add_library(chdr_unity STATIC ${CMAKE_SOURCE_DIR}/third_party/chdr_unity.c)
target_include_directories(chdr_unity PUBLIC ${CHDR_DIR}/include ${CHDR_DIR}/deps/miniz-3.1.2
                           PRIVATE ${CHDR_DIR}/deps/lzma-26.02/include ${CHDR_DIR}/deps/zstd-1.5.7)
target_compile_definitions(chdr_unity PUBLIC MINIZ_ARCHIVE_APIS MINIZ_STDIO)
if(NOT MSVC)
  target_compile_options(chdr_unity PRIVATE -w)
endif()

if(ANDROID)
  # The app's setup: launcher/src without the window, the files the game library is compiled
  # with inside it, and no SDL (launcher/src/android_setup.cpp).
  set(BOOT ${CMAKE_SOURCE_DIR}/assets/boot)
  set(SETUP_EMBED "entry_recipe=${BOOT}/entry_recipe.bin|entry_regs=${BOOT}/entry_regs.json|entry_nile=${BOOT}/entry_nile.bin|entry_sio=${BOOT}/entry_sio.bin|diag_recipe=${BOOT}/diag_recipe.bin|recomp_h=${CMAKE_SOURCE_DIR}/runtime/include/recomp.h|recomp_version_h=${CMAKE_SOURCE_DIR}/runtime/include/recomp_version.h|game_module_c=${CMAKE_SOURCE_DIR}/runtime/module/game_module.c")
  add_custom_command(
    OUTPUT ${CMAKE_BINARY_DIR}/setup_assets.c
    COMMAND ${CMAKE_COMMAND} -DOUT=${CMAKE_BINARY_DIR}/setup_assets.c "-DFILES=${SETUP_EMBED}"
            -P ${CMAKE_SOURCE_DIR}/cmake/embed.cmake
    DEPENDS ${CMAKE_SOURCE_DIR}/cmake/embed.cmake ${BOOT}/entry_recipe.bin ${BOOT}/entry_regs.json
            ${BOOT}/entry_nile.bin ${BOOT}/entry_sio.bin ${BOOT}/diag_recipe.bin
            ${CMAKE_SOURCE_DIR}/runtime/include/recomp.h ${CMAKE_SOURCE_DIR}/runtime/include/recomp_version.h
            ${CMAKE_SOURCE_DIR}/runtime/module/game_module.c
    VERBATIM)
  add_library(nbasetup SHARED launcher/src/android_setup.cpp launcher/src/builder.cpp launcher/src/romset.cpp
              launcher/src/util.cpp ${CMAKE_BINARY_DIR}/setup_assets.c)
  target_include_directories(nbasetup PRIVATE runtime/include)
  target_link_libraries(nbasetup PRIVATE recomp_gen chdr_unity)
endif()

find_package(SDL3 CONFIG QUIET)
if(ANDROID AND NOT SDL3_FOUND)
  # No system SDL3 on Android: build it from source with the engine. android/ passes
  # FETCHCONTENT_SOURCE_DIR_SDL3, since the APK also needs SDL's Java sources from the same tree.
  include(FetchContent)
  set(NBA_SDL3_VERSION 3.4.20 CACHE STRING "SDL3 release built for Android")
  set(SDL_SHARED ON CACHE BOOL "" FORCE)
  set(SDL_STATIC OFF CACHE BOOL "" FORCE)
  set(SDL_TESTS OFF CACHE BOOL "" FORCE)
  set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(SDL3
    URL https://github.com/libsdl-org/SDL/releases/download/release-${NBA_SDL3_VERSION}/SDL3-${NBA_SDL3_VERSION}.tar.gz)
  FetchContent_MakeAvailable(SDL3)
  set(SDL3_FOUND TRUE)
endif()

# ---- Engine, game library and tests ----
# The engine (nbashowtime: runtime + SDL3 host) contains nothing from the ROM. The recompiled game
# is a separate library (nbagame.so / .dll / .dylib) built from generated/ - by the launcher on
# players' machines, or here for development - and loaded at startup. See docs/launcher.md.
option(RECOMP_TRACE_CALLS "Record recompiled function entries in a ring buffer (debugging; links the game statically)" OFF)
# Where the recompiled C is: generated/ for development (nbarecomp), or the launcher's
# <build folder>/.build/generated (nbalauncher --keep-build).
set(NBA_GENERATED_DIR ${CMAKE_SOURCE_DIR}/generated CACHE PATH "Folder with the recompiled game's C code")
file(GLOB GENERATED_SOURCES CONFIGURE_DEPENDS ${NBA_GENERATED_DIR}/*.c)
set(RUNTIME_SOURCES runtime/src/recomp_runtime.c runtime/src/vegas_machine.c runtime/src/ide.c runtime/src/nile.c
    runtime/src/ioasic.c runtime/src/pci.c runtime/src/banshee.c runtime/src/voodoo3d.c runtime/src/raster_sw.c
    runtime/src/voodoo_tex.c runtime/src/widescreen.c runtime/src/sio.c runtime/src/nvram.c runtime/src/proc.c
    runtime/src/adsp2100.c runtime/src/dcs2.c runtime/src/fpu.c)
# The in-game menu's fonts (assets/fonts, made by tools/font/make_menu_font.py), embedded.
set(MENU_FONT ${CMAKE_SOURCE_DIR}/assets/fonts/menu_font.bin)
add_custom_command(
  OUTPUT ${CMAKE_BINARY_DIR}/menu_assets.c
  COMMAND ${CMAKE_COMMAND} -DOUT=${CMAKE_BINARY_DIR}/menu_assets.c "-DFILES=menu_font=${MENU_FONT}"
          -P ${CMAKE_SOURCE_DIR}/cmake/embed.cmake
  DEPENDS ${CMAKE_SOURCE_DIR}/cmake/embed.cmake ${MENU_FONT}
  VERBATIM)
set(HOST_SOURCES src/host/main.c src/host/renderer_gl.c src/host/input.c src/host/settings.c src/host/menu.c src/host/replay.c
    src/host/netplay.c src/host/net_udp.c src/host/cmos_image.c
    src/host/ui_gl.c src/host/touch.c ${CMAKE_BINARY_DIR}/menu_assets.c)
# The lobby server online games use unless the player picks another (Online page, Connection).
# An address or host name, with ":port" if not 7660; empty for none.
set(NBA_DEFAULT_LOBBY "198.84.94.126" CACHE STRING "Built-in lobby server for online play (empty = none)")
set_source_files_properties(src/host/settings.c PROPERTIES COMPILE_DEFINITIONS "NBA_DEFAULT_LOBBY=\"${NBA_DEFAULT_LOBBY}\"")
# Guest float semantics: no FMA contraction (R5000 madd.s is unfused), no strict aliasing games.
set(GAME_CODE_OPTIONS -ffp-contract=off -fno-strict-aliasing -Wno-unused-label -Wno-unused-parameter
    -Wno-tautological-compare) # NaN tests (x != x)

if(SDL3_FOUND AND NOT RECOMP_TRACE_CALLS)
  add_library(recomp_runtime_engine STATIC ${RUNTIME_SOURCES})
  target_include_directories(recomp_runtime_engine PUBLIC runtime/include)
  target_compile_definitions(recomp_runtime_engine PUBLIC RECOMP_ENGINE_DYNAMIC)
  target_compile_options(recomp_runtime_engine PRIVATE -ffp-contract=off)
  target_link_libraries(recomp_runtime_engine PUBLIC chdr_unity)

  if(ANDROID)
    # SDL's activity loads the program as libmain.so and calls its SDL_main.
    add_library(nbashowtime SHARED ${HOST_SOURCES} src/host/game_loader.c)
    set_target_properties(nbashowtime PROPERTIES OUTPUT_NAME main)
  else()
    add_executable(nbashowtime ${HOST_SOURCES} src/host/game_loader.c)
    set_target_properties(nbashowtime PROPERTIES ENABLE_EXPORTS ON) # symbol names in stall reports
  endif()
  target_link_libraries(nbashowtime PRIVATE recomp_runtime_engine SDL3::SDL3 m)
  # Android always renders with OpenGL ES 3.0. On a desktop this runs the same path, for testing.
  option(NBA_GLES "Render with OpenGL ES 3.0 instead of OpenGL 3.3 (testing the Android renderer)" OFF)
  if(NBA_GLES)
    target_compile_definitions(nbashowtime PRIVATE NBA_GLES=1)
  endif()
  if(ANDROID)
  elseif(WIN32)
    target_link_libraries(nbashowtime PRIVATE ws2_32 winmm) # netplay sockets, 1 ms timer
    # A GUI program: no console window behind the game (main.c attaches to a parent terminal).
    set_target_properties(nbashowtime PROPERTIES WIN32_EXECUTABLE ON)
  elseif(APPLE)
    # Installed next to its own copy of SDL3 by the launcher.
    set_target_properties(nbashowtime PROPERTIES INSTALL_RPATH "@executable_path")
  else()
    # Installed next to its own copy of SDL3 by the launcher.
    set_target_properties(nbashowtime PROPERTIES BUILD_RPATH "$ORIGIN" INSTALL_RPATH "$ORIGIN")
  endif()
elseif(NOT SDL3_FOUND)
  message(STATUS "SDL3 not found: the nbashowtime executable is not built")
endif()

if(GENERATED_SOURCES AND ANDROID)
  # The game library, packaged in the APK next to the engine (so "lib" in front of its name).
  add_library(nbagame SHARED ${GENERATED_SOURCES} runtime/module/game_module.c)
  target_include_directories(nbagame PRIVATE runtime/include ${NBA_GENERATED_DIR})
  target_compile_definitions(nbagame PRIVATE RECOMP_GAME_MODULE)
  target_compile_options(nbagame PRIVATE ${GAME_CODE_OPTIONS} -w)
  set_target_properties(nbagame PROPERTIES C_VISIBILITY_PRESET hidden)
  target_link_libraries(nbagame PRIVATE m)
elseif(GENERATED_SOURCES)
  # Static build of the recompiled game, for the smoke test and trace builds.
  add_library(game_recomp STATIC ${GENERATED_SOURCES})
  target_include_directories(game_recomp PUBLIC runtime/include ${NBA_GENERATED_DIR})
  target_compile_options(game_recomp PRIVATE ${GAME_CODE_OPTIONS})

  add_library(recomp_runtime STATIC ${RUNTIME_SOURCES})
  target_include_directories(recomp_runtime PUBLIC runtime/include ${NBA_GENERATED_DIR})
  target_compile_options(recomp_runtime PRIVATE -ffp-contract=off)
  target_link_libraries(recomp_runtime PUBLIC chdr_unity)

  # Standalone: only the I/O ASIC model, no generated code.
  add_executable(ioasic_replay tests/ioasic_replay/ioasic_replay.c runtime/src/ioasic.c
                 runtime/src/dcs2.c runtime/src/adsp2100.c)
  target_include_directories(ioasic_replay PRIVATE runtime/include ${NBA_GENERATED_DIR})

  if(RECOMP_TRACE_CALLS)
    target_compile_definitions(game_recomp PUBLIC RECOMP_TRACE_CALLS)
    target_compile_definitions(recomp_runtime PUBLIC RECOMP_TRACE_CALLS)
  endif()

  add_executable(smoke tests/smoke/smoke.c)
  target_link_libraries(smoke PRIVATE recomp_runtime game_recomp recomp_runtime m)
  set_target_properties(smoke PROPERTIES ENABLE_EXPORTS ON) # symbol names in timeout backtraces

  if(NOT RECOMP_TRACE_CALLS)
    # The game library, as the launcher builds it.
    add_library(nbagame MODULE ${GENERATED_SOURCES} runtime/module/game_module.c)
    target_include_directories(nbagame PRIVATE runtime/include ${NBA_GENERATED_DIR})
    target_compile_definitions(nbagame PRIVATE RECOMP_GAME_MODULE)
    target_compile_options(nbagame PRIVATE ${GAME_CODE_OPTIONS})
    set_target_properties(nbagame PROPERTIES PREFIX "" C_VISIBILITY_PRESET hidden)
    if(APPLE)
      set_target_properties(nbagame PROPERTIES SUFFIX ".dylib")
    endif()
    target_link_libraries(nbagame PRIVATE m)
    if(TARGET nbashowtime)
      add_dependencies(nbashowtime nbagame) # so `cmake --build` gives a runnable pair
    endif()
  elseif(SDL3_FOUND)
    # Trace builds: one executable with the game linked in (the call ring lives in the runtime).
    add_executable(nbashowtime ${HOST_SOURCES})
    target_compile_definitions(nbashowtime PRIVATE NBA_STATIC_GAME)
    target_link_libraries(nbashowtime PRIVATE recomp_runtime game_recomp recomp_runtime SDL3::SDL3 m)
    set_target_properties(nbashowtime PROPERTIES ENABLE_EXPORTS ON)
    if(WIN32)
      target_link_libraries(nbashowtime PRIVATE ws2_32)
    endif()
  endif()
endif()

# ---- The launcher: builds the game library from the player's ROM (SDL3 + Dear ImGui) ----
option(NBA_BUILD_LAUNCHER "Build the launcher (fetches Dear ImGui)" ON)
if(NBA_BUILD_LAUNCHER AND SDL3_FOUND)
  add_subdirectory(launcher)
endif()
