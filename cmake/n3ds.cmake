# SPDX-License-Identifier: GPL-3.0-or-later
# The Nintendo 3DS family's library (runtime/n3ds/n3ds_family.cpp), which the program loads (cmake/library_consoles.cmake).
# The console's system, graphics and sound in it are our changed copy of Azahar (no keys, no files of the console), fetched
# by its commit with the libraries it names as submodules. RECOMP_AZAHAR_DIR: a folder that holds it already.
option(RECOMP_N3DS "Build the Nintendo 3DS family's library" ON)
if(NOT RECOMP_N3DS)
    return()
endif()
include(FetchContent)
set(RECOMP_AZAHAR_DIR "" CACHE PATH "A folder of recomparch-azahar to use instead of fetching it")
set(n3ds_azahar ${RECOMP_AZAHAR_DIR})
if(NOT n3ds_azahar)
    # (SOURCE_SUBDIR: a folder that isn't there, so that it is only fetched here and added below)
    FetchContent_Declare(n3ds_azahar GIT_REPOSITORY https://github.com/Flankrat/recomparch-azahar.git
        GIT_TAG e3811111541d413c400152be2ec8a6182e4b13e0 GIT_SUBMODULES_RECURSE OFF SOURCE_SUBDIR not-added-here)
    FetchContent_MakeAvailable(n3ds_azahar)
    set(n3ds_azahar ${n3ds_azahar_SOURCE_DIR})
endif()
set(n3ds_pic ${CMAKE_POSITION_INDEPENDENT_CODE})
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
add_subdirectory(${n3ds_azahar} ${CMAKE_BINARY_DIR}/azahar EXCLUDE_FROM_ALL)
set(CMAKE_POSITION_INDEPENDENT_CODE ${n3ds_pic})
set(N3DS_RUNTIME ${CMAKE_CURRENT_LIST_DIR}/../runtime)
add_library(recomparch_n3ds SHARED
    ${N3DS_RUNTIME}/n3ds/n3ds_family.cpp ${N3DS_RUNTIME}/n3ds/loader/n3ds_program.cpp
    ${N3DS_RUNTIME}/n3ds/system/compiled_cpu.cpp ${N3DS_RUNTIME}/n3ds/system/system_archives.cpp
    ${N3DS_RUNTIME}/n3ds/cpu/arm11_execute.cpp ${N3DS_RUNTIME}/n3ds/cpu/n3ds_code.cpp
    ${N3DS_RUNTIME}/arm/arm_functions.cpp ${N3DS_RUNTIME}/arm/arm_vfp.cpp)
