# SPDX-License-Identifier: GPL-3.0-or-later
# ---------------------------------------------------------------- ares (Nintendo 64 part)
# https://github.com/ares-emulator/ares (ISC licence, Copyright (c) ares team, Near et al): the Nintendo 64's hardware
# (runtime/n64/n64_console.cpp), and the reference for how it behaves, as Dolphin is for GameCube/Wii. With it comes parallel-RDP
# (MIT, Themaister), which draws what the console's drawing chip is told to, on the graphics card through Vulkan.
#
# Only the files named in ares-n64-files.txt are fetched, each checked against its SHA-256. Not the whole archive, on purpose:
# ares's archive holds copies of the console's own start-up programs and of the programs in the cartridges' lock-out chips. They
# aren't used, fetched or shipped, and neither is ares's imitation of that chip (ares/n64/cic); runtime/n64/ares_stub stands in
# its place. A list that names one of them stops the build.
#
# Gives the static library recomp_ares_n64: ares's files, unchanged. -DRECOMP_ARES_DIR=<folder> takes them from a copy instead.
set(ARES_COMMIT 99a40a48677075c4b6b120ef69c656fe48fbed98)
if(NOT FETCHCONTENT_BASE_DIR)
    set(FETCHCONTENT_BASE_DIR ${CMAKE_BINARY_DIR}/_deps)
endif()
set(RECOMP_ARES_DIR "" CACHE PATH "ares's sources (commit ${ARES_COMMIT}) instead of downloading them")
set(ARES_DIR ${FETCHCONTENT_BASE_DIR}/ares-n64-${ARES_COMMIT})
set(ARES_NEVER "^mia/|^desktop-ui/|System/|/cic/|[.]rom$|[.]bin$")
file(STRINGS ${CMAKE_CURRENT_LIST_DIR}/ares-n64-files.txt ARES_FILES REGEX "^[0-9a-f]")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_LIST_DIR}/ares-n64-files.txt)

# All the files that aren't there yet come in one go (fetch_together.cmake); what is missing or wrong after that, one by one below.
include(${CMAKE_CURRENT_LIST_DIR}/fetch_together.cmake)
set(ares_missing "")
foreach(line ${ARES_FILES})
    string(REGEX MATCH "^[0-9a-f]+  (.+)$" _ "${line}")
    if(CMAKE_MATCH_1 MATCHES "${ARES_NEVER}")
        message(FATAL_ERROR "${CMAKE_MATCH_1} may hold data out of the console: it mustn't be downloaded")
    endif()
    if(NOT EXISTS ${ARES_DIR}/${CMAKE_MATCH_1})
        list(APPEND ares_missing ${CMAKE_MATCH_1})
    endif()
