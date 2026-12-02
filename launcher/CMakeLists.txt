# nbalauncher: turns the user's NBA Showtime ROM set into a playable build. It rebuilds the boot
# snapshot from the ROM, recompiles the game to C and compiles it with a bundled Zig toolchain.
cmake_minimum_required(VERSION 3.20)

include(FetchContent)
FetchContent_Declare(imgui
  GIT_REPOSITORY https://github.com/ocornut/imgui.git
  GIT_TAG v1.92.9b
  GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(imgui)

add_library(launcher_imgui STATIC
  ${imgui_SOURCE_DIR}/imgui.cpp
  ${imgui_SOURCE_DIR}/imgui_draw.cpp
  ${imgui_SOURCE_DIR}/imgui_tables.cpp
  ${imgui_SOURCE_DIR}/imgui_widgets.cpp
  ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
  ${imgui_SOURCE_DIR}/backends/imgui_impl_sdlrenderer3.cpp)
target_include_directories(launcher_imgui PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
target_link_libraries(launcher_imgui PUBLIC SDL3::SDL3)

# Boot data that is not in the ROM: the snapshot recipe and the CPU / chip register state at the
# game's entry point, and the recipe for the operator menu program DIAG.EXE (assets/boot, see
# tools/recipe/make_recipe.py).
# Also the window's fonts (assets/fonts): Noto Sans, the in-game menu's typeface.
set(BOOT ${CMAKE_SOURCE_DIR}/assets/boot)
set(FONTS ${CMAKE_SOURCE_DIR}/assets/fonts)
set(EMBED_FILES "entry_recipe=${BOOT}/entry_recipe.bin|entry_regs=${BOOT}/entry_regs.json|entry_nile=${BOOT}/entry_nile.bin|entry_sio=${BOOT}/entry_sio.bin|diag_recipe=${BOOT}/diag_recipe.bin|font_body=${FONTS}/NotoSans-Medium.ttf|font_display=${FONTS}/NotoSans-CondensedBlackItalic.ttf")
add_custom_command(
  OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/boot_assets.c
  COMMAND ${CMAKE_COMMAND} -DOUT=${CMAKE_CURRENT_BINARY_DIR}/boot_assets.c "-DFILES=${EMBED_FILES}"
          -P ${CMAKE_SOURCE_DIR}/cmake/embed.cmake
  DEPENDS ${CMAKE_SOURCE_DIR}/cmake/embed.cmake ${BOOT}/entry_recipe.bin ${BOOT}/entry_regs.json
          ${BOOT}/entry_nile.bin ${BOOT}/entry_sio.bin ${BOOT}/diag_recipe.bin
          ${FONTS}/NotoSans-Medium.ttf ${FONTS}/NotoSans-CondensedBlackItalic.ttf
  VERBATIM)

add_executable(nbalauncher src/main.cpp src/builder.cpp src/romset.cpp src/util.cpp
               ${CMAKE_CURRENT_BINARY_DIR}/boot_assets.c)
target_link_libraries(nbalauncher PRIVATE launcher_imgui recomp_gen chdr_unity SDL3::SDL3)
target_include_directories(nbalauncher PRIVATE ${CMAKE_SOURCE_DIR}/runtime/include) # recomp_version.h

# Developer fallbacks, used when the launcher runs from the build tree rather than a packaged
# release: the engine built here (a trace build has none to offer), the headers and glue file
# in the source tree, and the toolchain/ folder.
set(NBA_SDL3_RUNTIME_NAME "$<IF:$<BOOL:${WIN32}>,SDL3.dll,$<TARGET_SONAME_FILE_NAME:SDL3::SDL3>>")
target_compile_definitions(nbalauncher PRIVATE NBA_DEV_SOURCE_ROOT="${CMAKE_SOURCE_DIR}"
  NBA_SDL3_RUNTIME_NAME="${NBA_SDL3_RUNTIME_NAME}")
set(NBA_HAVE_ENGINE OFF)
if(TARGET nbashowtime AND NOT RECOMP_TRACE_CALLS)
  set(NBA_HAVE_ENGINE ON)
  add_dependencies(nbalauncher nbashowtime)
  target_compile_definitions(nbalauncher PRIVATE
    NBA_DEV_ENGINE_EXE="$<TARGET_FILE:nbashowtime>"
    NBA_DEV_SDL3_LIB="$<TARGET_FILE:SDL3::SDL3>"
    NBA_DEV_SDL3_SONAME=NBA_SDL3_RUNTIME_NAME)
else()
  message(STATUS "launcher: no engine in this build tree (RECOMP_TRACE_CALLS is on); "
                 "it will only work from a packaged release")
endif()
if(WIN32)
  set_target_properties(nbalauncher PROPERTIES WIN32_EXECUTABLE ON)
endif()

# ---- Release layout: cmake --install <build> --prefix dist/<platform> (see docs/launcher.md) ----
# One folder, which is also where the game gets built (by nbalauncher, or by RecompLauncher's
# setup step), so unpacking a newer release over it updates the engine in place:
#   nbashowtime, SDL3            the engine
#   nbalauncher                  builds nbagame + data/ from the player's ROM set
#   recomplauncher.json          how RecompLauncher sets the game up and starts it
#   engine/include/, module/     what the game library is compiled with
#   toolchain/zig/               the compiler
set(NBA_ZIG_DIR "${CMAKE_SOURCE_DIR}/toolchain/zig" CACHE PATH "Zig toolchain to bundle with the launcher")
if(APPLE)
  set_target_properties(nbalauncher PROPERTIES INSTALL_RPATH "@executable_path")
else()
  set_target_properties(nbalauncher PROPERTIES INSTALL_RPATH "$ORIGIN")
endif()
install(TARGETS nbalauncher RUNTIME DESTINATION .)
install(FILES $<TARGET_FILE:SDL3::SDL3> DESTINATION . RENAME ${NBA_SDL3_RUNTIME_NAME})
if(NBA_HAVE_ENGINE)
  install(TARGETS nbashowtime RUNTIME DESTINATION .)
endif()
install(FILES ${CMAKE_SOURCE_DIR}/runtime/include/recomp.h ${CMAKE_SOURCE_DIR}/runtime/include/recomp_version.h
        DESTINATION engine/include)
install(FILES ${CMAKE_SOURCE_DIR}/runtime/module/game_module.c DESTINATION engine/module)
if(EXISTS ${NBA_ZIG_DIR})
  install(DIRECTORY ${NBA_ZIG_DIR}/ DESTINATION toolchain/zig USE_SOURCE_PERMISSIONS)
endif()

# recomplauncher.json, with the setup step's "done" marker named after the game library's
# interface and codegen revision (the launcher writes data/built-<abi>.<revision>.txt): a release
# that needs the game rebuilt makes RecompLauncher run the setup step again.
file(READ ${CMAKE_SOURCE_DIR}/runtime/include/recomp_version.h NBA_VERSION_H)
string(REGEX MATCH "#define RECOMP_GAME_ABI ([0-9]+)" _ "${NBA_VERSION_H}")
set(NBA_GAME_ABI ${CMAKE_MATCH_1})
string(REGEX MATCH "#define RECOMP_CODEGEN_REVISION ([0-9]+)" _ "${NBA_VERSION_H}")
set(NBA_CODEGEN_REVISION ${CMAKE_MATCH_1})
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/runtime/include/recomp_version.h)
configure_file(${CMAKE_SOURCE_DIR}/packaging/recomplauncher.json.in ${CMAKE_BINARY_DIR}/recomplauncher.json @ONLY)
install(FILES ${CMAKE_BINARY_DIR}/recomplauncher.json DESTINATION .)

# On macOS, `cmake --install --strip` and the rpath rewrite invalidate the ad-hoc code signature
# that Apple Silicon needs to run anything: sign the installed programs and SDL3 again.
if(APPLE)
  install(CODE "
    foreach(f nbalauncher nbashowtime ${NBA_SDL3_RUNTIME_NAME})
      if(EXISTS \"\${CMAKE_INSTALL_PREFIX}/\${f}\")
        execute_process(COMMAND codesign --force --sign - \"\${CMAKE_INSTALL_PREFIX}/\${f}\" COMMAND_ERROR_IS_FATAL ANY)
      endif()
    endforeach()")
endif()