target_include_directories(recomparch_n3ds PRIVATE ${N3DS_RUNTIME})
target_link_libraries(recomparch_n3ds PRIVATE recomparch_azahar ${CMAKE_DL_LIBS})
# (exact floating point, as compiled code has it: a 3DS thread rounds towards zero; SSE4.2 as Azahar)
if(MSVC)
    target_compile_options(recomparch_n3ds PRIVATE /EHsc /utf-8 /clang:-frounding-math /clang:-ffp-contract=off /clang:-msse4.2)
    target_compile_definitions(recomparch_n3ds PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(recomparch_n3ds PRIVATE user32)
    # conversions of half floats are in compiler-rt's builtins, which lld-link doesn't add by itself
    execute_process(COMMAND ${CMAKE_CXX_COMPILER} /clang:-print-resource-dir OUTPUT_VARIABLE n3ds_resources OUTPUT_STRIP_TRAILING_WHITESPACE)
    target_link_libraries(recomparch_n3ds PRIVATE "${n3ds_resources}/lib/windows/clang_rt.builtins-x86_64.lib")
else()
    target_compile_options(recomparch_n3ds PRIVATE -frounding-math -ffp-contract=off -msse4.2)
    target_link_options(recomparch_n3ds PRIVATE -static-libstdc++ -static-libgcc -Wl,--exclude-libs,ALL)
endif()
# The shared fonts, made from GNU Unifont and our own symbols (tools/n3ds/system_font.py): console_files/n3ds beside the
# program. Unifont comes from its own site; its two licences go along
find_package(Python3 3.10 COMPONENTS Interpreter REQUIRED)
set(N3DS_UNIFONT https://unifoundry.com/pub/unifont/unifont-18.0.02)
FetchContent_Declare(n3ds_unifont URL ${N3DS_UNIFONT}/unifont-18.0.02.tar.gz DOWNLOAD_EXTRACT_TIMESTAMP OFF
    URL_HASH SHA256=a36f000d6f465880a285c0b9aa45bcbed66fb9a217e9d593efc81e8b7066f8c7)
FetchContent_Declare(n3ds_unifont_hex URL ${N3DS_UNIFONT}/font-builds/unifont-18.0.02.hex.gz DOWNLOAD_NO_EXTRACT ON
    URL_HASH SHA256=d3ce17bd594725ae99c2b15b964852d3c697f041c24cb977ea263dbef8363b7c)
FetchContent_MakeAvailable(n3ds_unifont n3ds_unifont_hex)
set(N3DS_TOOLS ${CMAKE_CURRENT_LIST_DIR}/../tools/n3ds)
set(N3DS_FILES ${RECOMP_OUT_DIR}/console_files/n3ds)
set(N3DS_FONTS)
foreach(title 0004009b00014002 0004009b00014102 0004009b00014202 0004009b00014302)
    list(APPEND N3DS_FONTS ${N3DS_FILES}/${title}.romfs)
endforeach()
add_custom_command(OUTPUT ${N3DS_FONTS}
    COMMAND ${Python3_EXECUTABLE} -B ${N3DS_TOOLS}/system_font.py ${N3DS_FILES} --unifont ${n3ds_unifont_hex_SOURCE_DIR}/unifont-18.0.02.hex.gz
            --first ${n3ds_unifont_SOURCE_DIR}/font/plane00/izmg16-plane00.hex
    DEPENDS ${N3DS_TOOLS}/system_font.py ${N3DS_TOOLS}/console_symbols.py COMMENT "Making the Nintendo 3DS's fonts" VERBATIM)
# The licences of what is in the library and the fonts, for the packages: plain files in out/licenses (a folder there would stop
# tools/package_linux_hub.sh)
file(GLOB n3ds_licences ${n3ds_azahar}/externals/*/LICENSE* ${n3ds_azahar}/externals/*/license.txt ${n3ds_azahar}/externals/*/COPY*)
foreach(licence ${n3ds_licences} ${n3ds_azahar}/LICENSE.txt)
    if(IS_DIRECTORY ${licence})
        continue()
    endif()
    get_filename_component(library ${licence} DIRECTORY)
    get_filename_component(library ${library} NAME)
    if(licence STREQUAL "${n3ds_azahar}/LICENSE.txt")
        set(library azahar)
    endif()
    get_filename_component(name ${licence} NAME_WE)
    configure_file(${licence} ${RECOMP_OUT_DIR}/licenses/3ds-${library}-${name}.txt COPYONLY)
endforeach()
file(GLOB n3ds_licences ${n3ds_azahar}/misc/licenses/*.txt)
foreach(licence ${n3ds_licences})
    get_filename_component(name ${licence} NAME)
    configure_file(${licence} ${RECOMP_OUT_DIR}/licenses/3ds-${name} COPYONLY)
endforeach()
configure_file(${n3ds_unifont_SOURCE_DIR}/COPYING ${RECOMP_OUT_DIR}/licenses/unifont-COPYING.txt COPYONLY)
configure_file(${n3ds_unifont_SOURCE_DIR}/OFL-1.1.txt ${RECOMP_OUT_DIR}/licenses/unifont-OFL-1.1.txt COPYONLY)
add_custom_target(recomparch_n3ds_files DEPENDS ${N3DS_FONTS})
add_dependencies(recomparch_n3ds recomparch_n3ds_files)
set_target_properties(recomparch_n3ds PROPERTIES CXX_STANDARD 20 CXX_VISIBILITY_PRESET hidden
    RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR} RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
    RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR} LIBRARY_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR})
