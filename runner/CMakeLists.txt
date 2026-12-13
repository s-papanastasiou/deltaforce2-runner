# SPDX-License-Identifier: GPL-2.0-or-later
cmake_minimum_required(VERSION 3.25)
project(df2_runner LANGUAGES C CXX ASM)

# The game runs in the Unicorn x86 emulator (GPL-2.0): a 64-bit build.
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "The runner is a 64-bit program")
endif()

set(DF_VERSION "dev" CACHE STRING "Version string compiled into the runner")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Release (the default): -O3 and link-time optimisation, ~3.5% fewer
# instructions. RelWithDebInfo: the plain -O2 build, for stepping through
# or comparing (cmake -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo). Both
# keep debug symbols, so perf can annotate either.
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_C_FLAGS_RELEASE "-O3 -g -DNDEBUG")
set(CMAKE_CXX_FLAGS_RELEASE "-O3 -g -DNDEBUG")
if(CMAKE_BUILD_TYPE STREQUAL "Release")
  include(CheckIPOSupported)
  check_ipo_supported(RESULT _df_lto OUTPUT _df_lto_why)
  if(_df_lto)
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION ON)
  else()
    message(STATUS "No link-time optimisation: ${_df_lto_why}")
  endif()
endif()
message(STATUS "Build type: ${CMAKE_BUILD_TYPE}")

find_package(PkgConfig REQUIRED)
pkg_check_modules(SDL3 REQUIRED IMPORTED_TARGET sdl3)
# Unicorn, patched (tools/patches; much faster memory writes):
# DF_UNICORN_ROOT names an install of it (the release build's static one,
# tools/release/linux-build.sh); otherwise tools/vendor/unicorn from
# tools/setup_tooling.sh when it is there, else the system's (slow).
set(DF_UNICORN_ROOT "" CACHE PATH "Unicorn install prefix (default: tools/vendor/unicorn or pkg-config)")
set(DF_VENDOR_UNICORN "${CMAKE_CURRENT_SOURCE_DIR}/../tools/vendor/unicorn")
if(DF_UNICORN_ROOT)
  find_path(DF_UNICORN_INCLUDE unicorn/unicorn.h PATHS "${DF_UNICORN_ROOT}/include" NO_DEFAULT_PATH)
  find_library(DF_UNICORN_LIB NAMES unicorn PATHS "${DF_UNICORN_ROOT}/lib" NO_DEFAULT_PATH)
  if(NOT DF_UNICORN_INCLUDE OR NOT DF_UNICORN_LIB)
    message(FATAL_ERROR "Unicorn not found in DF_UNICORN_ROOT=${DF_UNICORN_ROOT}")
  endif()
  add_library(df_unicorn INTERFACE)
  target_include_directories(df_unicorn INTERFACE "${DF_UNICORN_INCLUDE}")
  target_link_libraries(df_unicorn INTERFACE "${DF_UNICORN_LIB}")
  set(DF_UNICORN_H "${DF_UNICORN_INCLUDE}/unicorn/unicorn.h")
  message(STATUS "Unicorn: ${DF_UNICORN_LIB}")
else()
  if(EXISTS "${DF_VENDOR_UNICORN}/lib/pkgconfig/unicorn.pc")
    set(ENV{PKG_CONFIG_PATH} "${DF_VENDOR_UNICORN}/lib/pkgconfig:$ENV{PKG_CONFIG_PATH}")
    set(CMAKE_BUILD_RPATH "${DF_VENDOR_UNICORN}/lib")
    message(STATUS "Unicorn: patched build in tools/vendor/unicorn")
  else()
    message(WARNING "Unicorn: system library (slow writes); run tools/setup_tooling.sh for the patched build")
  endif()
  pkg_check_modules(UNICORN REQUIRED IMPORTED_TARGET unicorn)
  add_library(df_unicorn INTERFACE)
  target_link_libraries(df_unicorn INTERFACE PkgConfig::UNICORN)
  set(DF_UNICORN_H "${DF_VENDOR_UNICORN}/include/unicorn/unicorn.h")
endif()
# The patch's additions: uc_reg_write_batch_intr (no execution-loop restart
# when the interrupt hook sets EIP) and uc_x86_regs32_read/_write_intr (the
# ten registers without the per-register lookup, every crossing into
# native code).
if(EXISTS "${DF_UNICORN_H}")
  file(READ "${DF_UNICORN_H}" _df_uc_h)
  string(FIND "${_df_uc_h}" "uc_reg_write_batch_intr" _df_uc_intr)
  if(NOT _df_uc_intr EQUAL -1)
    set(DF_UNICORN_INTR_WRITE ON)
    message(STATUS "Unicorn: uc_reg_write_batch_intr available")
  endif()
  string(FIND "${_df_uc_h}" "uc_x86_regs32_read" _df_uc_regs32)
  if(NOT _df_uc_regs32 EQUAL -1)
    set(DF_UNICORN_REGS32 ON)
    message(STATUS "Unicorn: uc_x86_regs32_read available")
  endif()
endif()

