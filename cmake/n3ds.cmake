# SPDX-License-Identifier: GPL-3.0-or-later
# The Nintendo 3DS family's library (runtime/n3ds/n3ds_family.cpp), which the program loads; for now only its
# --family option starts it. It needs our clean copy of Azahar (recomparch-azahar: no keys, no files of the
# console), whose folder RECOMP_AZAHAR_DIR names. Without one, nothing here is built.
set(RECOMP_AZAHAR_DIR "" CACHE PATH "The folder of recomparch-azahar, for the Nintendo 3DS family")
if(NOT RECOMP_AZAHAR_DIR)
    return()
endif()
set(n3ds_pic ${CMAKE_POSITION_INDEPENDENT_CODE})
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
add_subdirectory(${RECOMP_AZAHAR_DIR} ${CMAKE_BINARY_DIR}/azahar EXCLUDE_FROM_ALL)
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
set_target_properties(recomparch_n3ds PROPERTIES CXX_STANDARD 20 CXX_VISIBILITY_PRESET hidden
    RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR} RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
    RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR} LIBRARY_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR})
