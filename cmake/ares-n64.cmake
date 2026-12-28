# SPDX-License-Identifier: GPL-3.0-or-later
# ---------------------------------------------------------------- ares (Nintendo 64 part)
# https://github.com/ares-emulator/ares (ISC licence, Copyright (c) ares team, Near et al): the Nintendo 64's hardware
# (runtime/n64/n64_console.cpp), and the reference for how it behaves, as Dolphin is for GameCube/Wii.
#
# Only the files named in ares-n64-files.txt are downloaded, one by one, each checked against its SHA-256. Not the whole
# archive, on purpose: ares's archive holds copies of the console's own start-up programs and of the programs in the
# cartridges' lock-out chips. They aren't used, downloaded or shipped, and neither is ares's imitation of that chip
# (ares/n64/cic); runtime/n64/ares_stub stands in its place.
#
# Gives the static library recomp_ares_n64: ares's files, unchanged, and runtime/n64.
set(ARES_COMMIT 99a40a48677075c4b6b120ef69c656fe48fbed98)
if(NOT FETCHCONTENT_BASE_DIR)
    set(FETCHCONTENT_BASE_DIR ${CMAKE_BINARY_DIR}/_deps)
endif()
set(ARES_DIR ${FETCHCONTENT_BASE_DIR}/ares-n64-${ARES_COMMIT})
file(STRINGS ${CMAKE_CURRENT_LIST_DIR}/ares-n64-files.txt ARES_FILES REGEX "^[0-9a-f]")
foreach(line ${ARES_FILES})
    string(REGEX MATCH "^([0-9a-f]+)  (.+)$" _ "${line}")
    set(hash ${CMAKE_MATCH_1})
    set(name ${CMAKE_MATCH_2})
    set(have "")
    if(EXISTS ${ARES_DIR}/${name})
        file(SHA256 ${ARES_DIR}/${name} have)
    endif()
    if(NOT have STREQUAL hash)
        file(DOWNLOAD https://raw.githubusercontent.com/ares-emulator/ares/${ARES_COMMIT}/${name}
             ${ARES_DIR}/${name} EXPECTED_HASH SHA256=${hash} TLS_VERIFY ON)
    endif()
endforeach()
set(RECOMP_ARES_LICENSE ${ARES_DIR}/LICENSE)

# (ares fills its own name and address in here)
set(ARES_NAME ares)
set(ARES_VERSION 99a40a4)
set(ARES_WEBSITE ares-emu.net)
set(ARES_LEGAL_COPYRIGHT_SHORT "ares team, Near et al")
configure_file(${ARES_DIR}/ares/ares/ares.cpp.in ${CMAKE_BINARY_DIR}/ares-n64/ares.cpp @ONLY)

set(N64_DIR ${CMAKE_CURRENT_LIST_DIR}/../runtime/n64)
set(ARES_UNITS "")
foreach(unit memory system cartridge controller dd mi vi ai pi pif ri si rdram cpu rsp rdp aleck64)
    list(APPEND ARES_UNITS ${ARES_DIR}/ares/n64/${unit}/${unit}.cpp)
endforeach()
add_library(recomp_ares_n64 STATIC EXCLUDE_FROM_ALL ${ARES_UNITS} ${CMAKE_BINARY_DIR}/ares-n64/ares.cpp
    ${ARES_DIR}/ares/ares/memory/fixed-allocator.cpp ${ARES_DIR}/ares/component/arcade/dip-switches.cpp
    ${ARES_DIR}/nall/nall/nall.cpp ${ARES_DIR}/thirdparty/sljit/sljit_src/sljitLir.c
    ${N64_DIR}/ares_stub/n64/cic/cic.cpp ${N64_DIR}/ares_stub/sljit_memory.cpp ${N64_DIR}/n64_renderer_none.cpp
    ${N64_DIR}/n64_console.cpp)
target_include_directories(recomp_ares_n64 PUBLIC ${N64_DIR})
target_include_directories(recomp_ares_n64 PRIVATE ${N64_DIR}/ares_stub)
target_include_directories(recomp_ares_n64 SYSTEM PRIVATE ${ARES_DIR} ${ARES_DIR}/ares ${ARES_DIR}/nall ${ARES_DIR}/thirdparty)
target_compile_definitions(recomp_ares_n64 PRIVATE PROFILE_PERFORMANCE VULKAN SLJIT_HAVE_CONFIG_PRE=1 SLJIT_HAVE_CONFIG_POST=1)
target_compile_features(recomp_ares_n64 PRIVATE cxx_std_20)
target_compile_options(recomp_ares_n64 PRIVATE -w)
# (ares relies on wrapping whole numbers and on reading memory through other types)
if(MSVC)
    target_compile_options(recomp_ares_n64 PRIVATE /clang:-fwrapv /clang:-fno-strict-aliasing /clang:-fno-char8_t)
else()
    target_compile_options(recomp_ares_n64 PRIVATE -fwrapv -fno-strict-aliasing $<$<COMPILE_LANGUAGE:CXX>:-fno-char8_t>)
endif()
if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|amd64")
    target_compile_options(recomp_ares_n64 PRIVATE -msse4.1)
endif()
if(WIN32)
    target_link_libraries(recomp_ares_n64 PUBLIC ws2_32 shell32 ole32 shlwapi uuid winmm)
else()
    find_package(Threads REQUIRED)
    target_link_libraries(recomp_ares_n64 PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
endif()
