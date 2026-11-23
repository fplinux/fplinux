# SPDX-License-Identifier: GPL-2.0-only
cmake_minimum_required(VERSION 3.18)
project(fplinux-text-shaping LANGUAGES C)

set(BUILD_SHARED_LIBS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
add_compile_options(-ffunction-sections -fdata-sections)

option(FPLINUX_BUILD_FONT_ATLAS "Build the native font atlas generator" OFF)
if(FPLINUX_BUILD_FONT_ATLAS)
  set(FT_DISABLE_ZLIB ON)
  set(FT_DISABLE_BZIP2 ON)
  set(FT_DISABLE_PNG ON)
  set(FT_DISABLE_HARFBUZZ ON)
  set(FT_DISABLE_BROTLI ON)
  add_subdirectory("${FREETYPE_SOURCE}" freetype EXCLUDE_FROM_ALL)
  target_include_directories(freetype PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
  target_compile_definitions(freetype PRIVATE
    FT_CONFIG_MODULES_H="bangla-ftmodule.h"
    FT_CONFIG_OPTIONS_H="bangla-ftoption.h"
  )
  add_executable(font-atlas font-atlas.c)
  set_target_properties(font-atlas PROPERTIES
    C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF
  )
  target_compile_options(font-atlas PRIVATE -Wall -Wextra -Werror)
  target_link_libraries(font-atlas PRIVATE freetype)
  return()
endif()

enable_language(CXX)
set(HB_BUILD_SUBSET OFF)
set(HB_BUILD_RASTER OFF)
set(HB_BUILD_VECTOR OFF)
set(HB_BUILD_GPU OFF)
add_subdirectory("${HARFBUZZ_SOURCE}" harfbuzz EXCLUDE_FROM_ALL)
target_compile_definitions(harfbuzz PRIVATE HB_LEAN HB_MINI HB_MINIMIZE_MEMORY_USAGE)

find_package(Threads REQUIRED)
# HarfBuzz uses C++ for compilation and does not require a C++ runtime.
set(CMAKE_CXX_IMPLICIT_LINK_LIBRARIES m)
set(FPLINUX_UTF8_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/fplinux-utf8.c"
    CACHE FILEPATH "Shared UTF-8 decoder source")
set(FPLINUX_UTF8_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}"
    CACHE PATH "Shared UTF-8 decoder include directory")
add_library(fplinux-text-shaping SHARED fplinux-text-shaping.c "${FPLINUX_UTF8_SOURCE}")
target_include_directories(fplinux-text-shaping PRIVATE "${FPLINUX_UTF8_INCLUDE_DIR}")
if(DEFINED FPLINUX_TEXT_FONT_DIR)
  target_compile_definitions(fplinux-text-shaping PRIVATE
    FPLINUX_TEXT_FONT_DIR="${FPLINUX_TEXT_FONT_DIR}"
  )
endif()
set_target_properties(fplinux-text-shaping PROPERTIES
  C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF
  LINKER_LANGUAGE C
  SOVERSION 1
  LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/fplinux-text-shaping.map"
)
target_compile_options(fplinux-text-shaping PRIVATE -Wall -Wextra -Werror)
target_link_libraries(fplinux-text-shaping PRIVATE harfbuzz Threads::Threads)
target_link_options(fplinux-text-shaping PRIVATE
  -Wl,--gc-sections
  -Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/fplinux-text-shaping.map
  -Wl,--no-undefined
)
