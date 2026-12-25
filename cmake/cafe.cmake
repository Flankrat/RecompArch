# SPDX-License-Identifier: GPL-3.0-or-later
# The Wii U family's library (runtime/cafe/cafe_family.cpp), which the program loads. Not offered to players
# yet: the program's --family option starts it. Its test program: recomparch_cafe_test (CMakeLists.txt).
file(GLOB_RECURSE CAFE_SOURCES CONFIGURE_DEPENDS runtime/cafe/*.cpp)
file(GLOB CAFE_INTERPRETER CONFIGURE_DEPENDS runtime/cpu/interp/*.cpp)
if(WIN32)
    set(CAFE_PLATFORM runtime/platform/win32/fiber.cpp runtime/platform/win32/stack_reserve.cpp)
else()
    set(CAFE_PLATFORM runtime/platform/linux/fiber.cpp)
endif()
add_library(recomparch_wiiu SHARED ${CAFE_SOURCES} ${CAFE_INTERPRETER} ${CAFE_PLATFORM})
target_include_directories(recomparch_wiiu PRIVATE runtime)
# The graphics: Cemu's files (runtime/cafe/cemu) and what connects them. They find each other, and our
# stand-ins for the rest of Cemu (runtime/cafe/cemu_names), under Cemu's own paths.
set(CAFE_GRAPHICS ${CAFE_SOURCES})
list(FILTER CAFE_GRAPHICS INCLUDE REGEX "/runtime/cafe/(cemu/|cafe_(graphics|vk_picture|shader_cache|sound_libs)[.]cpp$)")
set(CAFE_PRELUDE ${CMAKE_SOURCE_DIR}/runtime/cafe/cemu_names/prelude.h)
if(MSVC_FRONTEND)
    set_source_files_properties(${CAFE_GRAPHICS} PROPERTIES COMPILE_OPTIONS "/FI${CAFE_PRELUDE}")
else()
    set_source_files_properties(${CAFE_GRAPHICS} PROPERTIES COMPILE_OPTIONS "-include${CAFE_PRELUDE}")     # (no SHELL: for single files)
endif()
set_source_files_properties(${CAFE_GRAPHICS} PROPERTIES OBJECT_DEPENDS ${CAFE_PRELUDE} INCLUDE_DIRECTORIES
    "${CMAKE_SOURCE_DIR}/runtime/cafe/cemu_names;${CMAKE_SOURCE_DIR}/runtime/cafe/cemu;${CMAKE_SOURCE_DIR}/runtime/cafe/cemu/Cafe;${CMAKE_SOURCE_DIR}/runtime/cafe/cemu_names/Cafe;${vulkan_headers_SOURCE_DIR}/include")
target_link_libraries(recomparch_wiiu PRIVATE glslang::glslang)
add_dependencies(recomparch_wiiu recomp_zlib)          # (cmake/mod_deps.cmake)
target_include_directories(recomparch_wiiu PRIVATE ${RECOMP_DEPS_INSTALL}/include)
target_link_libraries(recomparch_wiiu PRIVATE ${RECOMP_ZLIB_LIB})
# (Cemu writes the console's magic numbers as 'tHrD')
target_compile_options(recomparch_wiiu PRIVATE -Wno-multichar -Wno-invalid-offsetof)
find_package(Threads REQUIRED)
target_link_libraries(recomparch_wiiu PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
if(MSVC_FRONTEND)
    target_compile_options(recomparch_wiiu PRIVATE /EHsc /utf-8 /std:c++latest /FI${CMAKE_SOURCE_DIR}/runtime/cpu/host_fma.h)
    target_compile_definitions(recomparch_wiiu PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(recomparch_wiiu PRIVATE user32)
else()
    target_compile_options(recomparch_wiiu PRIVATE "SHELL:-include ${CMAKE_SOURCE_DIR}/runtime/platform/compat.h"
                                                   "SHELL:-include ${CMAKE_SOURCE_DIR}/runtime/cpu/host_fma.h")
    target_link_options(recomparch_wiiu PRIVATE -static-libstdc++ -static-libgcc -Wl,--exclude-libs,ALL)
endif()
set_target_properties(recomparch_wiiu PROPERTIES CXX_VISIBILITY_PRESET hidden
    RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR} RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
    RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR} LIBRARY_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR})
# (the files taken from Cemu stay under the MPL-2.0: CREDITS.md)
add_custom_command(TARGET recomparch_wiiu POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory ${RECOMP_OUT_DIR}/licenses
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/data/licenses/Cemu-LICENSE.txt ${RECOMP_OUT_DIR}/licenses/)
