# SPDX-License-Identifier: GPL-3.0-or-later
# retro_mesen_ws: the WonderSwan (Color), MesenCE's picture chip, sound chip, timers, copies, serial line, EEPROMs and cartridges
# with RecompArch's V30MZ (see runtime/retro_mesen/ws_machine.h). MesenCE's files aren't in this repository: cmake/mesen_fetch.cmake
# fetches the ones below, each with the checksum it had when it was looked through (lane retromore, Dec 23 2026: the list is
# exactly what clang's dependency list names for ws_machine.cpp and the .cpp files here).
# Not among them, on purpose: Core/WS/WsConsole.cpp (it holds the grey palette the console's start-up program leaves behind; ours
# is in ws_machine.cpp, with values of our own), the start-up programs, MesenCE's WsCpu (ours is runtime/v30mz) and its debugger.
# Needs V30MZ_GEN (the V30MZ interpreter, made in CMakeLists.txt).
include(cmake/mesen_fetch.cmake)
mesen_fetch(mesen_ws_cpp
    89c8093617adfcf9616c7ebe6d67c00a3cecf4455df97178ecca51d17fd46924  Core/Debugger/AddressInfo.h
    0153c46ba38901c5ee80e5fb3ebc82e8d32d6ef346a81d8615567a08fc7a86e0  Core/pch.h
    580e3340550f2f239206a437b12220145feb5630752799aafe0ba44d93dfa666  Core/Shared/BaseState.h
    7fbda3f95537e4d2af590121e7830a67f9f19237a5f62bcf293200bca049bd41  Core/Shared/ControlDeviceState.h
    2bfd330c33354c4e1b5b2206bb3fbc8c0617b5e8c9ec63c47daddce276e1a005  Core/Shared/CpuType.h
    5ad6a676ed0a5a882a7aff9044fcc8155a1a725e3cb813436a798e6f7a1c1a8a  Core/Shared/EventType.h
    bc83397293b3f353223a56b92f70db17fb17cbfcc12a8c9e42d3e6a0de89547d  Core/Shared/MemoryOperationType.h
    2adeb7c0bc6cf98d01605df2379859fe9d46228a11b318c8da139247493cc6a3  Core/Shared/MemoryType.h
    6ff4f9235737495009e6a4883dec7bb1bf717c6fdb47acddd313f70720c56c68  Core/Shared/RenderedFrame.h
    30d691d7f106cf3672d8d2fbe8684e3fc7f203a3d839819d18d47881edc3059e  Core/Shared/SettingTypes.h
    987b5af3ef4500c9e60ee005b254d408ac2ae47c5f2d18b6a46636a9a9196a06  Core/Shared/Utilities/S3511ARtc.cpp
    c184fc654285594804a7631c63647985180fb030163758e0d12a085034d7137e  Core/Shared/Utilities/S3511ARtc.h
    184f5a910439de8e4d8a095627b47330b61cb8abe1f1c97c9e48d4dbb88ec406  Core/WS/APU/WsApuCh1.h
    a8d604cb51ddc4ade7cfef1dd17ea71e3b1dd376370619c947a2fdaa58c88ab0  Core/WS/APU/WsApuCh2.h
    110c6a243f451872a06ae67bebaa641c5b0ec278c6e2afbf0ce5b07ad8cd2bc4  Core/WS/APU/WsApuCh3.h
    ca5a33fbd545aa34fdb4c31f3b0eb436a5a6d63f31b895c2d5ceae99a55f3b99  Core/WS/APU/WsApuCh4.h
    38941631e4a0d2bb6f7896244c9963f756c69a85dfc791440ad2f41e233386f4  Core/WS/APU/WsApu.cpp
    59b387f3dd6e6d5f7fd70708a61ae4d58f182b1d015b3cf00f6af5a1c4fca1b9  Core/WS/APU/WsApu.h
    7bd08a48f308be45bc5a59eaf6af17397745bb707408885de83a2e9a5fab4756  Core/WS/APU/WsHyperVoice.h
    ab463fffd69ebc45e9355324fb86912ad954063b6cab6acecc96ead91969ee18  Core/WS/Carts/WsCartBandai2001.cpp
    7827dcbec3ed7ef895cabd677ba3fcbbbb1e9a984cad2f3c944f67ae1cfe1f99  Core/WS/Carts/WsCartBandai2001.h
    a295409c3573dcce1803fe1602bcdf1693833d497b195d18267d5c6619156a38  Core/WS/Carts/WsCartBandai2003.cpp
    a5ba462ee68f6ec0328d73a633ab68b2b43cc0b50dd784a83c3f4763dc3caa35  Core/WS/Carts/WsCartBandai2003.h
    f5ef0f75f5146d72bc6bb9576bbfdfc85382fc03277f016bdce32d4339a1b9ea  Core/WS/Carts/WsCart.cpp
    dd8cdb1ff1c926336dfdb201f781b4a2eda0adf7c4c5d5ce79e4a36228428a5e  Core/WS/Carts/WsCart.h
    635a0b4d2d05bd4f6e1ffbaf6ac42bae03ab71cce1984647f3de54ddaf327215  Core/WS/Carts/WsRtc.cpp
    55b9e588c9869c72d932d37b5ffe94bb7f29f2fc9fd0aa865d2994a5fcee9eca  Core/WS/Carts/WsRtc.h
    09e2f26d6e15cd06e6a3a884be83a6433ddee8246cf2cbbaf62a7b0e3577907b  Core/WS/WsDmaController.cpp
    3b996d0b61b6121f6c412ba2ae5d021828579fe12c5c523deb3e55971bcd3ac0  Core/WS/WsDmaController.h
    2f08b86b719a02ec55b984f8c489e9cfee8b82704d37a4e434938a903202c28f  Core/WS/WsEeprom.cpp
    d9075332d729061976eb2d6ca34a9525a9be29a49e47693049587fc98f1b87c5  Core/WS/WsEeprom.h
    114162f0207f1ec35370239262a8cf7c4c150e854859103df7c9d0f0585cc0e6  Core/WS/WsMemoryManager.cpp
    f9993eeb7964dea81d84f2ec307c96faa3012c8b338b6c36869b39793794d78b  Core/WS/WsMemoryManager.h
    b71f91fd526ab295a2547eaa2019a04d793589353b0602b363eafa05ebb9ef5c  Core/WS/WsPpu.cpp
    6c03ec84a43535850e28c25f2d7a82e60ebeec257340d2dd7abc0de1eafd3bfa  Core/WS/WsPpu.h
    06f354ff02e7194ad73efddd3341c9ffca4a120c5b7bcd0f419193de901f8c35  Core/WS/WsSerial.cpp
    12c134bd9df247fe86561146c04304e7e8f32cb90264e46c8aa7ebddcb8933cf  Core/WS/WsSerial.h
    78a89c7e2ee6553d6234b2749bca8d8f25b5a7537eb28ce943b98a7bd42fe2dc  Core/WS/WsTimer.cpp
    6e66b2574670936ef43350b594d6d7c3edf066fd1aa7617b9e4b3490600c6e83  Core/WS/WsTimer.h
    64f0e6dd9b0ef05d6a8a7ada5b15cccbca8a3d37f7c94716ca510015c1248f5f  Core/WS/WsTypes.h
    fd1903078a95195db570f8258f98fab316fdb2c4fa3d90d86e655e16b64f0de2  Utilities/Audio/OnePoleLowPassFilter.h
    5bfac7e10ae13a08b537705e27049ce99bcb417a32bcff6162d2e6b4103da9eb  Utilities/BitUtilities.h
    823ccc8a4ffee3ebb5fa12d73707a5c2281cf4b5203ffef48b7d4221b475e5d6  Utilities/HexUtilities.cpp
    2bef2cc4ce3161ee184c005b1e2a1f1cc5fad5307611e198e7f189caa858022f  Utilities/HexUtilities.h
    f7ff2bdc8a03ec4a8d7cdfd45e4a892b015229ee11e593288312f339f705c4cf  Utilities/ISerializable.h
    5cdf8a51c230800b639bbd3f12c6bfbccaa893e0a27d8cb7238b4e058b854901  Utilities/magic_enum.hpp
    66c28caa8ba67827b8618039f21841b2317d4d5804c1c7ecff38b0c773a29872  Utilities/miniz.cpp
    7d6323ced968b206cc4b0fb024a9bb58d139af398728cabdd085a26f8c0b6cec  Utilities/miniz.h
    ec7fb5d581b4cf5541b2a15f40092a78243c5d90fa318f8cddf5adf794655482  Utilities/pch.h
    bcee684e5b2180e385ed164774225d59c0d5c4525dd193846ffbdf1f292cee7d  Utilities/safe_ptr.h
    725235c80953130da2977ebef8bd0a49be5944d09328b17900638caa03daec1e  Utilities/Serializer.cpp
    9e882570998c0c8229edf3a0fe4de1d966384d841355f7ae5f78d9060a384c82  Utilities/Serializer.h
    8afa77cc8e1ecce7c50bf59be9b60abe824c8c321007c9dd17822e6c07bc0b38  Utilities/SimpleLock.h
    bbb78d9d0de7c462728a758ac50c1a1c9885473e47f71d78d29797263f8a7dac  Utilities/StringUtilities.h
    5e02cf26a0aab601a66f5cd4940c14942153c727903c833070c1766debc2267b  Utilities/TimeUtilities.h
    e64e69b9607edf99570b05cf17d48b65ffd506ddb5dc91d4e29c871d8685d096  Utilities/UTF8Util.cpp
    f50818d280dcee67656684052b6bac6882f2e8a7b7846966c7f13102d15ac7aa  Utilities/UTF8Util.h
)
# These names lead to files of ours (ws_rest.h): what the chips ask of the rest of MesenCE, and the processor
set(mesen_ws_names ${MESEN_DIR}/ours_ws)
foreach(name WS/WsConsole.h WS/WsControlManager.h WS/WsCpu.h Shared/Emulator.h Shared/EmuSettings.h Shared/BatteryManager.h
        Shared/MessageManager.h Shared/NotificationManager.h Shared/RewindManager.h Shared/Video/VideoDecoder.h Shared/Audio/SoundMixer.h)
    file(CONFIGURE OUTPUT ${mesen_ws_names}/${name} CONTENT "#include \"ws_rest.h\"\n" @ONLY)
endforeach()

set(mesen_ws_ours ${CMAKE_SOURCE_DIR}/runtime/retro_mesen)
add_library(retro_mesen_ws STATIC EXCLUDE_FROM_ALL ${mesen_ws_ours}/ws_machine.cpp ${mesen_ws_cpp} ${V30MZ_GEN}/v30mz_interp.inc)
target_include_directories(retro_mesen_ws PUBLIC ${mesen_ws_ours} ${CMAKE_SOURCE_DIR}/runtime
    PRIVATE ${mesen_ws_names} ${MESEN_DIR}/Core ${MESEN_DIR} ${MESEN_DIR}/Utilities ${V30MZ_GEN})
set_target_properties(retro_mesen_ws PROPERTIES CXX_STANDARD 20)
if(MSVC_FRONTEND)
    target_compile_options(retro_mesen_ws PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/EHsc> /utf-8)
    target_compile_definitions(retro_mesen_ws PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
endif()
