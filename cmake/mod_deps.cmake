# SPDX-License-Identifier: GPL-3.0-or-later
# Mod archive support: the libraries behind the mod browser/installer (runtime/mods).
# libarchive (BSD-2-Clause, https://libarchive.org): zip, rar and 7z
# zlib (zlib licence): zip
# liblzma from xz (0BSD): 7z
# All are static libraries built on the first build, each as an ExternalProject (own dependency search), linked through the imported target recomp_archive.
include(ExternalProject)

set(RECOMP_DEPS_PREFIX ${CMAKE_BINARY_DIR}/deps)
set(RECOMP_DEPS_INSTALL ${RECOMP_DEPS_PREFIX}/install)
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(RECOMP_DEPS_RUNTIME MultiThreadedDebug)
    set(RECOMP_DEPS_CONFIG Debug)
else()
    set(RECOMP_DEPS_RUNTIME MultiThreaded)
    set(RECOMP_DEPS_CONFIG Release)
endif()
# the project enables only C++ on Windows, so the libraries get the matching C++ compiler as
# their C compiler
if(WIN32)
    set(RECOMP_DEPS_C_COMPILER ${CMAKE_CXX_COMPILER})
else()
    set(RECOMP_DEPS_C_COMPILER ${CMAKE_C_COMPILER})
endif()
set(RECOMP_DEPS_ARGS
    -DCMAKE_C_COMPILER=${RECOMP_DEPS_C_COMPILER}
    -DCMAKE_BUILD_TYPE=${RECOMP_DEPS_CONFIG}
    -DCMAKE_INSTALL_PREFIX=${RECOMP_DEPS_INSTALL}
    -DCMAKE_PREFIX_PATH=${RECOMP_DEPS_INSTALL}
    -DCMAKE_POLICY_DEFAULT_CMP0091=NEW   # (or the runtime library setting below is ignored)
    -DCMAKE_MSVC_RUNTIME_LIBRARY=${RECOMP_DEPS_RUNTIME}
    -DBUILD_SHARED_LIBS=OFF)
# Android: the same NDK toolchain and target for each of them
if(ANDROID)
    list(APPEND RECOMP_DEPS_ARGS -DCMAKE_TOOLCHAIN_FILE=${CMAKE_TOOLCHAIN_FILE} -DANDROID_ABI=${ANDROID_ABI}
                              -DANDROID_PLATFORM=${ANDROID_PLATFORM} -DANDROID_STL=${ANDROID_STL})
endif()
if(MACOS)   # the same SDK and oldest macOS, and Apple's framework folders left alone
    list(APPEND RECOMP_DEPS_ARGS -DCMAKE_OSX_SYSROOT=${CMAKE_OSX_SYSROOT} -DCMAKE_OSX_DEPLOYMENT_TARGET=${CMAKE_OSX_DEPLOYMENT_TARGET}
                              -DCMAKE_FIND_FRAMEWORK=LAST)
endif()
# on Linux they are static lib*.a files in lib/ (never lib64/), built position-independent so
# they link into the PIE program
if(WIN32)
    # zlib names its static library zs.lib, or zsd.lib in a debug build: both are listed
    set(RECOMP_ZLIB_LIB_NAMES ${RECOMP_DEPS_INSTALL}/lib/zs.lib ${RECOMP_DEPS_INSTALL}/lib/zsd.lib)
    set(RECOMP_LZMA_LIB ${RECOMP_DEPS_INSTALL}/lib/lzma.lib)
    set(RECOMP_ARCHIVE_LIB ${RECOMP_DEPS_INSTALL}/lib/archive.lib)
else()
    list(APPEND RECOMP_DEPS_ARGS -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_POSITION_INDEPENDENT_CODE=ON)
    set(RECOMP_ZLIB_LIB_NAMES ${RECOMP_DEPS_INSTALL}/lib/libz.a)
    set(RECOMP_LZMA_LIB ${RECOMP_DEPS_INSTALL}/lib/liblzma.a)
    set(RECOMP_ARCHIVE_LIB ${RECOMP_DEPS_INSTALL}/lib/libarchive.a)
endif()

ExternalProject_Add(recomp_zlib
    URL https://github.com/madler/zlib/releases/download/v1.3.2/zlib-1.3.2.tar.gz
    URL_HASH SHA256=bb329a0a2cd0274d05519d61c667c062e06990d72e125ee2dfa8de64f0119d16
    DOWNLOAD_EXTRACT_TIMESTAMP FALSE
    PREFIX ${RECOMP_DEPS_PREFIX}/zlib
    CMAKE_ARGS ${RECOMP_DEPS_ARGS} -DZLIB_BUILD_SHARED=OFF -DZLIB_BUILD_TESTING=OFF
    BUILD_BYPRODUCTS ${RECOMP_ZLIB_LIB_NAMES})

