# scbl-nx: Splinter Cell Blacklist (Wii U) recompiled. The runtime is SwitchWakerHD's (centollOS, MPL-2.0) without
# its Wind Waker parts; cmake/wwhd-CMakeLists.txt.ref is its full build, kept for reference while they come over.
cmake_minimum_required(VERSION 3.20)
if(NOT CMAKE_TOOLCHAIN_FILE)  # (the Switch build brings devkitA64's: -DCMAKE_TOOLCHAIN_FILE=$DEVKITPRO/cmake/Switch.cmake)
  set(CMAKE_C_COMPILER clang CACHE STRING "")
  set(CMAKE_CXX_COMPILER clang++ CACHE STRING "")
endif()
project(scbl VERSION 0.7.4 LANGUAGES C CXX)  # (scbl-nx) the release: shown in the Homebrew Menu (scbl.nacp)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
find_package(Threads REQUIRED)
find_package(ZLIB REQUIRED)
set(SCBL_SWITCH OFF)
if(NINTENDO_SWITCH)
  set(SCBL_SWITCH ON)  # cmake/ScblSwitch.cmake: deko3d, the libnx host, the NRO
endif()

# a diagnostic build (never a release): who writes a guest memory window (runtime/src/scbl/write_trace.cpp)
option(SCBL_WRITE_TRACE "log the writers of the SCBL_WW guest memory window" OFF)
if(SCBL_WRITE_TRACE)
  add_compile_definitions(WWHD_WRITE_WATCH=1)
endif()

# ---- the game's code, recompiled by tools/recomp/recomp.py (stays on your machine)
set(GEN_DIR ${CMAKE_SOURCE_DIR}/build/gen CACHE PATH "recompiler output")
file(GLOB GEN_SOURCES CONFIGURE_DEPENDS ${GEN_DIR}/code_*.c)
if(NOT GEN_SOURCES)
  message(FATAL_ERROR "no generated code in ${GEN_DIR}; run tools/recomp/recomp.py <game>/code/Blacklist.rpx build/gen first")
endif()
add_library(gamecode STATIC ${GEN_SOURCES} ${GEN_DIR}/table.c ${GEN_DIR}/imports.c)
target_include_directories(gamecode PUBLIC runtime/include ${GEN_DIR})
# exact FP semantics: no contraction into FMA, no fast-math; PowerPC integer arithmetic wraps
target_compile_options(gamecode PRIVATE -O3 -ffp-contract=off -fno-strict-aliasing -fwrapv -w)

