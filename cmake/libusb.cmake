# SPDX-License-Identifier: GPL-3.0-or-later
# ---------------------------------------------------------------- libusb
# https://libusb.info (LGPL-2.1), downloaded at configure time: talks to real USB devices for
# Wii USB passthrough (runtime/ios/usb/libusb_device.cpp), Dolphin's "Whitelisted USB
# Passthrough Devices". Built as Dolphin's Externals/libusb/CMakeLists.txt builds it: a static
# "usb" library from libusb's own C files, at the commit Dolphin's submodule pins (1.0.29), with
# its config.h made by CMake from Dolphin's config.h.in (cmake/libusb_config.h.in) on Linux and
# libusb's own msvc/config.h on Windows. Windows and Linux; like Dolphin, not the Android app
# (an Android app can't open USB devices through usbfs without the Java USB manager).
include(FetchContent)
FetchContent_Declare(libusb
    URL https://github.com/libusb/libusb/archive/15a7ebb4d426c5ce196684347d2b7cafad862626.tar.gz
    URL_HASH SHA256=4ae78a9c6c540a3ccd7153c77e24947fa2ba50d845714bbbfccf8783832ed704
    DOWNLOAD_EXTRACT_TIMESTAMP FALSE)
FetchContent_GetProperties(libusb)
if(NOT libusb_POPULATED)
    # (only the sources: libusb has no CMake build of its own to add)
    if(POLICY CMP0169)
        cmake_policy(SET CMP0169 OLD)
    endif()
    FetchContent_Populate(libusb)
endif()
set(_lu ${libusb_SOURCE_DIR}/libusb)

# the platform-independent part of libusb (Dolphin's list)
add_library(usb STATIC EXCLUDE_FROM_ALL
    ${_lu}/core.c ${_lu}/descriptor.c ${_lu}/hotplug.c ${_lu}/io.c ${_lu}/strerror.c ${_lu}/sync.c)

if(WIN32)
    # WinUSB and UsbDk backends, Windows threads and events; libusb's own Windows config.h
    target_sources(usb PRIVATE
        ${_lu}/os/threads_windows.c ${_lu}/os/windows_common.c ${_lu}/os/windows_usbdk.c
        ${_lu}/os/windows_winusb.c ${_lu}/os/events_windows.c)
    target_include_directories(usb BEFORE PUBLIC ${_lu} PRIVATE ${libusb_SOURCE_DIR}/msvc)
    # (clang-cl: libusb's warnings aren't ours to fix)
    target_compile_options(usb PRIVATE -Wno-everything)
