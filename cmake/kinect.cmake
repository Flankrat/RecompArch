# SPDX-License-Identifier: GPL-3.0-or-later
# ---------------------------------------------------------------- recomparch_kinect (batch 13)
# The Kinect driver library (runtime/motion/kinect_driver.h): recomparch_kinect.dll on Windows,
# librecomparch_kinect.so on Linux, beside the program. The program loads it only after the player
# chose a Kinect mode for a game (runtime/motion/sensor_kinect.cpp); it is never linked into the
# program. Inside it, built from source at pinned commits like the other third-party code:
#   libfreenect  0.7.5  (OpenKinect, Apache-2.0 OR GPL-2.0, used under Apache-2.0): Kinect for Xbox 360
#   libfreenect2 0.2.1  (OpenKinect, Apache-2.0 OR GPL-2.0, used under Apache-2.0): Kinect for Xbox One;
#                       its CPU depth pipeline only (no OpenGL / OpenCL / CUDA / VAAPI)
#   stb_image           (Sean Barrett, public domain OR MIT): the v2's JPEG colour pictures, behind
#                       libfreenect2's TurboJPEG calls (runtime/motion/kinect_driver/turbojpeg_stb.cpp)
# and it links libusb (LGPL-2.1, cmake/libusb.cmake) as a SHARED library of its own,
# libusb-1.0.dll / libusb-1.0.so, so the LGPL code stays in a library a player can replace.
# Windows and Linux (owner ruling K2); not Android (an app reaches USB through Android's
# UsbManager, not usbfs: best-effort, later) and not macOS.
include(FetchContent)
FetchContent_Declare(libfreenect
    URL https://github.com/OpenKinect/libfreenect/archive/09a1f098040d00e6070c18174904547ec31d2774.tar.gz
    URL_HASH SHA256=9c32e8b7fad220ef34e1423fd532a32f6f0df8f782d872bb35d982e90fc359a8
    DOWNLOAD_EXTRACT_TIMESTAMP FALSE)
FetchContent_Declare(libfreenect2
    URL https://github.com/OpenKinect/libfreenect2/archive/fd64c5d9b214df6f6a55b4419357e51083f15d93.tar.gz
    URL_HASH SHA256=4d47aaf2c3c3c64ddcdbe9a9c266b081128074ef7936d1caca3b083b0324f8f1
    DOWNLOAD_EXTRACT_TIMESTAMP FALSE)
FetchContent_Declare(stb
    URL https://github.com/nothings/stb/archive/21866938dc8288aec83f31bb02e655a0d3847cd7.tar.gz
    URL_HASH SHA256=53acae7521c3456309e5ca44a738819040e2c458b1a8e808d2950abbea5e146c
    DOWNLOAD_EXTRACT_TIMESTAMP FALSE)
if(POLICY CMP0169)
    cmake_policy(SET CMP0169 OLD)
endif()
foreach(dep libfreenect libfreenect2 stb)
    FetchContent_GetProperties(${dep})
    if(NOT ${dep}_POPULATED)
        FetchContent_Populate(${dep})   # (only the sources: the targets are made here)
    endif()
endforeach()

if(MSVC_FRONTEND)
    set(_rk_quiet -Wno-everything)
    set(_rk_cxx /EHsc /utf-8)
else()
    set(_rk_quiet -w)
    set(_rk_cxx)
endif()

# ---- libfreenect (C): the camera part of the library (core, cameras, USB, registration; the
# motor / audio files are compiled because core.c refers to them, but only the camera
# subdevice is ever opened)
set(_fn ${libfreenect_SOURCE_DIR})
add_library(rk_freenect STATIC EXCLUDE_FROM_ALL
    ${_fn}/src/core.c ${_fn}/src/tilt.c ${_fn}/src/cameras.c ${_fn}/src/flags.c ${_fn}/src/usb_libusb10.c
    ${_fn}/src/registration.c ${_fn}/src/audio.c ${_fn}/src/loader.c)
