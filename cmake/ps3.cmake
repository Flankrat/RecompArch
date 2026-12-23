# SPDX-License-Identifier: GPL-3.0-or-later
# The PlayStation 3 family's library (runtime/ps3/ps3_family.cpp), which the program loads. Not offered to players
# yet: the program's --family option starts it, with a game's code from tools/ps3/build_game.py as --family-code.
# Its test: tools/tests/test_ps3_family.py. (ppu/ppu_library.cpp and ppu/kit belong to the games' code, not here.)
file(GLOB PS3_SOURCES CONFIGURE_DEPENDS runtime/ps3/*.cpp runtime/ps3/lv2/*.cpp runtime/ps3/libs/*.cpp runtime/ps3/rsx/*.cpp runtime/ps3/loader/*.cpp)
if(WIN32)
    set(PS3_PLATFORM runtime/platform/win32/fiber.cpp runtime/platform/win32/stack_reserve.cpp)
else()
    set(PS3_PLATFORM runtime/platform/linux/fiber.cpp)
endif()
add_library(recomparch_ps3 SHARED ${PS3_SOURCES} runtime/ps3/ppu/ppu_run.cpp ${PS3_PLATFORM})
find_package(Threads REQUIRED)
target_link_libraries(recomparch_ps3 PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
# drawing with the graphics card (runtime/ps3/rsx/card), where the program is built with what that needs
if(TARGET glslang::glslang AND vulkan_headers_SOURCE_DIR)
    file(GLOB PS3_CARD_SOURCES CONFIGURE_DEPENDS runtime/ps3/rsx/card/*.cpp)
    target_sources(recomparch_ps3 PRIVATE ${PS3_CARD_SOURCES})
    target_compile_definitions(recomparch_ps3 PRIVATE PS3_CARD)
    target_include_directories(recomparch_ps3 SYSTEM PRIVATE ${vulkan_headers_SOURCE_DIR}/include)
    target_link_libraries(recomparch_ps3 PRIVATE glslang::glslang glslang::glslang-default-resource-limits)
endif()
if(MSVC_FRONTEND)
    target_compile_options(recomparch_ps3 PRIVATE /EHsc /utf-8 /std:c++latest)
    target_compile_definitions(recomparch_ps3 PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(recomparch_ps3 PRIVATE user32)
else()
    target_link_options(recomparch_ps3 PRIVATE -static-libstdc++ -static-libgcc -Wl,--exclude-libs,ALL)
endif()
set_target_properties(recomparch_ps3 PROPERTIES CXX_VISIBILITY_PRESET hidden
    RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR} RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
    RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR} LIBRARY_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR})
