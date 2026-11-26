# scbl-nx: Splinter Cell Blacklist (Wii U) recompiled. The runtime is SwitchWakerHD's (centollOS, MPL-2.0) without
# its Wind Waker parts; cmake/wwhd-CMakeLists.txt.ref is its full build, kept for reference while they come over.
cmake_minimum_required(VERSION 3.20)
set(CMAKE_C_COMPILER clang CACHE STRING "")
set(CMAKE_CXX_COMPILER clang++ CACHE STRING "")
project(scbl VERSION 0.0.1 LANGUAGES C CXX)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
find_package(Threads REQUIRED)
find_package(ZLIB REQUIRED)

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
  ${R}/write_watch.cpp ${R}/scbl/stubs.cpp ${R}/scbl/write_trace.cpp ${R}/scbl/heap_check.cpp ${R}/hle/scbl_coreinit.cpp ${R}/hle/scbl_offline.cpp
  ${R}/render_prof.cpp ${R}/perf_metrics.cpp)
file(GLOB GX2_SOURCES CONFIGURE_DEPENDS ${R}/gx2/*.cpp)
list(APPEND GX2_SOURCES ${R}/scbl/null_backend.cpp)
set_source_files_properties(${GX2_SOURCES} PROPERTIES COMPILE_OPTIONS "-include;${CEMU_DIR}/cemu_shim.h")
add_executable(scbl ${RUNTIME_SOURCES} ${GX2_SOURCES})
target_include_directories(scbl PRIVATE runtime/include ${R} ${R}/gx2 runtime/third_party/fmt/include)
target_compile_options(scbl PRIVATE -fno-strict-aliasing -w)
target_link_libraries(scbl PRIVATE gamecode cemu_latte ZLIB::ZLIB Threads::Threads ${CMAKE_DL_LIBS})
