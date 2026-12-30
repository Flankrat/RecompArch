# SPDX-License-Identifier: GPL-3.0-or-later
# ---------------------------------------------------------------- Monocypher
# https://monocypher.org (BSD-2-Clause or CC0-1.0, the user's choice), downloaded at configure
# time: Ed25519 for signed updates (runtime/update/), and the encryption of the release key's
# file (tools/update_sign). Two C files without dependencies.
include(FetchContent)
FetchContent_Declare(monocypher
    URL https://monocypher.org/download/monocypher-4.0.3.tar.gz
    URL_HASH SHA256=8cc9bc341a66249016db9bd70e9142d8d0aef9945973744b1ac05dbc55d8ee66
    DOWNLOAD_EXTRACT_TIMESTAMP FALSE
    SOURCE_SUBDIR no_cmake)   # sources only: it has a makefile, no CMakeLists
FetchContent_MakeAvailable(monocypher)
add_library(recomp_monocypher STATIC ${monocypher_SOURCE_DIR}/src/monocypher.c
                                     ${monocypher_SOURCE_DIR}/src/optional/monocypher-ed25519.c)
target_include_directories(recomp_monocypher PUBLIC ${monocypher_SOURCE_DIR}/src ${monocypher_SOURCE_DIR}/src/optional)
set_target_properties(recomp_monocypher PROPERTIES C_STANDARD 99 POSITION_INDEPENDENT_CODE ON)
set(RECOMP_MONOCYPHER_LICENSE ${monocypher_SOURCE_DIR}/LICENCE.md)

# A developer's build with throwaway update keys, to try updates without the release key: a file
# like runtime/update/update_keys.inc. Never for a release (tools/package_all.ps1 doesn't pass it).
set(RECOMP_UPDATE_KEYS_FILE "" CACHE FILEPATH "test builds only: public update keys instead of runtime/update/update_keys.inc")
if(RECOMP_UPDATE_KEYS_FILE)
    message(WARNING "This build trusts the update keys in ${RECOMP_UPDATE_KEYS_FILE}: never publish it")
    set_source_files_properties(${CMAKE_SOURCE_DIR}/runtime/update/update_keys.cpp PROPERTIES
        COMPILE_DEFINITIONS "RECOMP_UPDATE_KEYS_FILE=\"${RECOMP_UPDATE_KEYS_FILE}\"" OBJECT_DEPENDS ${RECOMP_UPDATE_KEYS_FILE})
endif()

# recomparch_update_test: signed updates and the hub's updater behind them, against a made-up
# internet (tools/update_test); recomparch_update_sign: the owner's program that makes the keys and
# signs a release (tools/update_sign). Neither is part of a package.
if(WIN32 OR LINUX OR MACOS)
    foreach(t recomparch_update_test recomparch_update_sign)
        if(t STREQUAL "recomparch_update_test")
            add_executable(${t} tools/update_test/main.cpp tools/update_test/cuts.cpp runtime/ui/updater.cpp runtime/update/check.cpp runtime/update/apply.cpp)
            add_dependencies(${t} RecompArch-Updater)   # (it runs it)
        else()
            add_executable(${t} tools/update_sign/main.cpp runtime/update/update_keys.cpp)
        endif()
        target_sources(${t} PRIVATE tools/update_sign/signing.cpp runtime/update/manifest.cpp)
        target_include_directories(${t} PRIVATE runtime)
        target_link_libraries(${t} PRIVATE recomp_monocypher recomp_json recomp_archive)
        if(WIN32)
            target_link_libraries(${t} PRIVATE bcrypt)
            target_compile_definitions(${t} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
        else()
            target_link_options(${t} PRIVATE ${RECOMP_STATIC_CXX})
            target_compile_options(${t} PRIVATE -include ${CMAKE_SOURCE_DIR}/runtime/platform/compat.h)
            target_link_libraries(${t} PRIVATE pthread)
        endif()
        if(MSVC_FRONTEND)
            target_compile_options(${t} PRIVATE /EHsc /utf-8 /std:c++latest)
        endif()
        set_target_properties(${t} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                   RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                   RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
    endforeach()
endif()
