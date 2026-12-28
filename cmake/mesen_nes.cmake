# SPDX-License-Identifier: GPL-3.0-or-later
# retro_mesen_nes: the NES, MesenCE's picture chip, sound chip and cartridge boards with RecompArch's 6502 (see
# runtime/retro_mesen/nes_machine.h). MesenCE's files aren't in this repository: cmake/mesen_fetch.cmake fetches the ones below.
# Not among them, on purpose: the disk system, the sound chip of board 85 (a table out of the chip), arcade cabinets, MesenCE's
# palettes and its processor. nes_boards.cpp says which boards there are.
include(cmake/mesen_fetch.cmake)
mesen_fetch(mesen_nes_cpp
    89c8093617adfcf9616c7ebe6d67c00a3cecf4455df97178ecca51d17fd46924  Core/Debugger/AddressInfo.h
    a58aa383d593374aeb17c4cd13aa4d68a655ed927e661cd84af29e15a2dae375  Core/NES/APU/ApuEnvelope.h
    98323059942ef0a3c683343b767edec96ac01ba86085dbe0ce885fd31d8055c1  Core/NES/APU/ApuFrameCounter.h
    b6afd124298059b8b4fb39c3f9382fde0f749f3db1db4a49f0a25db890f8932f  Core/NES/APU/ApuLengthCounter.h
    7a24da4e66654be9de5ed7fe7b53089e8f5e634e29e7e71232cf1c3935d274ba  Core/NES/APU/ApuTimer.h
    18e6afa8248eac6e090a471fd4f943c41b2d771fb7191c88916a7885d6bfeddd  Core/NES/APU/DeltaModulationChannel.cpp
    884fa678f840972e16ebf1b98894e12ef7c260ee9251151eb07f986cf61c17ee  Core/NES/APU/DeltaModulationChannel.h
    8bda5aca60a6e1368519aaf55665653b3737dc8ddc5cfd6c5332b91e554ca1c7  Core/NES/APU/NesApu.cpp
    92ccc16d85d847124f0cb25a4b651f43d87c3e97b7360f6ff8b5b666e84b48e8  Core/NES/APU/NesApu.h
    1b59e48b7cf672158feb940aadda034074d648ca4c670b8aebdf470d2b2112b8  Core/NES/APU/NoiseChannel.h
    0e8e8d7916cc85854b8f501de735eb2ed41597a39487970940f1fad0a4da3238  Core/NES/APU/SquareChannel.h
    e3ec0a36503e45202693cc2bf230aa385f2b8cf1a97f644a14a52c8aa8cc8175  Core/NES/APU/TriangleChannel.h
    89d1ba3ca83843c76e7ed7e5079cce5c6d4123433103f8d06583a9059cb3a70b  Core/NES/BaseMapper.cpp
    e7843c92e282dc06e1564b8b8de417e826b324ae9cb810d18aa7319d5c32cf74  Core/NES/BaseMapper.h
    5cd3087e42615d5f0ca45c3b25eeea76cba3e58695b384a5a139a162878b019e  Core/NES/BaseNesPpu.cpp
    8015042c4b3981d8e278111a56e9d2329c0d39918a93de5e2194221837162f8e  Core/NES/BaseNesPpu.h
    913ea1806a7752b0d4ef1569d973d9df2eeb962817fc8c15bf0e91e62e039612  Core/NES/Debugger/IExtModeMapperDebug.h
    53f495f00d8550523e449ea4fe35735818d83bfb632ab6e054e968c68df6e3e5  Core/NES/DefaultNesPpu.h
    0bb56117514b4aff53adaff8d5d71adb1f7ae98bf21f66743cbe7db897cf7518  Core/NES/INesMemoryHandler.h
    2f8a2805b176aa54aae564526c9e6ff4d3b10a36fb2e747f0dde50e3073b5ba7  Core/NES/InternalRamHandler.h
    0499a75c8e8c4ddba66be3fc7c9d0ea3ad9eeb3b0289f066cc21eb98567036d7  Core/NES/Mappers/A12Watcher.h
    228bec77f1acbd06362d82444aa699935116f894d6f2f68dce8bca2ff144199d  Core/NES/Mappers/Audio/Mmc5Audio.h
    7b8e1abff28d597c14fc423daa4c8b7a2b563a0be7e837049e5e38344cf0e43b  Core/NES/Mappers/Audio/Namco163Audio.h
    92faa9b72f7f11f5beb81f08efee5b7c4eb38e725ed66a13af69e534ea1cde9d  Core/NES/Mappers/Audio/Sunsoft5bAudio.h
    713d25fe9a9ff2f521ac38efe6b070485feae6e457a2612fc70ff11b67294bc2  Core/NES/Mappers/Audio/Vrc6Audio.h
    207034cabc332b54944f5f34cf8604c36a7f60f296a8be23c99401b28181d889  Core/NES/Mappers/Audio/Vrc6Pulse.h
    fb25f69947acc3cdb338d28b080f3b685d2fcfe7560dc824b33d8862c538d82c  Core/NES/Mappers/Audio/Vrc6Saw.h
    0f0ac4463e5b305d0eab64bbb44fa1b2812fff11af987776f0cd1af7205d11fd  Core/NES/Mappers/Bandai/Bandai74161_7432.h
    67ec39c20c0d59c0977dbaba79d0c0e40b9235f2617d7ed78613bfa66160bbe4  Core/NES/Mappers/Bandai/BandaiFcg.h
    8e06b971239b008220dbd0333bf9c85538b2268831e3702448f6f485430aef2d  Core/NES/Mappers/Bandai/BaseEeprom24C0X.h
    251e06ae244846f9f532438180351bfe6096af939534b7aed5ea4251e8742b9f  Core/NES/Mappers/Bandai/Eeprom24C01.h
    fd8698cea9110528088cdd6aaee0ef436cc125354261b1df7e118ff792a1f7d0  Core/NES/Mappers/Bandai/Eeprom24C02.h
    addc7929138eb6938f2fa0a06ba8fb24d164e64fb2389ffadde33638f60df8be  Core/NES/Mappers/Codemasters/BF9096.h
    a0f1109d2191298b841f7aad72808b557aee4639e676965031dec3dd30650ec1  Core/NES/Mappers/Codemasters/BF909x.h
    c520ee8b5997a13fe265d74e03e8599d773b540a2ccdeed1cbaf8996611d3f6a  Core/NES/Mappers/Homebrew/Action53.h
    8e6a097a1ae6e6e0e1b6a2a5f8fb76b125d258bbb1ab8ed1d88c888aeeaf69da  Core/NES/Mappers/Homebrew/FlashSST39SF040.h
    db569a7472cb8ca4e9c043aa4bd46bf69268e2f3938f2e75646ea4a43ffb2c8b  Core/NES/Mappers/Homebrew/MagicFloor218.h
    9d82951c821cf0faa45856d7f588d71cd5e6f09fc3bc827d942f6c542d0fc01d  Core/NES/Mappers/Homebrew/NsfCart31.h
    7501f2b068b01574426ca1006d020374acb3beb544ea979482a1c32d933b0cd0  Core/NES/Mappers/Homebrew/SealieComputing.h
    5c6bec3307bfedc8101c478b9dbb3166d3c1707f0d3e637b539f79c270769108  Core/NES/Mappers/Homebrew/UnRom512.h
    0bbda45bee2a3b2efd6caa2cea843d22e11475765ea3ede3e2652638fa004b5b  Core/NES/Mappers/Irem/BnRom.h
    a438e3513a90bc9399212eb404a50884a4ec8af6339c4bf2cf3753f8f936ba3d  Core/NES/Mappers/Irem/IremG101.h
    b0bd8aec75bab319ce6137652edfa67a3d932fe30c263d85537e3980befb828a  Core/NES/Mappers/Irem/IremH3001.h
    5800ca98542b47962335d8e17fd59efaaf5670ef2baba2eaa17deb1af07e9981  Core/NES/Mappers/Irem/IremLrog017.h
    a6a35a0e5e431e9c1ae5500d238be2f5e733a0427908b33aa6458445d67f2c10  Core/NES/Mappers/Irem/IremTamS1.h
    976456380af59aa3d9e89671a32ae54b7db703ce568c184f2f29bcfba37da5a9  Core/NES/Mappers/Jaleco/JalecoJf11_14.h
    896d709893eccbd97b6c11a5dfe872c09c6bbb76e315299bfd690fc5e2086ded  Core/NES/Mappers/Jaleco/JalecoJf13.h
    d304a82372467b482f1cfa77001101a78fecfb0ad16b0c70dae5f985be9bab5f  Core/NES/Mappers/Jaleco/JalecoJf16.h
    97dc73eeffc25fb0a783736202010d9c2ac3ad0930217abeb4fd829b74733773  Core/NES/Mappers/Jaleco/JalecoJf17_19.h
    f58094a5a26dff315b78eba6983c57dc65c8288e8bdb61b2a511fef6bd7b631a  Core/NES/Mappers/Jaleco/JalecoJfxx.h
    134ca8c25a01c3565667d80611d95c26e936ac10b3e6d0580957f8407ce86c21  Core/NES/Mappers/Jaleco/JalecoSs88006.h
    0aef2dd3457b05ab8b7b4594dce78ecd66485a75927a92d7feca3055c8a47971  Core/NES/Mappers/Konami/VRC1.h
    453df3db620290eea82e96692e9ba3f4638d7b18a38f57a98dd8e4a535b9dfa8  Core/NES/Mappers/Konami/VRC2_4.h
    ee78ab0ed5d1158cd004c69fbe0dbc7bd0b99e9b2e54315b585c1d6249246ea1  Core/NES/Mappers/Konami/VRC3.h
    3c86f40be094f878d0a71874b44f141d1757fd78a1be08b0f630796028a42b84  Core/NES/Mappers/Konami/VRC6.h
    fb4581d9a9a9289864db566beb40203e2a901909bb00231c383d8b99db158c02  Core/NES/Mappers/Konami/VrcIrq.h
    0f04af4c4892e8bc28ea7a9fa4bc0213211dd8e7a94dd6acdb499009fe0da9f0  Core/NES/Mappers/Mmc3Variants/MMC3_ChrRam.h
    c53de4fffc4d8e0e6100a8d8d2c480a64efac906fa72780588e152eb037f1230  Core/NES/Mappers/Namco/Namco108.h
    53769d8ce802703329fe51915d575560aea2a375c2e56ff0dd144bdea77e71ee  Core/NES/Mappers/Namco/Namco108_154.h
    8082d617e471721262e4a4898bd88c92f6878e4acca2c1eb55fca71879a71faf  Core/NES/Mappers/Namco/Namco108_76.h
    36cdcb10fe3103734723764a845a12eac810617db9ddd56f0171bfd887e8b1c6  Core/NES/Mappers/Namco/Namco108_88.h
    c70c97ddb1e4b1fa7261795461f2c0bcbde279e8c82d9c8fe8608009a1bcf03d  Core/NES/Mappers/Namco/Namco108_95.h
    1d3a21075975e0c609e43f7bc07f953af7746f8f58dce5c5f37e9e4c1179a210  Core/NES/Mappers/Namco/Namco163.h
    ce4bb4da125a26a2387275e8ad73b958c09ad96f998e3c0b9883932a66669f4e  Core/NES/Mappers/Nintendo/AXROM.h
    e2cd898e61958c99880670f50eafa26e8b57040ed8e7811853c35a3f4ec73c15  Core/NES/Mappers/Nintendo/CNROM.h
    6df0e2d4d30e83cae7493cdfaca1f8691b89997b84149ec066cd894030e734cf  Core/NES/Mappers/Nintendo/CpRom.h
    81a4092f78780cc3a2e6ae55aede52201f1da9747cc86073fa0c0e4ed6cf83f9  Core/NES/Mappers/Nintendo/GxRom.h
    585f61df3189be12b94709660ea4ff3c332ff7947e1509254ff672b02f48f7c1  Core/NES/Mappers/Nintendo/MMC1.h
    39d6e808fb5b30892535009518ae60753761cc6e56b24f337874e87e55bb28fe  Core/NES/Mappers/Nintendo/MMC1_155.h
    c41794ce63610283c333144a16479917a9b97e58d67d94b12e5a068b3777ebdc  Core/NES/Mappers/Nintendo/MMC2.h
    1d4bec75f3d30d6c5fe1f400e33750619551418f9034cf8dbbf02ea85a3f863e  Core/NES/Mappers/Nintendo/MMC3.h
    13b1e914f15eb4fa77f858da14396ef25c9bda82fbe0004a8b003a20746ffd48  Core/NES/Mappers/Nintendo/MMC3_37.h
    901d9a2615c2b8431f4dbb87f6e432ac06e7bc58cad734f558a40d2fc4745d88  Core/NES/Mappers/Nintendo/MMC3_47.h
    3aabe01cddc6066cdc35a415c66a3b6cc3b340c2d6b89ed4be9256ef36cfda31  Core/NES/Mappers/Nintendo/MMC4.h
    32c4d095545250f5f19659a27098ff263b32bc0bdf39aa37f5b547d20061e461  Core/NES/Mappers/Nintendo/MMC5.h
    ff12f59617e48290c26cb0d1d8b2bf654db12a92bc1d7eac1080ff4e45aa0c80  Core/NES/Mappers/Nintendo/Mmc5MemoryHandler.h
    6a759a7c0f0fc21816e3f929b43fb0adbcf4215b88b770c7bec88ba93b053923  Core/NES/Mappers/Nintendo/NROM.h
    8770d8c38273a6ab2b1507a95e9782fa05817527fe086a465d9ab0a0e6f8ff55  Core/NES/Mappers/Nintendo/TxSRom.h
    bb4c99d27646e5bbfb26a5f9389a9c57c5ead664a3220617b9a0e3928fd88d8a  Core/NES/Mappers/Nintendo/UNROM.h
    3f476f62dd80dceb5aacb78d4ed18387b66aee6f600c6d2238e9313e2292015e  Core/NES/Mappers/Nintendo/UnRom_180.h
    d47ad68a67139232c2bc4687a46369ea4c3c16e93f467ff8ffd6b9bb38c1a625  Core/NES/Mappers/Nintendo/UnRom_94.h
    7a9cb1dd3338b9d3f30e8b26c93e6449421729b9e4dc8f8c896b38e90ae2bbd5  Core/NES/Mappers/Sunsoft/Sunsoft184.h
    1e82664d259d0e409a36d0679151f4dd979934dd4fc3161edfaaaeb88b6d9e64  Core/NES/Mappers/Sunsoft/Sunsoft3.h
    405617fc9285a088148d953bc930fe6db5072c4bc56f22ce6c80c5bc9ce16ecd  Core/NES/Mappers/Sunsoft/Sunsoft4.h
    97a1dfc2a67b9bc4e5f6bdda8e2fccaa08cdaf588888149255f0d5bc788d37e1  Core/NES/Mappers/Sunsoft/Sunsoft89.h
    669e6216e63823d6119ce2904b53cb18a7725f268a5a5ef3895272419b388fce  Core/NES/Mappers/Sunsoft/Sunsoft93.h
    80ec966cacc76956dd401867bd4d6ffbdd4d69645d089fc5d989ff621855f7ec  Core/NES/Mappers/Sunsoft/SunsoftFme7.h
    e0f3bfd2d7b2c35611d182212c3c63f3306d364f22719037f6ebe14cb7d375aa  Core/NES/Mappers/Taito/TaitoTc0190.h
    39b5c5f2a0369196da9ac4d1bd941616ad3380fbc9222fbc57d9794cee515df0  Core/NES/Mappers/Taito/TaitoTc0690.h
    160fd6ff668c93378a5991304263e2e80412d48a81939736e692f9215e600d06  Core/NES/Mappers/Taito/TaitoX1005.h
    065eada36b354d10d4a0a640d8ef4c35ce4adc191d31c05d594b9c6c6690d0b2  Core/NES/Mappers/Taito/TaitoX1017.h
    0c57fcfa7c37fa606666df0f89cdf4375b9bf9ccb9aae52952637e2bec27519b  Core/NES/Mappers/Tengen/Rambo1.h
    a99a2720da8f4caa4b5983a4c93f5b557a7de178ec4d2a1931f433d54383f4d7  Core/NES/Mappers/Tengen/Rambo1_158.h
    b5f997c9089ca774be632f90363eccaa0fe0c1306dc1face0a021dc57b72058e  Core/NES/Mappers/Unlicensed/ColorDreams.h
    c3837e153437878f02dfb8b934cd0e5abe4b61025db327f1c92254b6344ceaeb  Core/NES/Mappers/Unlicensed/Nina01.h
    f86a7403dec5e91316ea4d6197a34d831f6159564b0af99dcfedef928a6fa4fa  Core/NES/Mappers/Unlicensed/Nina03_06.h
    32d882e9d3bcd75552abcf5e1bc0147c59e4b21ee9ef783dd6ecf3eba03bc6a9  Core/NES/Mappers/Homebrew/Cheapocabra.h
    08edd6b6e56fad3434fb9bc85034e584c6ec70c69be58c27d164983bbd321d95  Core/NES/Mappers/Mmc3Variants/McAcc.h
    1400dd9d968bc4d184ff37a65bd3e8d21647b15f99b9d070ba0556c238f382e8  Core/NES/Mappers/Ntdec/Mapper112.h
    fbb147cb85cb2e61debddac24c7f08d9e5f20dfdb02075c7676b5e1dfcf62f2a  Core/NES/Mappers/Sachen/Sachen74LS374N.h
    ab3e89df0160a360fbc04ec0a18fd47cf5b139ed3916d577e87a1ae55369017c  Core/NES/Mappers/Sachen/Sachen8259.h
    c9a99bd9e68e3bc9b10f18675e60aed8113596e86740b855b9c64d3b7af60a58  Core/NES/Mappers/Sachen/Sachen_133.h
    66d379e79f12106b99239d410fb5ba7b5d7423fd49279afc4736ebaa8e2cdb37  Core/NES/Mappers/Sachen/Sachen_136.h
    d99a7fa3aba42c6c483029576063f0ea45ebc926db257ba1aebffb9ed504d974  Core/NES/Mappers/Sachen/Sachen_145.h
    c9ecac22a8ea219c65b11700a99b4b2493f42881dbbb0cbd270cc98ea8d0301a  Core/NES/Mappers/Sachen/Sachen_147.h
    d8fd2a95385c82ec86d593e25e69fb441de64c6657d9d97bf5dd3cb213845506  Core/NES/Mappers/Sachen/Sachen_148.h
    cb14d2698fed5154d35ea630f6beaf1eb872e3527d15350c9e66f678047821d2  Core/NES/Mappers/Sachen/Sachen_149.h
    649303696601cb15d41fdbb47f18c0fc18a9e2be6e0bbe1540ed6d5374fdc288  Core/NES/Mappers/Txc/Txc22000.h
    f6a16f86c2dab6678709b71025b28c13c09c4ddbc809a4ff4d59cf00b16bc3a2  Core/NES/Mappers/Txc/Txc22211A.h
    adea521b281df50e5a00d42185b917d046c4873a9f011a226172b5798bd5ce7d  Core/NES/Mappers/Txc/Txc22211B.h
    2870ddccbea5d2af35a8ee11afdd2919b24cea3341b725efd02461f822139be9  Core/NES/Mappers/Txc/Txc22211C.h
    527f8e59d754f2285682c8dd5900373adbfd9e77330646cfc6ea4fd8f4308411  Core/NES/Mappers/Txc/TxcChip.h
    a5ec19464478956a1261e07f0a52fa32c350dbb3ab076dd6c64951b9ecb28c76  Core/NES/Mappers/Unlicensed/ActionEnterprises.h
    c28619dfdcf776ecc9247c2b2e1763fdc4cf35d58c313c0ba720ad4f7be41b39  Core/NES/Mappers/Unlicensed/ColorDreams46.h
    62166a0161ff1f4ddfa6a6e34e802ed33c91f2e355278d4fcd9340977cefc54f  Core/NES/Mappers/Unlicensed/DaouInfosys.h
    0b123576b14bf4eec9519bdecd9d63428942a6be3967b14a05864a0915b00707  Core/NES/Mappers/Unlicensed/Mapper240.h
    d745a36c6f62de1fae038dfc5747d67eaa10f1c0c0ac513c9471da6776a3f81c  Core/NES/Mappers/Unlicensed/Mapper246.h
    7c92a776f5444ff8b542a9874cca6058536d756f606bcf3ed1728f17c3db61ae  Core/NES/NesConstants.h
    e66b588cfb00f435747e04f8339b8473420fe959fc7a25b7d86b5e88cf33a29a  Core/NES/NesHeader.cpp
    baaff3abae5209d4eaa6238698a65fa1b337b965f84f35c75ec158a9f0b611c2  Core/NES/NesHeader.h
    3f85677dae01e0de0a7184c5812ae9187fe82680dd28cca59921d6e1e95aa936  Core/NES/NesMemoryManager.cpp
    3dad186d3ea770728024eec84625a29a96c8c349c302baf723124929a5eb89a3  Core/NES/NesMemoryManager.h
    846c4768a8f34d54d73b4fd765219743ce41ab72c0e9ff701452b58926ee52be  Core/NES/NesPpu.cpp
    bebd4da04498c1d29978094594d9511ef130e0b6c529a72b4fb0b9f8dc792b66  Core/NES/NesPpu.h
    ddae36024288a569475eb6016b2e88c9c36a2c4ab6c8d762679ad74ccc79d1f1  Core/NES/NesTypes.h
    b31defebf489362bfa8b2360203eaf6034a76a80c1ca45a31f1f3cf2843c6e37  Core/NES/NsfPpu.h
    e0301b58da18743311cd769637b11bfc26f0513f780de80ac98e96f6e6d0b953  Core/NES/OpenBusHandler.h
    af425e0078c5491a95b4504864a3f90455699abd13e3933a1c82945ab76fcffd  Core/NES/RomData.h
    580e3340550f2f239206a437b12220145feb5630752799aafe0ba44d93dfa666  Core/Shared/BaseState.h
    7fbda3f95537e4d2af590121e7830a67f9f19237a5f62bcf293200bca049bd41  Core/Shared/ControlDeviceState.h
    2bfd330c33354c4e1b5b2206bb3fbc8c0617b5e8c9ec63c47daddce276e1a005  Core/Shared/CpuType.h
    5ad6a676ed0a5a882a7aff9044fcc8155a1a725e3cb813436a798e6f7a1c1a8a  Core/Shared/EventType.h
    bc83397293b3f353223a56b92f70db17fb17cbfcc12a8c9e42d3e6a0de89547d  Core/Shared/MemoryOperationType.h
    2adeb7c0bc6cf98d01605df2379859fe9d46228a11b318c8da139247493cc6a3  Core/Shared/MemoryType.h
    6ff4f9235737495009e6a4883dec7bb1bf717c6fdb47acddd313f70720c56c68  Core/Shared/RenderedFrame.h
    30d691d7f106cf3672d8d2fbe8684e3fc7f203a3d839819d18d47881edc3059e  Core/Shared/SettingTypes.h
    0153c46ba38901c5ee80e5fb3ebc82e8d32d6ef346a81d8615567a08fc7a86e0  Core/pch.h
    e3c1fdd5afb91428c917bb45d8a4182c4a2ce931fccc144fe11e19a5972994bd  Utilities/Audio/blip_buf.cpp
    0dbfcc11fc9366b87022329ca2980d1557c2548dc2a0260f9cb16fda47734600  Utilities/Audio/blip_buf.h
    5bfac7e10ae13a08b537705e27049ce99bcb417a32bcff6162d2e6b4103da9eb  Utilities/BitUtilities.h
    823ccc8a4ffee3ebb5fa12d73707a5c2281cf4b5203ffef48b7d4221b475e5d6  Utilities/HexUtilities.cpp
    2bef2cc4ce3161ee184c005b1e2a1f1cc5fad5307611e198e7f189caa858022f  Utilities/HexUtilities.h
    f7ff2bdc8a03ec4a8d7cdfd45e4a892b015229ee11e593288312f339f705c4cf  Utilities/ISerializable.h
    87f9395f38534dba3ddf05ea0e9581e881ca49a01867ca1055c6050776a8aea7  Utilities/Patches/IpsPatcher.cpp
    e18ee76f580a1bd94f09b962f41e2cbcfa9f9ab7bb6c4cd5345d9cff91b44724  Utilities/Patches/IpsPatcher.h
    725235c80953130da2977ebef8bd0a49be5944d09328b17900638caa03daec1e  Utilities/Serializer.cpp
    9e882570998c0c8229edf3a0fe4de1d966384d841355f7ae5f78d9060a384c82  Utilities/Serializer.h
    8afa77cc8e1ecce7c50bf59be9b60abe824c8c321007c9dd17822e6c07bc0b38  Utilities/SimpleLock.h
    bbb78d9d0de7c462728a758ac50c1a1c9885473e47f71d78d29797263f8a7dac  Utilities/StringUtilities.h
    e64e69b9607edf99570b05cf17d48b65ffd506ddb5dc91d4e29c871d8685d096  Utilities/UTF8Util.cpp
    f50818d280dcee67656684052b6bac6882f2e8a7b7846966c7f13102d15ac7aa  Utilities/UTF8Util.h
    5cdf8a51c230800b639bbd3f12c6bfbccaa893e0a27d8cb7238b4e058b854901  Utilities/magic_enum.hpp
    66c28caa8ba67827b8618039f21841b2317d4d5804c1c7ecff38b0c773a29872  Utilities/miniz.cpp
    7d6323ced968b206cc4b0fb024a9bb58d139af398728cabdd085a26f8c0b6cec  Utilities/miniz.h
    ec7fb5d581b4cf5541b2a15f40092a78243c5d90fa318f8cddf5adf794655482  Utilities/pch.h
    bcee684e5b2180e385ed164774225d59c0d5c4525dd193846ffbdf1f292cee7d  Utilities/safe_ptr.h
    8ceb4b9ee5adedde47b31e975c1d90c73ad27b6b165a1dcd80c7c545eb65b903  LICENSE
)
# MesenCE's licence (GPL-3.0), shipped in out/licenses beside the program that has the NES in it (CMakeLists.txt)
set(RECOMP_MESEN_LICENSE ${MESEN_DIR}/LICENSE)

