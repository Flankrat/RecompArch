# SPDX-License-Identifier: GPL-3.0-or-later
# ---------------------------------------------------------------- disc images (runtime/disc)
# recomp_disc: the reader for CUE/BIN, GDI, CHD, ISO, CSO and ZSO that the CD, GD-ROM and DVD consoles share.
#   A console's library links it: target_link_libraries(recomparch_saturn PRIVATE recomp_disc)
#
# CHD through libchdr (https://github.com/rtissera/libchdr, BSD-3-Clause), downloaded at configure time. Inside
# it: the LZMA SDK's decoder (public domain), miniz (MIT), zstd's decoder (BSD-3-Clause option) and dr_flac
# (public domain or MIT-0). A commit newer than v0.3.0 (125 commits after it): that release still crashes on some
# damaged files (its pull request 198). Built by runtime/disc/libchdr.c, not by its own CMakeLists.
# Licence texts: CMakeLists.txt copies runtime/disc/libchdr_LICENSES.txt to out/licenses/libchdr-LICENSES.txt. Any other
# package that links recomp_disc (the Android app especially) must carry that file too.
include(FetchContent)
FetchContent_Declare(libchdr
    URL https://github.com/rtissera/libchdr/archive/72db197125ab29f1ef3bec4066884ec0e10851c8.tar.gz
    URL_HASH SHA256=e4978b4701cba7e429789c8db51af32c8b0032f85f51c140def49556eafd867d
    DOWNLOAD_EXTRACT_TIMESTAMP FALSE
    SOURCE_SUBDIR no_cmake)   # sources only
FetchContent_MakeAvailable(libchdr)

# recomp_disc_checked: the same with the address and undefined-behaviour checkers, for the test and recomparch_fuzz on Linux
set(RECOMP_DISC_LIBS recomp_disc)
if(RECOMP_HAVE_SANITIZERS)
    list(APPEND RECOMP_DISC_LIBS recomp_disc_checked)
endif()
foreach(t ${RECOMP_DISC_LIBS})
    add_library(${t} STATIC runtime/disc/disc_image.cpp runtime/disc/disc_file.cpp runtime/disc/disc_sheets.cpp
                            runtime/disc/disc_packed.cpp runtime/disc/libchdr.c)
    target_include_directories(${t} PUBLIC runtime PRIVATE runtime/disc ${libchdr_SOURCE_DIR} ${libchdr_SOURCE_DIR}/include)
    set_target_properties(${t} PROPERTIES C_STANDARD 11 POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden)
    if(MSVC_FRONTEND)
        target_compile_options(${t} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/EHsc> $<$<COMPILE_LANGUAGE:CXX>:/std:c++latest> /utf-8)
        target_compile_definitions(${t} PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
endforeach()
# (libchdr's warnings are not ours to fix)
set_source_files_properties(runtime/disc/libchdr.c PROPERTIES COMPILE_OPTIONS "$<IF:$<BOOL:${MSVC_FRONTEND}>,/W0,-w>")
if(RECOMP_HAVE_SANITIZERS)
    target_compile_options(recomp_disc_checked PRIVATE -fsanitize=address,undefined -fno-sanitize-recover=undefined)
    set(RECOMP_DISC_TESTED recomp_disc_checked)
else()
    set(RECOMP_DISC_TESTED recomp_disc)
endif()

# recomparch_disc_test: every kind of image, whole and damaged, on discs made on the spot (tools/disc_test)
if(NOT ANDROID)
    if(TARGET recomparch_fuzz)
        target_link_libraries(recomparch_fuzz PRIVATE ${RECOMP_DISC_TESTED})
    endif()
    add_executable(recomparch_disc_test tools/disc_test/main.cpp)
    target_link_libraries(recomparch_disc_test PRIVATE ${RECOMP_DISC_TESTED})
    if(MSVC_FRONTEND)
        target_compile_options(recomparch_disc_test PRIVATE /EHsc /utf-8 /std:c++latest)
        target_compile_definitions(recomparch_disc_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    else()
        target_link_options(recomparch_disc_test PRIVATE -static-libstdc++ -static-libgcc)
        target_link_libraries(recomparch_disc_test PRIVATE pthread)
        if(RECOMP_HAVE_SANITIZERS)
            target_compile_options(recomparch_disc_test PRIVATE -fsanitize=address,undefined -fno-sanitize-recover=undefined)
            target_link_options(recomparch_disc_test PRIVATE -fsanitize=address,undefined)
        endif()
    endif()
    set_target_properties(recomparch_disc_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                          RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR} RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
endif()
