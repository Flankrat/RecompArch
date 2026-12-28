# Wii U games that are still encrypted, at install (runtime/install/wiiu_plain.h): the player's Wii U key file, a disc
# image's own disc key and the title's ticket, used once. Included by CMakeLists.txt, which sets RECOMP_PLAYER_KEYS,
# MSVC_FRONTEND, RECOMP_OUT_DIR and _key_test_sha1 (the system's SHA-1, which player_key.cpp's tests link).
#   recomparch_wiiu_key_test      made-up titles, disc images and values, both directions
#   recomparch_wiiu_key_test_off  as RECOMP_PLAYER_KEYS=OFF builds it: nothing decrypted, a polite refusal
#   recomparch_wiiu_install       the install step from the command line (for tools/build_cafe_game.py --installer)
# Without RECOMP_PLAYER_KEYS wiiu_crypto.cpp (AES, SHA-1) isn't compiled and all three take decrypted games only.
foreach(t recomparch_wiiu_key_test recomparch_wiiu_key_test_off recomparch_wiiu_install)
    set(_wiiu_main tools/wiiu_key_test/main.cpp)
    if(t STREQUAL "recomparch_wiiu_install")
        set(_wiiu_main tools/wiiu_install/main.cpp)
    endif()
    add_executable(${t} ${_wiiu_main} runtime/install/wiiu_plain.cpp runtime/install/player_key_named.cpp)
    target_include_directories(${t} PRIVATE runtime/install runtime)
    if(RECOMP_PLAYER_KEYS AND NOT t STREQUAL "recomparch_wiiu_key_test_off")
        target_sources(${t} PRIVATE runtime/install/wiiu_crypto.cpp)
    else()
        target_compile_definitions(${t} PRIVATE RECOMP_PLAYER_KEYS=0)
    endif()
    if(NOT t STREQUAL "recomparch_wiiu_install")
        # (the test's own encrypter, never in the program)
        target_compile_definitions(${t} PRIVATE RECOMP_WIIU_KEY_TEST)
        # the stored key file (player_key.h); the command line takes a key file's path instead
        target_sources(${t} PRIVATE runtime/install/wiiu_plain_key.cpp runtime/install/player_key.cpp ${_key_test_sha1})
        if(WIN32)
            target_link_libraries(${t} PRIVATE bcrypt)
        endif()
    endif()
    if(WIN32)
        target_compile_definitions(${t} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    endif()
    if(MSVC_FRONTEND)
        target_compile_options(${t} PRIVATE /EHsc /std:c++latest /utf-8)
    endif()
    set_target_properties(${t} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${RECOMP_OUT_DIR}
                                          RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${RECOMP_OUT_DIR}
                                          RUNTIME_OUTPUT_DIRECTORY_RELEASE ${RECOMP_OUT_DIR})
endforeach()
