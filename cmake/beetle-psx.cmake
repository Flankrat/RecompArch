# SPDX-License-Identifier: GPL-3.0-or-later
# ---------------------------------------------------------------- the PlayStation
# Beetle PSX (Mednafen's PlayStation module, kept up by libretro; GPL-2.0-or-later) with our own code
# around it (runtime/ps1). Its files aren't in this repository: tools/ps1/fetch_core.py fetches the
# listed ones of one commit into the toolchain cache and applies the patches of runtime/ps1/core.
# Needs Python and git; the network only the first time.
#   recomp_ps1_core   the console, without window, sound device or files (runtime/ps1/ps1_play.h)
#   recomp_ps1        the hub's family on top of it (runtime/ps1/ps1_family.h)
include_guard(GLOBAL)
include(${CMAKE_CURRENT_LIST_DIR}/retro.cmake)
find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
find_package(Threads REQUIRED)

set(PS1_REPO ${CMAKE_CURRENT_LIST_DIR}/..)
set(PS1_DIR ${PS1_REPO}/runtime/ps1)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${PS1_REPO}/tools/ps1/fetch_core.py
             ${PS1_DIR}/core/files.txt ${PS1_DIR}/core/sources.txt)
execute_process(COMMAND ${Python3_EXECUTABLE} ${PS1_REPO}/tools/ps1/fetch_core.py
                OUTPUT_VARIABLE PS1_CORE OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE failed)
if(failed)
    message(FATAL_ERROR "The PlayStation core couldn't be fetched (tools/ps1/fetch_core.py; it needs git and, the first time, the network)")
endif()
file(TO_CMAKE_PATH "${PS1_CORE}" PS1_CORE)
set(RECOMP_BEETLE_PSX_LICENSE ${PS1_CORE}/COPYING)

file(STRINGS ${PS1_DIR}/core/sources.txt names REGEX "^[^#]")
set(PS1_SOURCES "")
foreach(name ${names})
    list(APPEND PS1_SOURCES ${PS1_CORE}/${name})
endforeach()
set(PS1_OWN ps1_machine.c ps1_settings.c ps1_system.c ps1_cards.c ps1_disc.c ps1_reader.c ps1_play.c)   # (as build_core.py's OWN)
list(TRANSFORM PS1_OWN PREPEND ${PS1_DIR}/)

add_library(recomp_ps1_core STATIC EXCLUDE_FROM_ALL ${PS1_SOURCES} ${PS1_OWN})
target_include_directories(recomp_ps1_core PRIVATE ${PS1_CORE} ${PS1_CORE}/mednafen ${PS1_CORE}/mednafen/include
    ${PS1_CORE}/libretro-common/include ${PS1_DIR} ${PS1_REPO}/runtime/mips)
# (what tools/ps1/build_core.py says too, for the tests)
target_compile_definitions(recomp_ps1_core PRIVATE RECOMPARCH_PS1 WANT_32BPP NEED_CD WANT_THREADING HAVE_THREADS
    __LIBRETRO__ NDEBUG _GNU_SOURCE MEDNAFEN_VERSION_NUMERIC=9386)
# Its own warnings are its authors' business; what newer compilers refuse anyway stays an error
target_compile_options(recomp_ps1_core PRIVATE -w -Werror=incompatible-pointer-types -Werror=int-conversion
    -Werror=implicit-function-declaration)
if(MSVC)
    target_compile_options(recomp_ps1_core PRIVATE /clang:-std=gnu17 /clang:-fno-strict-aliasing
                           "SHELL:/clang:-idirafter /clang:${PS1_DIR}/windows")
    target_compile_definitions(recomp_ps1_core PRIVATE _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS)
    # (instructions these two only use after asking the processor; elsewhere they carry their own marks)
    foreach(source ${PS1_SOURCES})
        if(source MATCHES "/encoding_crc32\\.c$")
            set_source_files_properties(${source} PROPERTIES COMPILE_OPTIONS "/clang:-mpclmul")
        elseif(source MATCHES "/rthreads\\.c$")
            set_source_files_properties(${source} PROPERTIES COMPILE_OPTIONS "/clang:-mwaitpkg;/clang:-mmwaitx")
        endif()
    endforeach()
else()
    target_compile_options(recomp_ps1_core PRIVATE -std=gnu17 -fno-strict-aliasing "SHELL:-idirafter ${PS1_DIR}/windows")
    target_link_libraries(recomp_ps1_core PUBLIC m ${CMAKE_DL_LIBS})
endif()
target_link_libraries(recomp_ps1_core PUBLIC Threads::Threads)

# A library of its own, so the core's names and defines stay out of the rest
add_library(recomp_ps1 STATIC EXCLUDE_FROM_ALL ${PS1_DIR}/ps1_family.cpp)
target_link_libraries(recomp_ps1 PRIVATE recomp_ps1_core PUBLIC recomp_retro)
recomp_retro_options(recomp_ps1)
