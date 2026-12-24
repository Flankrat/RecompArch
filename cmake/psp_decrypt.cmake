# SPDX-License-Identifier: GPL-3.0-or-later
# recomp_psp_decrypt: PPSSPP's PSP decryption (libkirk, PrxDecrypter.cpp, the save cipher; GPL, see CREDITS.md) with
# every built-in key removed: the values come by name from the player's key file (PSP-KEYS-DESIGN.md). Used by the
# main CMakeLists.txt (installer tests and tools) and by families/psp (encrypted saves), whichever comes first makes it.
# recomp_aes: libkirk's public-domain Rijndael by itself, one copy for the PSP's and the other consoles' decryption.
# Only include this with RECOMP_PLAYER_KEYS=ON.
if(NOT TARGET recomp_aes)
    add_library(recomp_aes STATIC ${CMAKE_CURRENT_LIST_DIR}/../runtime/install/psp_decrypt/ext/libkirk/AES.c)
    if(MSVC_FRONTEND)
        target_compile_options(recomp_aes PRIVATE /W0)
        target_compile_definitions(recomp_aes PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(recomp_aes PRIVATE -w)
    endif()
endif()
if(NOT TARGET recomp_psp_decrypt)
    set(_psp_dec ${CMAKE_CURRENT_LIST_DIR}/../runtime/install/psp_decrypt)
    add_library(recomp_psp_decrypt STATIC ${_psp_dec}/ext/libkirk/kirk_engine.c
                ${_psp_dec}/ext/libkirk/bn.c ${_psp_dec}/ext/libkirk/ec.c ${_psp_dec}/ext/libkirk/psp_sha1.cpp
                ${_psp_dec}/Core/ELF/PrxDecrypter.cpp
                # save data (runtime/install/psp_save_crypt.h): PPSSPP's sceChnnlsv.cpp and SavedataParam's crypto
                ${_psp_dec}/Core/HLE/sceChnnlsv.cpp ${_psp_dec}/Core/Dialog/SavedataCrypt.cpp)
    target_include_directories(recomp_psp_decrypt PRIVATE ${_psp_dec})
    target_link_libraries(recomp_psp_decrypt PUBLIC recomp_aes)
    if(MSVC_FRONTEND)
        target_compile_options(recomp_psp_decrypt PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/EHsc> $<$<COMPILE_LANGUAGE:CXX>:/std:c++latest>
                               /utf-8 /W0)
        target_compile_definitions(recomp_psp_decrypt PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(recomp_psp_decrypt PRIVATE -w)   # PPSSPP's and libkirk's code as it came
    endif()
endif()