# ---- vendored Cemu GPU pieces (MPL-2.0): the surface address library and the Latte shader decompiler
set(CEMU_DIR ${CMAKE_SOURCE_DIR}/runtime/third_party/cemu)
file(GLOB_RECURSE CEMU_SOURCES CONFIGURE_DEPENDS ${CEMU_DIR}/*.cpp)
list(FILTER CEMU_SOURCES EXCLUDE REGEX "LatteDecompilerEmitMSL[^/]*\\.cpp$")
add_library(cemu_latte STATIC ${CEMU_SOURCES})
target_include_directories(cemu_latte PUBLIC ${CMAKE_SOURCE_DIR}/runtime/src ${CEMU_DIR} ${CEMU_DIR}/Cafe
                                             ${CMAKE_SOURCE_DIR}/runtime/third_party/fmt/include)
target_compile_options(cemu_latte PRIVATE "SHELL:-include \"${CEMU_DIR}/cemu_shim.h\"" -w -O2)

# ---- the runtime
set(R runtime/src)
set(RUNTIME_SOURCES
  ${R}/scbl_main.cpp ${R}/core.cpp ${R}/threads.cpp ${R}/trace.cpp ${R}/espresso_fp.c
  ${R}/hle/coreinit_mem.cpp ${R}/hle/coreinit_misc.cpp ${R}/hle/os_time.cpp ${R}/hle/erreula.cpp
  ${R}/hle/fs.cpp ${R}/hle/fs_problems.cpp ${R}/hle/padscore.cpp ${R}/hle/swkbd.cpp ${R}/hle/system_stubs.cpp
  ${R}/hle/ax.cpp
  ${R}/game_clock.cpp ${R}/native_quiescence.cpp ${R}/crash_memory.cpp ${R}/fixed_seed.cpp ${R}/main_profile.cpp
  ${R}/write_watch.cpp ${R}/scbl/stubs.cpp ${R}/scbl/stubs_vulkan.cpp ${R}/platform/wayland_startup.cpp ${R}/scbl/write_trace.cpp ${R}/scbl/heap_check.cpp ${R}/scbl/audio_native.cpp ${R}/scbl/graphics_options.cpp ${R}/scbl/havok_native.cpp ${R}/scbl/havok_rays.cpp ${R}/scbl/cheats.cpp ${R}/scbl/gc.cpp ${R}/scbl/ab_test.cpp ${R}/scbl/pad_ui.cpp ${R}/scbl/locked_cache.cpp ${R}/scbl/anim_threads.cpp ${R}/scbl/visibility_hooks.cpp ${R}/scbl/settings_menu.cpp ${R}/scbl/sound_trace.cpp ${R}/hle/scbl_coreinit.cpp ${R}/hle/scbl_offline.cpp
  ${R}/render_prof.cpp ${R}/perf_metrics.cpp)
# the renderer: vulkan (SDL3 window, Linux and Windows) or null (draws nothing: headless runs, CI)
set(SCBL_RENDERER vulkan CACHE STRING "vulkan or null (the Switch: deko3d)")
file(GLOB GX2_SOURCES CONFIGURE_DEPENDS ${R}/gx2/*.cpp)
if(SCBL_SWITCH)
  include(cmake/ScblSwitch.cmake)
  scbl_switch_sources()
elseif(SCBL_RENDERER STREQUAL "null")
  list(APPEND GX2_SOURCES ${R}/scbl/null_backend.cpp)
else()
  find_package(Vulkan 1.3 REQUIRED)
  find_package(glslang CONFIG REQUIRED)
  find_package(SDL3 CONFIG REQUIRED)
  target_compile_definitions(cemu_latte PUBLIC ENABLE_VULKAN=1)  # the decompiler's GLSL emitter
  file(GLOB VULKAN_SOURCES CONFIGURE_DEPENDS ${R}/gfx/vulkan/*.cpp)
  list(APPEND GX2_SOURCES ${R}/gfx/renderer.cpp ${R}/gfx/display_modes.cpp ${VULKAN_SOURCES}
       ${R}/platform/input_sdl.cpp ${R}/platform/mouse_sdl.cpp ${R}/platform/display_rate.cpp
       ${R}/input_map.cpp ${R}/dynres.cpp ${R}/screenshot.cpp ${R}/render_objects.cpp ${R}/tv_pointer.cpp
       ${R}/report_header.cpp ${R}/motion/dsu.cpp ${R}/motion/fusion.cpp ${R}/motion/motion.cpp ${R}/rumble.cpp
       ${R}/cloud_scene.cpp ${R}/background_shaders.cpp ${R}/audio_out.cpp)
endif()
set_source_files_properties(${GX2_SOURCES} PROPERTIES COMPILE_OPTIONS "-include;${CEMU_DIR}/cemu_shim.h")
# (rounds as the game's code does: a fused multiply-add would take other branches, tools/scbl/check_havok_rays.py)
set_source_files_properties(${R}/scbl/havok_rays.cpp PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
add_executable(scbl ${RUNTIME_SOURCES} ${GX2_SOURCES})
target_include_directories(scbl PRIVATE runtime/include ${R} ${R}/gx2 runtime/third_party/fmt/include)
target_compile_options(scbl PRIVATE -fno-strict-aliasing -w)
target_link_libraries(scbl PRIVATE gamecode cemu_latte ZLIB::ZLIB Threads::Threads)
if(NOT SCBL_SWITCH)
  target_link_libraries(scbl PRIVATE ${CMAKE_DL_LIBS})
  # a profile for the Switch build trained on Linux, of the game code in the Switch's form: play, then
  # kill -USR1 <pid> writes it to <build>/pgo; tools/scbl/pgo_collect.py readies it for -DSCBL_PGO=USE.
  # GCC only (-DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++), the same major version as devkitA64's.
  if("${SCBL_PGO}" STREQUAL "GEN")
    target_compile_definitions(gamecode PRIVATE PPC_SWITCH_FORM=1)
    target_compile_definitions(scbl PRIVATE PPC_SWITCH_FORM=1)
    target_compile_options(gamecode PRIVATE -fprofile-prefix-path=${CMAKE_BINARY_DIR}
      -fprofile-generate=${CMAKE_BINARY_DIR}/pgo -fprofile-update=single -fno-profile-values)
    target_sources(scbl PRIVATE ${R}/scbl/pgo_linux.cpp)
    target_link_options(scbl PRIVATE -fprofile-generate)
  endif()
endif()
if(SCBL_SWITCH)
  scbl_switch_executable()
  scbl_switch_pgo()
elseif(NOT SCBL_RENDERER STREQUAL "null")
  # VK_NO_PROTOTYPES: the renderer loads every Vulkan function at run time (gfx/vulkan/loader.h); SDL loads the loader
  target_compile_definitions(scbl PRIVATE WWHD_HAS_VULKAN=1 VK_NO_PROTOTYPES WWHD_SDL_HOST=1)
  target_include_directories(scbl SYSTEM PRIVATE $<TARGET_PROPERTY:Vulkan::Vulkan,INTERFACE_INCLUDE_DIRECTORIES>
                             runtime/third_party/imgui)
  target_link_libraries(scbl PRIVATE glslang::glslang glslang::SPIRV glslang::glslang-default-resource-limits SDL3::SDL3)
  # Dear ImGui's core (the Vulkan renderer's overlay draws with it)
  target_sources(scbl PRIVATE runtime/third_party/imgui/imgui.cpp runtime/third_party/imgui/imgui_draw.cpp
                 runtime/third_party/imgui/imgui_tables.cpp runtime/third_party/imgui/imgui_widgets.cpp)
  # the Vulkan pipeline cache is keyed by the runtime's sources (recipes of an older runtime are not reused)
  include(cmake/PipelineRuntimeIdentity.cmake)
  wwhd_pipeline_runtime_identity("${CMAKE_SOURCE_DIR}" SCBL_PIPELINE_RUNTIME_ID)
  set_property(SOURCE ${R}/gfx/vulkan/backend.cpp APPEND PROPERTY
    COMPILE_DEFINITIONS "WWHD_PIPELINE_RUNTIME_ID=\"${SCBL_PIPELINE_RUNTIME_ID}\"")
endif()