else()
    if(MACOS)
        # macOS: IOKit
        target_sources(usb PRIVATE ${_lu}/os/darwin_usb.c ${_lu}/os/events_posix.c ${_lu}/os/threads_posix.c)
        target_link_libraries(usb PUBLIC "-framework CoreFoundation" "-framework IOKit" "-framework Security")
    else()
    # Linux: usbfs, with netlink for hotplug (Dolphin uses udev only when it finds it; netlink
    # needs no extra library), POSIX threads and events
    target_sources(usb PRIVATE
        ${_lu}/os/linux_usbfs.c ${_lu}/os/linux_netlink.c
        ${_lu}/os/events_posix.c ${_lu}/os/threads_posix.c)
    endif()
    set(PLATFORM_POSIX TRUE)
    find_package(Threads REQUIRED)
    target_link_libraries(usb PRIVATE Threads::Threads)
    target_compile_options(usb PRIVATE -w)

    # config.h: what this system has (Dolphin's checks)
    include(CheckFunctionExists)
    include(CheckIncludeFiles)
    include(CheckTypeSize)
    include(CheckSymbolExists)
    check_include_files(asm/types.h HAVE_ASM_TYPES_H)
    check_function_exists(clock_gettime HAVE_CLOCK_GETTIME)
    check_symbol_exists(EFD_CLOEXEC "sys/eventfd.h" HAVE_DECL_EFD_CLOEXEC)
    check_symbol_exists(EFD_NONBLOCK "sys/eventfd.h" HAVE_DECL_EFD_NONBLOCK)
    check_symbol_exists(TFD_CLOEXEC "sys/timerfd.h" HAVE_DECL_TFD_CLOEXEC)
    check_symbol_exists(TFD_NONBLOCK "sys/timerfd.h" HAVE_DECL_TFD_NONBLOCK)
    check_include_files(dlfcn.h HAVE_DLFCN_H)
    check_include_files(sys/eventfd.h HAVE_EVENTFD)
    check_include_files(inttypes.h HAVE_INTTYPES_H)
    check_include_files(memory.h HAVE_MEMORY_H)
    set(CMAKE_EXTRA_INCLUDE_FILES poll.h)
    check_type_size("nfds_t" NFDS_T)
    unset(CMAKE_EXTRA_INCLUDE_FILES)
    check_function_exists(pipe2 HAVE_PIPE2)
    check_function_exists(pthread_condattr_setclock HAVE_PTHREAD_CONDATTR_SETCLOCK)
    check_function_exists(pthread_setname_np HAVE_PTHREAD_SETNAME_NP)
    check_function_exists(pthread_threadid_np HAVE_PTHREAD_THREADID_NP)
    check_include_files(stdint.h HAVE_STDINT_H)
    check_include_files(stdlib.h HAVE_STDLIB_H)
    check_include_files(strings.h HAVE_STRINGS_H)
    check_include_files(string.h HAVE_STRING_H)
    check_type_size("struct timespec" STRUCT_TIMESPEC)
    check_function_exists(syslog HAVE_SYSLOG)
    check_include_files(sys/stat.h HAVE_SYS_STAT_H)
    check_include_files(sys/time.h HAVE_SYS_TIME_H)
    check_include_files(sys/types.h HAVE_SYS_TYPES_H)
    check_include_files(sys/timerfd.h HAVE_TIMERFD)
    check_include_files(unistd.h HAVE_UNISTD_H)
    configure_file(${CMAKE_CURRENT_LIST_DIR}/libusb_config.h.in ${libusb_BINARY_DIR}/config.h)
    # (BEFORE: other libraries have a "config.h" too; libusb's must come first)
    target_include_directories(usb BEFORE PUBLIC ${_lu} PRIVATE ${libusb_BINARY_DIR})
endif()
set(RECOMP_LIBUSB_LICENSE ${libusb_SOURCE_DIR}/COPYING)

# The same libusb as a SHARED library of its own (libusb-1.0.dll / libusb-1.0.so, beside the
# program) for the Kinect driver library (cmake/kinect.cmake, batch 13): the LGPL-2.1 code in a
# library a player can replace with their own build. Built only as the Kinect library's
# dependency (EXCLUDE_FROM_ALL).
get_target_property(_usb_sources usb SOURCES)
add_library(usb_shared SHARED EXCLUDE_FROM_ALL ${_usb_sources})
if(WIN32)
    # (libusb's own export list: every libusb_* call)
    target_sources(usb_shared PRIVATE ${_lu}/libusb-1.0.def)
    target_include_directories(usb_shared BEFORE PUBLIC ${_lu} PRIVATE ${libusb_SOURCE_DIR}/msvc)
    target_compile_options(usb_shared PRIVATE -Wno-everything)
    set_target_properties(usb_shared PROPERTIES OUTPUT_NAME libusb-1.0)
else()
    target_link_libraries(usb_shared PRIVATE Threads::Threads)
    target_compile_options(usb_shared PRIVATE -w)
    target_include_directories(usb_shared BEFORE PUBLIC ${_lu} PRIVATE ${libusb_BINARY_DIR})
    set_target_properties(usb_shared PROPERTIES OUTPUT_NAME usb-1.0)
endif()
