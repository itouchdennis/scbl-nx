# scbl-nx: the Switch build (devkitA64, libnx): SwitchWakerHD's deko3d renderer and libnx host, and the NRO.
#   cmake -S . -B build/switch -G Ninja -DCMAKE_TOOLCHAIN_FILE=$DEVKITPRO/cmake/Switch.cmake
#   ninja -C build/switch            -> build/switch/scbl.nro
# The parts of SwitchWakerHD's host that belong to Wind Waker (its settings menu, Prepare graphics, mods, the
# update notice...) are not built; runtime/src/scbl/stubs_switch.cpp answers for them.

macro(scbl_switch_sources)
  # desktop-only sources of the common list
  list(FILTER RUNTIME_SOURCES EXCLUDE REGEX "(wayland_startup|stubs_vulkan)\\.cpp$")
  list(APPEND RUNTIME_SOURCES ${R}/scbl/stubs_switch.cpp ${R}/scbl/crash_switch.cpp ${R}/scbl/pgo_scbl.cpp ${R}/platform/saltynx_switch.cpp)
  # the decompiler's OpenGL mode (deko3d translates its GLSL with uam, docs/deko3d-plan.md)
  target_compile_definitions(cemu_latte PUBLIC ENABLE_OPENGL=1)
  file(GLOB DEKO3D_SOURCES CONFIGURE_DEPENDS ${R}/gfx/deko/*.cpp)
  list(APPEND GX2_SOURCES ${R}/gfx/renderer.cpp ${R}/gfx/display_modes.cpp ${DEKO3D_SOURCES}
       ${R}/platform/input_switch.cpp ${R}/platform/audio_out_switch.cpp ${R}/audio_out.cpp
       ${R}/platform/core_switch.cpp ${R}/platform/posix_stubs_switch.cpp ${R}/platform/settings_ini.cpp
       ${R}/input_map.cpp ${R}/platform/thread_sampler_switch.cpp)
  add_subdirectory(runtime/third_party/uam EXCLUDE_FROM_ALL)
  add_subdirectory(runtime/third_party/deko3d EXCLUDE_FROM_ALL)
  # no frame-pointer setup in each of the ~200,000 recompiled functions (code size: the Switch's caches are small)
  target_compile_options(gamecode PRIVATE -fomit-frame-pointer)
endmacro()

macro(scbl_switch_executable)
  target_compile_definitions(scbl PRIVATE WWHD_HAS_DEKO3D=1)
  target_include_directories(scbl PRIVATE runtime/third_party/imgui)
  target_sources(scbl PRIVATE runtime/third_party/imgui/imgui.cpp runtime/third_party/imgui/imgui_draw.cpp
                 runtime/third_party/imgui/imgui_tables.cpp runtime/third_party/imgui/imgui_widgets.cpp)
  target_compile_definitions(scbl PRIVATE IMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS)
  # the renderer's own shaders (text, present, imgui...), compiled by uam at build time and embedded
  file(GLOB DEKO3D_SHADERS CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/runtime/src/gfx/deko/shaders/*.glsl)
  set(_dksh)
  foreach(_glsl ${DEKO3D_SHADERS})
    get_filename_component(_name ${_glsl} NAME_WE)
    if(_name MATCHES "_vsh$")
      set(_stage vert)
    else()
      set(_stage frag)
    endif()
    nx_add_shader_program(dksh_${_name} ${_glsl} ${_stage} OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/dksh/${_name}.dksh)
    list(APPEND _dksh dksh_${_name})
  endforeach()
  dkp_add_embedded_binary_library(deko_shaders ${_dksh})
  target_link_libraries(scbl PRIVATE deko_shaders deko3d_release uamlib)
  # abort() into the session log first (scbl/crash_switch.cpp)
  target_link_options(scbl PRIVATE -Wl,--wrap=abort)

  nx_generate_nacp(${CMAKE_CURRENT_BINARY_DIR}/scbl.nacp NAME "Splinter Cell Blacklist" AUTHOR "scbl-nx"
                   VERSION "${PROJECT_VERSION}")
  # (scbl-nx) SCBL_ICON: your own 256x256 JPEG for the Homebrew Menu (none is shipped: the game's art is not ours)
  set(SCBL_ICON "" CACHE FILEPATH "a 256x256 JPEG for the NRO's icon (optional)")
  if(SCBL_ICON AND EXISTS "${SCBL_ICON}")
    nx_create_nro(scbl NACP ${CMAKE_CURRENT_BINARY_DIR}/scbl.nacp ICON "${SCBL_ICON}")
  else()
    nx_create_nro(scbl NACP ${CMAKE_CURRENT_BINARY_DIR}/scbl.nacp)
  endif()
endmacro()

# (scbl-nx) profile-guided optimisation (docs/pgo.md describes SwitchWakerHD's; this is the simpler one of this port):
#   SCBL_PGO=GEN  the game code and the runtime are instrumented; L+R+ZL+ZR (and every SCBL_PGO_AUTO seconds, 300)
#                 writes the counters to sdmc:/switch/scbl/pgo/*.gcda (runtime/src/scbl/pgo_scbl.cpp). Slow; training only.
#   SCBL_PGO=USE  compiled with the .gcda files in SCBL_PGO_DIR (copied from the SD card).
# The .gcda names are the objects' paths relative to the build folder (-fprofile-prefix-path): train and use in two
# folders of build/ (build/switch-pgo-gen, build/switch-pgo-use) from the same generated code.
set(SCBL_PGO "OFF" CACHE STRING "Switch: profile-guided optimisation: OFF, GEN or USE")
set(SCBL_PGO_DIR "${CMAKE_SOURCE_DIR}/build/pgo" CACHE PATH "SCBL_PGO=USE: the .gcda files from sdmc:/switch/scbl/pgo")
macro(scbl_switch_pgo)
  if(SCBL_PGO STREQUAL "GEN")
    # not atomic (three cores, a few lost increments change no layout); no value profiling: its counters are
    # thread-local and libgcov reads tpidr_el0, which Horizon leaves 0 (SwitchWakerHD's docs/pgo.md)
    set(_pgo -fprofile-prefix-path=${CMAKE_BINARY_DIR} -fprofile-generate=/pgo -fprofile-update=single -fno-profile-values)
    target_compile_options(gamecode PRIVATE ${_pgo})
    target_compile_options(scbl PRIVATE ${_pgo})
    target_compile_definitions(scbl PRIVATE SCBL_PGO_GEN=1)
    target_link_options(scbl PRIVATE -fprofile-generate)
    message(STATUS "SCBL_PGO=GEN: instrumented training build")
  elseif(SCBL_PGO STREQUAL "USE")
    if(NOT IS_DIRECTORY "${SCBL_PGO_DIR}")
      message(FATAL_ERROR "SCBL_PGO=USE: ${SCBL_PGO_DIR} is not a folder (copy sdmc:/switch/scbl/pgo there)")
    endif()
    # GCC's -fprofile-use defaults unroll, peel and tail-duplicate (+29% hot code in SwitchWakerHD): off
    set(_pgo -fprofile-prefix-path=${CMAKE_BINARY_DIR} -fprofile-use=${SCBL_PGO_DIR} -fprofile-correction
             -fprofile-partial-training -Wno-missing-profile -Wno-coverage-mismatch -fno-tracer -fno-unroll-loops
             -fno-peel-loops)
    target_compile_options(gamecode PRIVATE ${_pgo})
    target_compile_options(scbl PRIVATE ${_pgo})
    message(STATUS "SCBL_PGO=USE: profile ${SCBL_PGO_DIR}")
  elseif(NOT SCBL_PGO STREQUAL "OFF")
    message(FATAL_ERROR "SCBL_PGO must be OFF, GEN or USE")
  endif()
endmacro()
