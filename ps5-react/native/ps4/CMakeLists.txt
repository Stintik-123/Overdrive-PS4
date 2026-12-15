# Copyright (C) 2026 half144 and PS5 React contributors
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional attribution term: see LICENSE-ATTRIBUTION.
cmake_minimum_required(VERSION 3.16)
project(ps5-react-ps4 C CXX)
find_package(ZLIB REQUIRED)
find_package(LibLZMA REQUIRED)
find_path(SDL2_INCLUDE_DIR SDL.h PATH_SUFFIXES SDL2)
find_library(SDL2_LIBRARY NAMES SDL2)
if(NOT SDL2_INCLUDE_DIR OR NOT SDL2_LIBRARY)
  message(FATAL_ERROR "SDL2 port not found under OO_PS4_TOOLCHAIN; run packaging/ps4-ports.sh")
endif()
find_path(CURL_INCLUDE_DIR curl/curl.h)
find_library(CURL_LIBRARY NAMES curl)
if(NOT CURL_INCLUDE_DIR OR NOT CURL_LIBRARY)
  message(FATAL_ERROR "curl port not found under OO_PS4_TOOLCHAIN; run packaging/ps4-ports.sh")
endif()
find_path(MBEDTLS_INCLUDE_DIR mbedtls/ssl.h)
find_library(MBEDTLS_LIBRARY NAMES mbedtls)
find_library(MBEDX509_LIBRARY NAMES mbedx509)
find_library(MBEDCRYPTO_LIBRARY NAMES mbedcrypto)
if(NOT MBEDTLS_INCLUDE_DIR OR NOT MBEDTLS_LIBRARY OR NOT MBEDX509_LIBRARY OR NOT MBEDCRYPTO_LIBRARY)
  message(FATAL_ERROR "mbedTLS port not found under OO_PS4_TOOLCHAIN; run packaging/ps4-ports.sh")
endif()
find_path(LIBARCHIVE_INCLUDE_DIR archive.h)
find_library(LIBARCHIVE_LIBRARY NAMES archive)
if(NOT LIBARCHIVE_INCLUDE_DIR OR NOT LIBARCHIVE_LIBRARY)
  message(FATAL_ERROR "libarchive port not found under OO_PS4_TOOLCHAIN; run packaging/ps4-ports.sh")