endforeach()
list(LENGTH ares_missing count)
if(count GREATER 3 AND NOT RECOMP_ARES_DIR)
    recomp_fetch_together(https://github.com/ares-emulator/ares.git ${ARES_COMMIT} ${ARES_DIR} ${ares_missing})
endif()
foreach(line ${ARES_FILES})
    string(REGEX MATCH "^([0-9a-f]+)  (.+)$" _ "${line}")
    set(hash ${CMAKE_MATCH_1})
    set(name ${CMAKE_MATCH_2})
    set(have "")
    if(EXISTS ${ARES_DIR}/${name})
        file(SHA256 ${ARES_DIR}/${name} have)
    endif()
    if(NOT have STREQUAL hash)
        set(status "from RECOMP_ARES_DIR")
        if(RECOMP_ARES_DIR)
            get_filename_component(folder ${ARES_DIR}/${name} DIRECTORY)
            file(COPY ${RECOMP_ARES_DIR}/${name} DESTINATION ${folder})
        else()
            foreach(try RANGE 1 3)
                file(DOWNLOAD https://raw.githubusercontent.com/ares-emulator/ares/${ARES_COMMIT}/${name}
                     ${ARES_DIR}/${name} INACTIVITY_TIMEOUT 20 STATUS status)
                list(GET status 0 failed)
                if(NOT failed)
                    break()
                endif()
            endforeach()
        endif()
        file(SHA256 ${ARES_DIR}/${name} have)
        if(NOT have STREQUAL hash)
            file(REMOVE ${ARES_DIR}/${name})
            message(FATAL_ERROR "ares's ${name} couldn't be fetched, or isn't the expected one (${status})")
        endif()
    endif()
endforeach()

# (ares fills its own name and address in here)
set(ARES_NAME ares)
set(ARES_VERSION 99a40a4)
set(ARES_WEBSITE ares-emu.net)
set(ARES_LEGAL_COPYRIGHT_SHORT "ares team, Near et al")
configure_file(${ARES_DIR}/ares/ares/ares.cpp.in ${CMAKE_BINARY_DIR}/ares-n64/ares.cpp @ONLY)

set(ARES_STUB ${CMAKE_CURRENT_LIST_DIR}/../runtime/n64/ares_stub)
set(ARES_RDP ${ARES_DIR}/ares/n64/vulkan/parallel-rdp)
set(ARES_UNITS "")
foreach(unit memory system cartridge controller dd mi vi ai pi pif ri si rdram cpu rsp rdp aleck64 vulkan)
    list(APPEND ARES_UNITS ${ARES_DIR}/ares/n64/${unit}/${unit}.cpp)
endforeach()
file(GLOB ARES_RDP_UNITS ${ARES_RDP}/parallel-rdp/*.cpp ${ARES_RDP}/vulkan/*.cpp ${ARES_RDP}/vulkan/texture/*.cpp ${ARES_RDP}/util/*.cpp
     ${ARES_RDP}/volk/volk.c)
add_library(recomp_ares_n64 STATIC EXCLUDE_FROM_ALL ${ARES_UNITS} ${ARES_RDP_UNITS} ${CMAKE_BINARY_DIR}/ares-n64/ares.cpp
    ${ARES_DIR}/ares/ares/memory/fixed-allocator.cpp ${ARES_DIR}/ares/component/arcade/dip-switches.cpp
    ${ARES_DIR}/nall/nall/nall.cpp ${ARES_DIR}/thirdparty/sljit/sljit_src/sljitLir.c
    ${ARES_STUB}/n64/cic/cic.cpp ${ARES_STUB}/sljit_memory.cpp)

# For ares's own files and for the one file of ours that knows them (runtime/n64/n64_console.cpp, n64_processor.cpp)
function(recomp_ares_options target)
    target_include_directories(${target} PRIVATE ${ARES_STUB})
    target_include_directories(${target} SYSTEM PRIVATE ${ARES_DIR} ${ARES_DIR}/ares ${ARES_DIR}/nall ${ARES_DIR}/thirdparty)
    target_compile_definitions(${target} PRIVATE PROFILE_PERFORMANCE VULKAN SLJIT_HAVE_CONFIG_PRE=1 SLJIT_HAVE_CONFIG_POST=1)
    # (ares relies on wrapping whole numbers and on reading memory through other types)
    if(MSVC)
        target_compile_options(${target} PRIVATE /clang:-fwrapv /clang:-fno-strict-aliasing $<$<COMPILE_LANGUAGE:CXX>:/clang:-fno-char8_t> $<$<COMPILE_LANGUAGE:CXX>:/EHsc>)
    else()
        target_compile_options(${target} PRIVATE -fwrapv -fno-strict-aliasing $<$<COMPILE_LANGUAGE:CXX>:-fno-char8_t>)
    endif()
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|amd64")
        target_compile_options(${target} PRIVATE -msse4.1)
    endif()
    set_target_properties(${target} PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON POSITION_INDEPENDENT_CODE ON
        C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
endfunction()
recomp_ares_options(recomp_ares_n64)
target_include_directories(recomp_ares_n64 SYSTEM PRIVATE ${ARES_RDP}/parallel-rdp ${ARES_RDP}/volk ${ARES_RDP}/vulkan
    ${ARES_RDP}/vulkan-headers/include ${ARES_RDP}/util)
target_compile_options(recomp_ares_n64 PRIVATE -w)
if(WIN32)
    target_compile_definitions(recomp_ares_n64 PRIVATE VK_USE_PLATFORM_WIN32_KHR)
    target_link_libraries(recomp_ares_n64 PUBLIC ws2_32 shell32 ole32 shlwapi uuid winmm)
else()
    find_package(Threads REQUIRED)
    target_link_libraries(recomp_ares_n64 PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
endif()