target_include_directories(rk_freenect PUBLIC ${_fn}/include PRIVATE ${_fn}/src)
if(WIN32)
    # (libfreenect's own unistd.h stand-in for Windows)
    target_include_directories(rk_freenect PRIVATE ${_fn}/platform/windows)
    target_compile_definitions(rk_freenect PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
target_compile_options(rk_freenect PRIVATE ${_rk_quiet})
target_link_libraries(rk_freenect PUBLIC usb_shared)
set_target_properties(rk_freenect PROPERTIES POSITION_INDEPENDENT_CODE ON)

# ---- libfreenect2 (C++): the CPU pipeline
set(_fn2 ${libfreenect2_SOURCE_DIR})
set(_fn2_gen ${CMAKE_BINARY_DIR}/kinect/libfreenect2_gen)
# config.h as libfreenect2's CMake makes it for this choice of parts
set(PROJECT_VER 0.2.1)
set(PROJECT_VER_MAJOR 0)
set(PROJECT_VER_MINOR 2)
set(LIBFREENECT2_WITH_TURBOJPEG_SUPPORT 1)
set(LIBFREENECT2_THREADING_STDLIB 1)
set(LIBFREENECT2_WITH_CXX11_SUPPORT 1)
configure_file(${_fn2}/include/libfreenect2/config.h.in ${_fn2_gen}/libfreenect2/config.h @ONLY)
unset(PROJECT_VER)
unset(PROJECT_VER_MAJOR)
unset(PROJECT_VER_MINOR)
# export.h (CMake's GenerateExportHeader's macros, for a static library: all empty)
file(WRITE ${_fn2_gen}/libfreenect2/export.h.tmp
    "/* made by cmake/kinect.cmake: libfreenect2 as a static library */\n"
    "#ifndef LIBFREENECT2_EXPORT_H\n#define LIBFREENECT2_EXPORT_H\n"
    "#define LIBFREENECT2_EXPORT\n#define LIBFREENECT2_NO_EXPORT\n#define LIBFREENECT2_DEPRECATED\n"
    "#define LIBFREENECT2_DEPRECATED_EXPORT\n#define LIBFREENECT2_DEPRECATED_NO_EXPORT\n#endif\n")
configure_file(${_fn2_gen}/libfreenect2/export.h.tmp ${_fn2_gen}/libfreenect2/export.h COPYONLY)
add_library(rk_freenect2 STATIC EXCLUDE_FROM_ALL
    ${_fn2}/src/transfer_pool.cpp ${_fn2}/src/event_loop.cpp ${_fn2}/src/usb_control.cpp ${_fn2}/src/allocator.cpp
    ${_fn2}/src/frame_listener_impl.cpp ${_fn2}/src/packet_pipeline.cpp ${_fn2}/src/rgb_packet_stream_parser.cpp
    ${_fn2}/src/rgb_packet_processor.cpp ${_fn2}/src/depth_packet_stream_parser.cpp ${_fn2}/src/depth_packet_processor.cpp
    ${_fn2}/src/cpu_depth_packet_processor.cpp ${_fn2}/src/resource.cpp ${_fn2}/src/command_transaction.cpp
    ${_fn2}/src/registration.cpp ${_fn2}/src/logging.cpp ${_fn2}/src/libfreenect2.cpp
    ${_fn2}/src/turbo_jpeg_rgb_packet_processor.cpp)
target_include_directories(rk_freenect2 PUBLIC ${_fn2}/include ${_fn2_gen}
    PRIVATE ${_fn2}/include/internal ${CMAKE_SOURCE_DIR}/runtime/motion/kinect_driver)
target_compile_options(rk_freenect2 PRIVATE ${_rk_quiet} ${_rk_cxx})
target_link_libraries(rk_freenect2 PUBLIC usb_shared)
set_target_properties(rk_freenect2 PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(NOT WIN32)
    find_package(Threads REQUIRED)
    target_link_libraries(rk_freenect2 PUBLIC Threads::Threads)
endif()

# ---- the driver library itself (GPL: RecompArch's code, partly derived from FRR)
add_library(recomparch_kinect SHARED
    runtime/motion/kinect_driver/driver_main.cpp runtime/motion/kinect_driver/driver_freenect.cpp
    runtime/motion/kinect_driver/driver_freenect2.cpp runtime/motion/kinect_driver/turbojpeg_stb.cpp)
target_include_directories(recomparch_kinect PRIVATE runtime runtime/motion/kinect_driver ${stb_SOURCE_DIR})
target_link_libraries(recomparch_kinect PRIVATE rk_freenect rk_freenect2 usb_shared)
target_compile_options(recomparch_kinect PRIVATE ${_rk_cxx})
if(WIN32)
    target_compile_definitions(recomparch_kinect PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
else()
    target_link_options(recomparch_kinect PRIVATE -static-libstdc++ -static-libgcc)
    # libusb-1.0.so is found beside it
    set_target_properties(recomparch_kinect PROPERTIES BUILD_RPATH "$ORIGIN" INSTALL_RPATH "$ORIGIN" CXX_VISIBILITY_PRESET hidden)
endif()
foreach(t recomparch_kinect usb_shared)
    set_target_properties(${t} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR} RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR}
        RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
        LIBRARY_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR} LIBRARY_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR}
        LIBRARY_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR})
endforeach()

# the licences, beside the program's others (out/licenses)
set(RECOMP_KINECT_LICENSES
    ${_fn}/APACHE20 libfreenect-APACHE20.txt
    ${_fn}/CONTRIB libfreenect-CONTRIB.txt
    ${_fn2}/APACHE20 libfreenect2-APACHE20.txt
    ${_fn2}/CONTRIB libfreenect2-CONTRIB.txt
    ${stb_SOURCE_DIR}/LICENSE stb-LICENSE.txt)
set(_rk_copy)
list(LENGTH RECOMP_KINECT_LICENSES _n)
math(EXPR _last "${_n} - 1")
foreach(i RANGE 0 ${_last} 2)
    math(EXPR j "${i} + 1")
    list(GET RECOMP_KINECT_LICENSES ${i} _from)
    list(GET RECOMP_KINECT_LICENSES ${j} _to)
    list(APPEND _rk_copy COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_from} ${RECOMP_OUT_DIR}/licenses/${_to})
endforeach()
add_custom_command(TARGET recomparch_kinect POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory ${RECOMP_OUT_DIR}/licenses ${_rk_copy})
