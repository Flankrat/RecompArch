# SPDX-License-Identifier: GPL-3.0-or-later
# The PlayStation Vita family's library (runtime/vita/vita_family.cpp), which the program loads (cmake/library_consoles.cmake).
# Nothing is fetched for it: programs that write with the console's own font get the Wii U's free one (cmake/cafe.cmake). Its graphics want Vulkan's headers, which the program has; Vulkan itself is loaded while running
option(RECOMP_VITA "Build the PlayStation Vita family's library" ON)
if(NOT RECOMP_VITA)
    return()
endif()
set(VITA_RUNTIME ${CMAKE_CURRENT_LIST_DIR}/../runtime)
file(GLOB VITA_SOURCES CONFIGURE_DEPENDS ${VITA_RUNTIME}/vita/*.cpp ${VITA_RUNTIME}/vita/cpu/*.cpp ${VITA_RUNTIME}/vita/kernel/*.cpp ${VITA_RUNTIME}/vita/gpu/*.cpp)
add_library(recomparch_vita SHARED ${VITA_SOURCES} ${VITA_RUNTIME}/arm/arm_functions.cpp ${VITA_RUNTIME}/arm/arm_vfp.cpp)
target_include_directories(recomparch_vita PRIVATE ${VITA_RUNTIME})
if(vulkan_headers_SOURCE_DIR)
    target_include_directories(recomparch_vita SYSTEM PRIVATE ${vulkan_headers_SOURCE_DIR}/include)
endif()
find_package(Threads REQUIRED)
target_link_libraries(recomparch_vita PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
# (exact floating point: a program may choose its rounding, and its compiled code is joined with this one's functions)
if(MSVC)
    target_compile_options(recomparch_vita PRIVATE /EHsc /utf-8 /clang:-frounding-math /clang:-ffp-contract=off)
    target_compile_definitions(recomparch_vita PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(recomparch_vita PRIVATE user32)
else()
    target_compile_options(recomparch_vita PRIVATE -frounding-math -ffp-contract=off)
    target_link_options(recomparch_vita PRIVATE -static-libstdc++ -static-libgcc -Wl,--exclude-libs,ALL)
endif()
set_target_properties(recomparch_vita PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON
    RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR} RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
    RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR} LIBRARY_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR})
# whose work is in it: the known shaders (vita2d, SDL), and tools/vita/relocations.py in the build kit (UVLoader)
add_custom_command(TARGET recomparch_vita POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory ${RECOMP_OUT_DIR}/licenses
    COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_CURRENT_LIST_DIR}/../data/licenses/vita2d-MIT.txt ${CMAKE_CURRENT_LIST_DIR}/../data/licenses/SDL-zlib.txt
            ${CMAKE_CURRENT_LIST_DIR}/../data/licenses/UVLoader-Apache-2.0.txt ${RECOMP_OUT_DIR}/licenses/ VERBATIM)
