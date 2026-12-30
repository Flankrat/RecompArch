# SPDX-License-Identifier: GPL-3.0-or-later
# The Dreamcast (runtime/dreamcast), as
#   dreamcast_machine       the console without a window (static)
#   recomparch_dreamcast    the console family's library the program loads (runtime/family/family.h)
# Their test is tools/tests/test_dreamcast_family.py, which builds both itself.
get_filename_component(DREAMCAST_ROOT ${CMAKE_CURRENT_LIST_DIR}/.. ABSOLUTE)
file(GLOB DREAMCAST_SOURCES CONFIGURE_DEPENDS ${DREAMCAST_ROOT}/runtime/dreamcast/*.cpp ${DREAMCAST_ROOT}/runtime/dreamcast/bios/*.cpp)
list(FILTER DREAMCAST_SOURCES EXCLUDE REGEX "/dc_family[.]cpp$")
add_library(dreamcast_machine STATIC ${DREAMCAST_SOURCES})
target_include_directories(dreamcast_machine PUBLIC ${DREAMCAST_ROOT}/runtime)
target_compile_definitions(dreamcast_machine PUBLIC _CRT_SECURE_NO_WARNINGS)
set_target_properties(dreamcast_machine PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden)
# The SH-4's sums must come out bit for bit: no product and sum in one step (runtime/superh/sh_fpu.h). The files that choose
# the PC's rounding say so themselves (FENV_ACCESS); -frounding-math for everything would only make the rest slower.
if(MSVC_FRONTEND)
    target_compile_options(dreamcast_machine PRIVATE /EHsc /utf-8 /std:c++20 /clang:-ffp-contract=off /clang:-fno-rounding-math)
else()
    target_compile_options(dreamcast_machine PRIVATE -std=c++20 -ffp-contract=off -fno-rounding-math -fsigned-char)
endif()
find_package(Threads REQUIRED)

add_library(recomparch_dreamcast SHARED ${DREAMCAST_ROOT}/runtime/dreamcast/dc_family.cpp)
target_link_libraries(recomparch_dreamcast PRIVATE dreamcast_machine recomp_disc Threads::Threads ${CMAKE_DL_LIBS})
if(MSVC_FRONTEND)
    target_compile_options(recomparch_dreamcast PRIVATE /EHsc /utf-8 /std:c++20)
else()
    target_compile_options(recomparch_dreamcast PRIVATE -std=c++20 -fvisibility=hidden)
    file(WRITE ${CMAKE_BINARY_DIR}/dreamcast_exports.map "{ global: ra_family_get; ra_family_build; ra_family_saves; local: *; };\n")     # (the C++ library's templates too)
    target_link_options(recomparch_dreamcast PRIVATE -static-libstdc++ -static-libgcc -Wl,--exclude-libs,ALL -Wl,--version-script,${CMAKE_BINARY_DIR}/dreamcast_exports.map)
endif()
# the licence of what the sound chip has from MAME, beside the program's others (out/licenses, which the packages ship)
add_custom_command(TARGET recomparch_dreamcast POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory ${RECOMP_OUT_DIR}/licenses
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${DREAMCAST_ROOT}/runtime/dreamcast/mame_aica_LICENSE.txt ${RECOMP_OUT_DIR}/licenses/MAME-aica-LICENSE.txt)
set_target_properties(recomparch_dreamcast PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR} RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
    RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR} LIBRARY_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR})