ExternalProject_Add(recomp_lzma
    URL https://github.com/tukaani-project/xz/releases/download/v5.8.4/xz-5.8.4.tar.gz
    URL_HASH SHA256=0014c7886930454fe8bd4228665b51af55eeae560ea135c9c4cd33f55b2591d9
    DOWNLOAD_EXTRACT_TIMESTAMP FALSE
    PREFIX ${RECOMP_DEPS_PREFIX}/xz
    # liblzma alone: no translations, documentation, tools or scripts
    CMAKE_ARGS ${RECOMP_DEPS_ARGS} -DXZ_NLS=OFF -DXZ_DOC=OFF -DXZ_TOOL_XZ=OFF -DXZ_TOOL_XZDEC=OFF
               -DXZ_TOOL_LZMADEC=OFF -DXZ_TOOL_LZMAINFO=OFF -DXZ_TOOL_SCRIPTS=OFF -DXZ_TOOL_SYMLINKS=OFF
    BUILD_BYPRODUCTS ${RECOMP_LZMA_LIB})

if(NOT WIN32)
    set(RECOMP_ZLIB_LIB ${RECOMP_ZLIB_LIB_NAMES})
elseif(RECOMP_DEPS_CONFIG STREQUAL "Debug")
    set(RECOMP_ZLIB_LIB ${RECOMP_DEPS_INSTALL}/lib/zsd.lib)
else()
    set(RECOMP_ZLIB_LIB ${RECOMP_DEPS_INSTALL}/lib/zs.lib)
endif()
ExternalProject_Add(recomp_libarchive
    URL https://github.com/libarchive/libarchive/releases/download/v3.8.9/libarchive-3.8.9.tar.gz
    URL_HASH SHA256=f5a6539059cf5e597dbeda37bfa4874b1e8dea063c8d93bf85a2b44af90a5bd4
    DOWNLOAD_EXTRACT_TIMESTAMP FALSE
    PREFIX ${RECOMP_DEPS_PREFIX}/libarchive
    DEPENDS recomp_zlib recomp_lzma
    CMAKE_ARGS ${RECOMP_DEPS_ARGS}
               -DCMAKE_C_FLAGS=-DLZMA_API_STATIC   # (liblzma is linked statically)
               -DZLIB_INCLUDE_DIR=${RECOMP_DEPS_INSTALL}/include -DZLIB_LIBRARY=${RECOMP_ZLIB_LIB}
               -DLIBLZMA_INCLUDE_DIR=${RECOMP_DEPS_INSTALL}/include -DLIBLZMA_LIBRARY=${RECOMP_LZMA_LIB}
               -DENABLE_ZLIB=ON -DENABLE_LZMA=ON
               # nothing else: zip, rar and 7z need no more
               -DENABLE_BZip2=OFF -DENABLE_ZSTD=OFF -DENABLE_LZ4=OFF -DENABLE_LIBB2=OFF -DENABLE_OPENSSL=OFF
               -DENABLE_MBEDTLS=OFF -DENABLE_NETTLE=OFF -DENABLE_CNG=OFF -DENABLE_LIBXML2=OFF
               -DENABLE_EXPAT=OFF -DENABLE_WIN32_XMLLITE=OFF -DENABLE_PCREPOSIX=OFF -DENABLE_PCRE2POSIX=OFF
               -DENABLE_LIBGCC=OFF -DENABLE_ICONV=OFF -DENABLE_ACL=OFF -DENABLE_XATTR=OFF -DENABLE_TAR=OFF
               -DENABLE_CPIO=OFF -DENABLE_CAT=OFF -DENABLE_UNZIP=OFF -DENABLE_TEST=OFF -DPOSIX_REGEX_LIB=NONE
    BUILD_BYPRODUCTS ${RECOMP_ARCHIVE_LIB})

file(MAKE_DIRECTORY ${RECOMP_DEPS_INSTALL}/include)
add_library(recomp_archive INTERFACE)
add_dependencies(recomp_archive recomp_libarchive)
target_include_directories(recomp_archive INTERFACE ${RECOMP_DEPS_INSTALL}/include)
target_compile_definitions(recomp_archive INTERFACE LIBARCHIVE_STATIC)
target_link_libraries(recomp_archive INTERFACE ${RECOMP_ARCHIVE_LIB} ${RECOMP_LZMA_LIB} ${RECOMP_ZLIB_LIB})