endif()
find_package(Threads)
get_filename_component(SDL2_PARENT "${SDL2_INCLUDE_DIR}" DIRECTORY)
include_directories("${SDL2_PARENT}")
add_library(harfbuzz STATIC "${HB_ROOT}/src/harfbuzz.cc" "${HB_ROOT}/src/hb-raster-draw.cc" "${HB_ROOT}/src/hb-raster-image.cc")
target_compile_features(harfbuzz PRIVATE cxx_std_17)
target_compile_definitions(harfbuzz PUBLIC HB_TINY HB_HAS_RASTER)
target_compile_options(harfbuzz PRIVATE -fno-exceptions -fno-rtti -w)
target_include_directories(harfbuzz PUBLIC "${HB_ROOT}/src")
add_library(sheenbidi STATIC "${SB_ROOT}/Source/SheenBidi.c")
target_compile_definitions(sheenbidi PRIVATE SB_CONFIG_UNITY)
target_compile_options(sheenbidi PRIVATE -w)
target_include_directories(sheenbidi PUBLIC "${SB_ROOT}/Headers" PRIVATE "${SB_ROOT}/Source")
set(RAREXTRACT_SOURCES "" CACHE STRING "UnRAR library and worker driver sources")
set(RAREXTRACT_DRIVER "" CACHE STRING "Worker driver sources, built as C++20")
if(RAREXTRACT_SOURCES)
  add_library(rarextract STATIC ${RAREXTRACT_SOURCES})
  target_include_directories(rarextract BEFORE PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
  target_include_directories(rarextract SYSTEM PRIVATE "${UNRAR_SOURCE}")
  target_compile_definitions(rarextract PRIVATE _GNU_SOURCE RARDLL SILENT RAR_SMP UNRAR_UTF8_NAMES _FILE_OFFSET_BITS=64 _LARGEFILE_SOURCE RAR_WORKER_INPROCESS)
  target_compile_options(rarextract PRIVATE -w -fexceptions)
  set_source_files_properties(${RAREXTRACT_DRIVER} PROPERTIES COMPILE_OPTIONS "-std=c++20")
endif()
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../ps5" runtime)
add_executable(overdrive-ps4 host.cpp openssl_shim.cpp ../desktop/control.cpp network_platform.cpp
  ../desktop/video_decoder.cpp host_platform.cpp rar_worker_process.cpp package_installer.cpp browser_capture.cpp
  ../shared/network.cpp ../shared/network_api.cpp ../shared/archives.cpp ../shared/archive_writer.cpp
  ../shared/archive_preflight.cpp ../shared/rar5_password.cpp ../shared/archive_api.cpp ../shared/package_api.cpp
  ../shared/pkg_proxy.cpp ../shared/browser_capture_api.cpp ../shared/lan.cpp ../shared/lan_api.cpp
  ../shared/image_loader.cpp ../shared/image_api.cpp ../shared/sound_api.cpp ../shared/audio_sink.cpp
  ../shared/audio_output_api.cpp ../shared/host_api.cpp ../shared/removals.cpp ../shared/video_api.cpp
  "${HUI_ROOT}/src/audio/mixer.cpp" ../shared/frame_stats.cpp ../shared/js_heap.cpp
  ../shared/js_profiler.cpp ../shared/damage_tracker.cpp ../shared/render_workers.cpp ../shared/input_script.cpp
  ../shared/screenshot.cpp ../shared/text_shaper.cpp "${APP_LAYOUT}/assets.generated.c" "${APP_LAYOUT}/sounds.generated.c"
  "${APP_LAYOUT}/bundle.generated.c")
target_compile_features(overdrive-ps4 PRIVATE cxx_std_20)
set_target_properties(overdrive-ps4 PROPERTIES OUTPUT_NAME "overdrive-ps4.elf")
target_compile_options(overdrive-ps4 PRIVATE -Wall -Wextra)
if(RAREXTRACT_SOURCES)
  target_link_libraries(overdrive-ps4 PRIVATE rarextract)
endif()
target_include_directories(overdrive-ps4 BEFORE PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_include_directories(overdrive-ps4 PRIVATE ../shared ../desktop "${APP_GENERATED}" "${STB_IMAGE_DIR}" "${HUI_ROOT}/src" "${ER_ROOT}/engine/text" "${CURL_INCLUDE_DIR}" "${MBEDTLS_INCLUDE_DIR}" "${LIBARCHIVE_INCLUDE_DIR}")
target_compile_definitions(overdrive-ps4 PRIVATE PS5_REACT_FONT_DIR="${APP_GENERATED}/fonts"
  PS5_REACT_WIDTH=${APP_LAYOUT_WIDTH} PS5_REACT_HEIGHT=${APP_LAYOUT_HEIGHT})
if(PS4_REACT_VIDEO AND FFMPEG_PREFIX)
  target_include_directories(overdrive-ps4 BEFORE PRIVATE "${FFMPEG_PREFIX}/include")
  foreach(LIBRARY avformat avcodec swscale swresample avutil)
    target_link_libraries(overdrive-ps4 PRIVATE "${FFMPEG_PREFIX}/lib/lib${LIBRARY}.a")
  endforeach()
  target_link_libraries(overdrive-ps4 PRIVATE "${MBEDTLS_LIBRARY}" "${MBEDX509_LIBRARY}" "${MBEDCRYPTO_LIBRARY}")
endif()
target_link_libraries(overdrive-ps4 PRIVATE "${SDL2_LIBRARY}" "${CURL_LIBRARY}" "${LIBARCHIVE_LIBRARY}"
  "${MBEDTLS_LIBRARY}" "${MBEDX509_LIBRARY}" "${MBEDCRYPTO_LIBRARY}" ZLIB::ZLIB LibLZMA::LibLZMA
  "${OO_PS4_TOOLCHAIN}/lib/libbz2.a" "${OO_PS4_TOOLCHAIN}/lib/libzstd.a"
  er-bridge-quickjs er-software harfbuzz sheenbidi)
if(TARGET Threads::Threads)
  target_link_libraries(overdrive-ps4 PRIVATE Threads::Threads)
endif()