# The Windows replacement: plain C++ handlers on guest memory, no emulator.
# An OBJECT library, so every handler's registration is linked in (a static
# library would drop translation units nothing refers to by name).
add_library(df_win32 OBJECT
  src/guest_memory.cpp
  src/guest_heap.cpp
  src/log.cpp
  src/win32/api.cpp
  src/win32/process.cpp
  src/win32/kernel32.cpp
  src/win32/kernel32_file.cpp
  src/win32/kernel32_crt.cpp
  src/win32/handles.cpp
  src/win32/files.cpp
  src/win32/user32.cpp
  src/win32/window.cpp
  src/win32/input_map.cpp
  src/win32/gdi32.cpp
  src/win32/winmm.cpp
  src/win32/async.cpp
  src/win32/com.cpp
  src/win32/ddraw.cpp
  src/win32/d3d.cpp
  src/win32/d3d_raster.cpp
  src/win32/wsock32.cpp
  src/win32/gamedlls.cpp
  src/win32/dsound.cpp
  src/audio.cpp
  src/png.cpp
  src/perf.cpp
  src/profile.cpp
  src/settings.cpp
  src/movie.cpp
  src/video.cpp
  src/crt.cpp
  ${CMAKE_CURRENT_BINARY_DIR}/crt_shaders.S
)
target_include_directories(df_win32 PUBLIC src)
target_link_libraries(df_win32 PUBLIC PkgConfig::SDL3)

# The CRT filter's shaders (shaders/, MIT; DOSBox Staging's VGA monitor
# shaders as ported for the Fantasy General runner): compiled to SPIR-V with
# glslang (Fedora: glslang; Ubuntu: glslang-tools) and embedded with .incbin.
find_program(DF_GLSLANG NAMES glslangValidator glslang REQUIRED)
set(DF_SPV_DIR "${CMAKE_CURRENT_BINARY_DIR}/shaders")
set(DF_SPV_FILES)
foreach(shader vga-1080p crt-hyllian)
  set(src "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${shader}.frag")
  set(spv "${DF_SPV_DIR}/${shader}.spv")
  add_custom_command(OUTPUT "${spv}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${DF_SPV_DIR}"
    COMMAND ${DF_GLSLANG} -V "${src}" -o "${spv}"
    DEPENDS "${src}" VERBATIM)
  list(APPEND DF_SPV_FILES "${spv}")
endforeach()
add_custom_target(df_shaders DEPENDS ${DF_SPV_FILES})
add_dependencies(df_win32 df_shaders)
configure_file(src/crt_shaders.S.in crt_shaders.S @ONLY)
set_source_files_properties(${CMAKE_CURRENT_BINARY_DIR}/crt_shaders.S PROPERTIES OBJECT_DEPENDS "${DF_SPV_FILES}")

add_executable(df2-runner
  src/main.cpp
  src/pe_image.cpp
  src/game_config.cpp
  src/game_patches.cpp
  src/game/native.cpp
  src/game/terrain.cpp
  src/game/texture.cpp
  src/game/present.cpp
  src/game/depth_copy.cpp
  src/game/span.cpp
  src/game/mixer.cpp
  src/game/frames.cpp
  src/cpu_unicorn.cpp
  src/game_locate.cpp
  src/inno.cpp
  src/launcher.cpp
  src/launcher_text.cpp
  ${CMAKE_CURRENT_BINARY_DIR}/launcher_fonts.S
)
target_link_libraries(df2-runner PRIVATE df_win32 df_unicorn PkgConfig::SDL3)
target_compile_definitions(df2-runner PRIVATE DF_VERSION="${DF_VERSION}")

# DF_PORTABLE (release builds, tools/release/linux-build.sh): the C++
# runtime linked in, a static Unicorn (DF_UNICORN_ROOT), and SDL3 looked up
# next to the program in lib/ ($ORIGIN), so it runs without system packages.
option(DF_PORTABLE "Self-contained build for a release package" OFF)
if(DF_PORTABLE)
  find_package(Threads REQUIRED)
  target_link_libraries(df2-runner PRIVATE Threads::Threads ${CMAKE_DL_LIBS} rt m)
  target_link_options(df2-runner PRIVATE -static-libgcc -static-libstdc++)
  set_target_properties(df2-runner PROPERTIES BUILD_RPATH "\$ORIGIN/lib" INSTALL_RPATH "\$ORIGIN/lib")
endif()
if(DF_UNICORN_REGS32)
  target_compile_definitions(df2-runner PRIVATE DF_UNICORN_REGS32=1)
endif()
if(DF_UNICORN_INTR_WRITE)
  target_compile_definitions(df2-runner PRIVATE DF_UNICORN_INTR_WRITE=1)
endif()

# The launcher's font (third_party/fonts/README.md), embedded with .incbin,
# drawn with stb_truetype (third_party/stb/README.md).
set(DF_FONTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/fonts")
configure_file(src/launcher_fonts.S.in launcher_fonts.S @ONLY)
set_source_files_properties(${CMAKE_CURRENT_BINARY_DIR}/launcher_fonts.S PROPERTIES OBJECT_DEPENDS
  "${DF_FONTS}/Inter-Regular.ttf;${DF_FONTS}/Inter-SemiBold.ttf")
add_library(stb_truetype STATIC third_party/stb/stb_truetype.c)
target_compile_options(stb_truetype PRIVATE -w)
target_include_directories(df2-runner PRIVATE third_party/stb)
target_link_libraries(df2-runner PRIVATE stb_truetype)
# LZMA decoding for unpacking GOG's installer (third_party/lzma/README.md).
add_library(lzma_dec STATIC third_party/lzma/LzmaDec.c third_party/lzma/Lzma2Dec.c)
target_compile_options(lzma_dec PRIVATE -w)
target_include_directories(df2-runner PRIVATE third_party/lzma)
target_link_libraries(df2-runner PRIVATE lzma_dec)

foreach(t df_win32 df2-runner)
  target_compile_options(${t} PRIVATE -Wall -Wextra -Wno-unused-parameter)
endforeach()

# Decompiled game code: signed arithmetic wraps as on x86 (overflow is
# undefined in C++ otherwise, and the optimizer may assume it away).
file(GLOB DF_GAME_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/game/*.cpp)
set_source_files_properties(${DF_GAME_SOURCES} PROPERTIES COMPILE_OPTIONS "-fwrapv")