# xdelta3 reads xdelta/VCDIFF patches a mod brings (runtime/mods/patch_apply.cpp). Its GPL
# line (https://github.com/jmacd/xdelta-gpl, GPL-2.0-or-later), not the newer Apache-2.0 one
# (jmacd/xdelta): chosen while RecompArch was GPL-2.0-or-later, which Apache-2.0 code didn't
# fit; under GPL-3.0-or-later either line would do, and this one works. 3.1.0 is the last GPL
# release (what Debian and openSUSE ship) and the first with XD3_USE_LARGESIZET. Only its one-file library
# is built (xdelta3.c with XD3_MAIN=0), with all three secondary compressors xdelta3 can
# write: DJW, FGK and LZMA (the liblzma built above). A 64-bit window size type, so its
# usize_t is 64 bits everywhere.
enable_language(C)
include(CheckTypeSize)
check_type_size("unsigned long" RECOMP_SIZEOF_ULONG LANGUAGE C)
FetchContent_Declare(xdelta
    URL https://github.com/jmacd/xdelta-gpl/archive/refs/tags/v3.1.0.tar.gz
    URL_HASH SHA256=40188ac0ae07d682b102c665a9c4d37cea414393eeeaf9a1d36209e87722d032
    DOWNLOAD_EXTRACT_TIMESTAMP FALSE
    SOURCE_SUBDIR no_cmake)   # sources only (no CMakeLists there): its own builds tools we don't need
FetchContent_MakeAvailable(xdelta)
add_library(recomp_xdelta STATIC ${CMAKE_SOURCE_DIR}/runtime/mods/xdelta3_lib.c)   # (xdelta3.c, with a memory limit)
add_dependencies(recomp_xdelta recomp_lzma)
target_include_directories(recomp_xdelta PRIVATE ${xdelta_SOURCE_DIR}/xdelta3 ${RECOMP_DEPS_INSTALL}/include)
target_compile_definitions(recomp_xdelta PRIVATE
    XD3_MAIN=0 XD3_DEBUG=0 REGRESSION_TEST=0 SECONDARY_DJW=1 SECONDARY_FGK=1 SECONDARY_LZMA=1 LZMA_API_STATIC
    XD3_USE_LARGESIZET=1 SIZEOF_SIZE_T=8 SIZEOF_UNSIGNED_INT=4 SIZEOF_UNSIGNED_LONG=${RECOMP_SIZEOF_ULONG}
    SIZEOF_UNSIGNED_LONG_LONG=8)
if(WIN32)
    target_compile_definitions(recomp_xdelta PRIVATE XD3_WIN32=1 XD3_POSIX=0 XD3_STDIO=0 EXTERNAL_COMPRESSION=0
                                                  SHELL_TESTS=0 _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS)
else()
    set_target_properties(recomp_xdelta PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_link_libraries(recomp_xdelta PUBLIC m)
endif()
if(MSVC AND NOT CMAKE_C_COMPILER_ID STREQUAL "Clang")
    # 3.1.0's xdelta3.h marks its printf functions with GCC's __attribute__, which MSVC's cl
    # doesn't know (clang-cl does); it lets the macro be set first, so a header included
    # before everything sets it to nothing (CMake drops a function-style -D on Windows)
    file(WRITE ${CMAKE_BINARY_DIR}/xdelta_msvc.h "#define PRINTF_ATTRIBUTE(x, y)\n")
    target_compile_options(recomp_xdelta PRIVATE /FI${CMAKE_BINARY_DIR}/xdelta_msvc.h)
endif()
set_target_properties(recomp_xdelta PROPERTIES C_STANDARD 99)
target_link_libraries(recomp_xdelta PUBLIC ${RECOMP_LZMA_LIB})

# The mod browser parses GameBanana's API replies with nlohmann/json (MIT,
# https://github.com/nlohmann/json), which is one header file.
include(FetchContent)
FetchContent_Declare(nlohmann_json
    URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.hpp
    URL_HASH SHA256=aaf127c04cb31c406e5b04a63f1ae89369fccde6d8fa7cdda1ed4f32dfc5de63
    DOWNLOAD_NO_EXTRACT TRUE)
FetchContent_MakeAvailable(nlohmann_json)
# copied into include/nlohmann/ so the code includes <nlohmann/json.hpp>
file(COPY ${nlohmann_json_SOURCE_DIR}/json.hpp DESTINATION ${nlohmann_json_SOURCE_DIR}/include/nlohmann)
add_library(recomp_json INTERFACE)
target_include_directories(recomp_json INTERFACE ${nlohmann_json_SOURCE_DIR}/include)