# Three files are used with RecompArch's changes (runtime/retro_mesen/patches, each says why). The fetched ones stay as they are:
# copies get the patches, in a folder named after the patches' text, so a changed patch makes new copies.
# Only building RecompArch itself needs git for this: the code that is built on a player's PC (tools/build_rom_code.py, core_nes)
# has none of these files in it.
set(mesen_nes_changed Core/NES/APU/DeltaModulationChannel.cpp Core/NES/NesPpu.cpp Core/NES/NesPpu.h)
file(GLOB mesen_nes_patches CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/runtime/retro_mesen/patches/*.patch)
list(SORT mesen_nes_patches)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${mesen_nes_patches})
set(mesen_nes_key "")
foreach(patch IN LISTS mesen_nes_patches)
    file(SHA256 ${patch} sum)
    string(APPEND mesen_nes_key ${sum})
endforeach()
string(SHA256 mesen_nes_key "${mesen_nes_key}")
string(SUBSTRING ${mesen_nes_key} 0 10 mesen_nes_key)
set(mesen_nes_own ${MESEN_DIR}/nes-changed-${mesen_nes_key})
if(NOT EXISTS ${mesen_nes_own}/done)
    find_program(MESEN_GIT git)
    mark_as_advanced(MESEN_GIT)
    if(NOT MESEN_GIT)
        message(FATAL_ERROR "git is needed: it puts RecompArch's changes into three files of the NES")
    endif()
    file(REMOVE_RECURSE ${mesen_nes_own})
    foreach(name IN LISTS mesen_nes_changed)
        get_filename_component(folder ${mesen_nes_own}/${name} DIRECTORY)
        file(COPY ${MESEN_DIR}/${name} DESTINATION ${folder})
    endforeach()
    foreach(patch IN LISTS mesen_nes_patches)
        # (GIT_CEILING_DIRECTORIES: the build folder usually lies in RecompArch's own repository, where git would take the paths from)
        execute_process(COMMAND ${CMAKE_COMMAND} -E env --unset=GIT_DIR --unset=GIT_WORK_TREE --unset=GIT_INDEX_FILE GIT_CEILING_DIRECTORIES=${MESEN_DIR}
                                ${MESEN_GIT} -c core.autocrlf=false apply --whitespace=nowarn ${patch}
                        WORKING_DIRECTORY ${mesen_nes_own} RESULT_VARIABLE failed ERROR_VARIABLE why)
        if(failed)
            message(FATAL_ERROR "${patch} doesn't fit MesenCE's files: ${why}")
        endif()
    endforeach()
    file(TOUCH ${mesen_nes_own}/done)
endif()
foreach(name IN LISTS mesen_nes_changed)
    if(name MATCHES "\\.cpp$")
        list(REMOVE_ITEM mesen_nes_cpp ${MESEN_DIR}/${name})
        list(APPEND mesen_nes_cpp ${mesen_nes_own}/${name})
        set_source_files_properties(${mesen_nes_own}/${name} PROPERTIES COMPILE_OPTIONS "-w") # (as mesen_fetch does for the others)
    endif()
endforeach()
# These names lead to files of ours: what the chips ask of the rest of MesenCE
set(mesen_nes_names ${MESEN_DIR}/ours_nes)
foreach(name NES/NesConsole.h NES/NesCpu.h NES/NesControlManager.h NES/NesSoundMixer.h NES/Epsm.h NES/NesDefaultVideoFilter.h
        Debugger/DebugTypes.h Shared/Emulator.h Shared/EmuSettings.h Shared/CheatManager.h Shared/NotificationManager.h
        Shared/RewindManager.h Shared/MessageManager.h Shared/BatteryManager.h Shared/RomInfo.h Shared/FirmwareHelper.h
        Shared/Video/VideoDecoder.h Shared/Utilities/AvMergeUtilities.h Utilities/FolderUtilities.h Utilities/VirtualFile.h)
    file(CONFIGURE OUTPUT ${mesen_nes_names}/${name} CONTENT "#include \"nes_rest.h\"\n" @ONLY)
endforeach()
foreach(name NES/HdPacks/HdNesPpu.h NES/HdPacks/HdBuilderPpu.h NES/Input/DatachBarcodeReader.h)
    file(CONFIGURE OUTPUT ${mesen_nes_names}/${name} CONTENT "#include \"nes_left_out.h\"\n" @ONLY)
endforeach()

# The helpers the SNES uses too are built once, in retro_mesen_common
include(${CMAKE_CURRENT_LIST_DIR}/mesen_common.cmake)
list(FILTER mesen_nes_cpp EXCLUDE REGEX "${MESEN_COMMON_REGEX}")

set(mesen_nes_ours ${CMAKE_SOURCE_DIR}/runtime/retro_mesen)
add_library(retro_mesen_nes STATIC EXCLUDE_FROM_ALL ${mesen_nes_ours}/nes_machine.cpp ${mesen_nes_ours}/nes_boards.cpp
            ${mesen_nes_cpp} ${CMAKE_SOURCE_DIR}/runtime/nes/nes_file.c)
target_link_libraries(retro_mesen_nes PRIVATE retro_mesen_common)
add_dependencies(retro_mesen_nes recomparch_m6502_interp)
target_include_directories(retro_mesen_nes PUBLIC ${mesen_nes_ours} ${CMAKE_SOURCE_DIR}/runtime
    PRIVATE ${mesen_nes_names} ${mesen_nes_own}/Core ${MESEN_DIR}/Core ${MESEN_DIR} ${MESEN_DIR}/Utilities ${M6502_GEN})
set_target_properties(retro_mesen_nes PROPERTIES CXX_STANDARD 20)
set_source_files_properties(${mesen_nes_ours}/nes_boards.cpp PROPERTIES COMPILE_OPTIONS "-w") # (only MesenCE's boards in it)
include(${CMAKE_CURRENT_LIST_DIR}/retro.cmake)
add_library(recomp_nes STATIC EXCLUDE_FROM_ALL ${mesen_nes_ours}/nes_family.cpp) # the hub's family on top of it
target_link_libraries(recomp_nes PRIVATE retro_mesen_nes PUBLIC recomp_retro)
recomp_retro_options(recomp_nes)
if(MSVC_FRONTEND)
    target_compile_options(retro_mesen_nes PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/EHsc> /utf-8)
    target_compile_definitions(retro_mesen_nes PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
endif()
