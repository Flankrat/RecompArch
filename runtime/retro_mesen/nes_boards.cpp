// SPDX-License-Identifier: GPL-3.0-or-later
// Which of MesenCE's boards belongs to which number in a .nes file, after Core/NES/MapperFactory.cpp of MesenCE b21adf2
// (Copyright (C) 2014-2026 Sour, 2026 contributors, GPL-3.0-or-later). Here are the boards of the consoles' licensed games
// and those of today's homebrew, and of the makers who sold games of their own without a licence (Color Dreams, AVE, HES, Action
// Enterprises, Sachen, TXC, C&E, Daou). Left out on purpose: the disk system (it needs a program out of the console), arcade
// cabinets, boards whose purpose was to tell copies from originals, and VRC7 (85), whose sound chip has a table of its maker's
// sounds in it that would need a replacement.
#include "nes_rest.h"
#include "NES/BaseMapper.h"
#include "NES/RomData.h"
#include "NES/Mappers/Bandai/Bandai74161_7432.h"
#include "NES/Mappers/Bandai/BandaiFcg.h"
#include "NES/Mappers/Codemasters/BF9096.h"
#include "NES/Mappers/Codemasters/BF909x.h"
#include "NES/Mappers/Homebrew/Action53.h"
#include "NES/Mappers/Homebrew/MagicFloor218.h"
#include "NES/Mappers/Homebrew/NsfCart31.h"
#include "NES/Mappers/Homebrew/SealieComputing.h"
#include "NES/Mappers/Homebrew/UnRom512.h"
#include "NES/Mappers/Irem/BnRom.h"
#include "NES/Mappers/Irem/IremG101.h"
#include "NES/Mappers/Irem/IremH3001.h"
#include "NES/Mappers/Irem/IremLrog017.h"
#include "NES/Mappers/Irem/IremTamS1.h"
#include "NES/Mappers/Jaleco/JalecoJf11_14.h"
#include "NES/Mappers/Jaleco/JalecoJf13.h"
#include "NES/Mappers/Jaleco/JalecoJf16.h"
#include "NES/Mappers/Jaleco/JalecoJf17_19.h"
#include "NES/Mappers/Jaleco/JalecoJfxx.h"
#include "NES/Mappers/Jaleco/JalecoSs88006.h"
#include "NES/Mappers/Konami/VRC1.h"
#include "NES/Mappers/Konami/VRC2_4.h"
#include "NES/Mappers/Konami/VRC3.h"
#include "NES/Mappers/Konami/VRC6.h"
#include "NES/Mappers/Mmc3Variants/MMC3_ChrRam.h"
#include "NES/Mappers/Namco/Namco108.h"
#include "NES/Mappers/Namco/Namco108_154.h"
#include "NES/Mappers/Namco/Namco108_76.h"
#include "NES/Mappers/Namco/Namco108_88.h"
#include "NES/Mappers/Namco/Namco108_95.h"
#include "NES/Mappers/Namco/Namco163.h"
#include "NES/Mappers/Nintendo/AXROM.h"
#include "NES/Mappers/Nintendo/CNROM.h"
#include "NES/Mappers/Nintendo/CpRom.h"
#include "NES/Mappers/Nintendo/GxRom.h"
#include "NES/Mappers/Nintendo/MMC1.h"
#include "NES/Mappers/Nintendo/MMC1_155.h"
#include "NES/Mappers/Nintendo/MMC2.h"
#include "NES/Mappers/Nintendo/MMC3.h"
#include "NES/Mappers/Nintendo/MMC3_37.h"
#include "NES/Mappers/Nintendo/MMC3_47.h"
#include "NES/Mappers/Nintendo/MMC4.h"
#include "NES/Mappers/Nintendo/MMC5.h"
#include "NES/Mappers/Nintendo/NROM.h"
#include "NES/Mappers/Nintendo/TxSRom.h"
#include "NES/Mappers/Nintendo/UNROM.h"
#include "NES/Mappers/Nintendo/UnRom_180.h"
#include "NES/Mappers/Nintendo/UnRom_94.h"
#include "NES/Mappers/Sunsoft/Sunsoft184.h"
#include "NES/Mappers/Sunsoft/Sunsoft3.h"
#include "NES/Mappers/Sunsoft/Sunsoft4.h"
#include "NES/Mappers/Sunsoft/Sunsoft89.h"
#include "NES/Mappers/Sunsoft/Sunsoft93.h"
#include "NES/Mappers/Sunsoft/SunsoftFme7.h"
#include "NES/Mappers/Taito/TaitoTc0190.h"
#include "NES/Mappers/Taito/TaitoTc0690.h"
#include "NES/Mappers/Taito/TaitoX1005.h"
#include "NES/Mappers/Taito/TaitoX1017.h"
#include "NES/Mappers/Tengen/Rambo1.h"
#include "NES/Mappers/Tengen/Rambo1_158.h"
#include "NES/Mappers/Unlicensed/ColorDreams.h"
#include "NES/Mappers/Unlicensed/Nina01.h"
#include "NES/Mappers/Unlicensed/Nina03_06.h"
#include "NES/Mappers/Homebrew/Cheapocabra.h"
#include "NES/Mappers/Mmc3Variants/McAcc.h"
#include "NES/Mappers/Ntdec/Mapper112.h"
#include "NES/Mappers/Sachen/Sachen74LS374N.h"
#include "NES/Mappers/Sachen/Sachen8259.h"
#include "NES/Mappers/Sachen/Sachen_133.h"
#include "NES/Mappers/Sachen/Sachen_136.h"
#include "NES/Mappers/Sachen/Sachen_145.h"
#include "NES/Mappers/Sachen/Sachen_147.h"
#include "NES/Mappers/Sachen/Sachen_148.h"
#include "NES/Mappers/Sachen/Sachen_149.h"
#include "NES/Mappers/Txc/Txc22000.h"
#include "NES/Mappers/Txc/Txc22211A.h"
#include "NES/Mappers/Txc/Txc22211B.h"
#include "NES/Mappers/Txc/Txc22211C.h"
#include "NES/Mappers/Unlicensed/ActionEnterprises.h"
#include "NES/Mappers/Unlicensed/ColorDreams46.h"
#include "NES/Mappers/Unlicensed/DaouInfosys.h"
#include "NES/Mappers/Unlicensed/Mapper240.h"
#include "NES/Mappers/Unlicensed/Mapper246.h"

static BaseMapper* board(const RomData& d)
{
    const uint8_t sub = d.Info.SubMapperID;
    switch (d.Info.MapperID)
    {
    case 0: return new NROM();
    case 1: return new MMC1();
    case 2: return new UNROM();
    case 3: return new CNROM();
    case 4: return sub == 3 ? (BaseMapper*)new McAcc() : new MMC3(); // (3: Acclaim's chip, whose line counter works differently)
    case 5: return new MMC5();
    case 7: return new AXROM();
    case 9: return new MMC2();
    case 10: return new MMC4();
    case 11: return new ColorDreams();
    case 13: return new CpRom();
    case 16: case 153: case 159: return new BandaiFcg();
    case 18: return new JalecoSs88006();
    case 19: case 210: return new Namco163();
    case 21: case 22: case 23: case 25: return new VRC2_4();
    case 24: return new VRC6(VRCVariant::VRC6a);
    case 26: return new VRC6(VRCVariant::VRC6b);
    case 28: return new Action53();
    case 29: return new SealieComputing();
    case 30: return new UnRom512();
    case 31: return new NsfCart31();
    case 32: return new IremG101();
    case 33: return new TaitoTc0190();
    case 34: return sub == 1 || (sub == 0 && !d.ChrRom.empty()) ? (BaseMapper*)new Nina01() : new BnRom();
    case 36: return new Txc22000();
    case 37: return new MMC3_37();
    case 46: return new ColorDreams46();
    case 47: return new MMC3_47();
    case 48: return new TaitoTc0690();
    case 64: return new Rambo1();
    case 65: return new IremH3001();
    case 66: return new GxRom();
    case 67: return new Sunsoft3();
    case 68: return new Sunsoft4();
    case 69: return new SunsoftFme7();
    case 70: return new Bandai74161_7432(false);
    case 71: return new BF909x();
    case 72: return new JalecoJf17_19(false);
    case 73: return new VRC3();
    case 75: return new VRC1();
    case 76: return new Namco108_76();
    case 77: return new IremLrog017();
    case 78: return new JalecoJf16();
    case 79: return new Nina03_06(false);
    case 80: return new TaitoX1005(false);
    case 82: case 552: return new TaitoX1017();
    case 86: return new JalecoJf13();
    case 87: return new JalecoJfxx(false);
    case 88: return new Namco108_88();
    case 89: return new Sunsoft89();
    case 92: return new JalecoJf17_19(true);
    case 93: return new Sunsoft93();
    case 94: return new UnRom_94();
    case 95: return new Namco108_95();
    case 97: return new IremTamS1();
    case 101: return new JalecoJfxx(true);
    case 111: return new Cheapocabra();
    case 112: return new Mapper112();
    case 113: return new Nina03_06(true);
    case 118: return new TxSRom();
    case 119: return new MMC3_ChrRam(0x40, 0x7F, 8);
    case 132: return new Txc22211A();
    case 133: return new Sachen_133();
    case 136: return new Sachen_136();
    case 137: return new Sachen8259(Sachen8259Variant::Sachen8259D);
    case 138: return new Sachen8259(Sachen8259Variant::Sachen8259B);
    case 139: return new Sachen8259(Sachen8259Variant::Sachen8259C);
    case 140: return new JalecoJf11_14();
    case 141: return new Sachen8259(Sachen8259Variant::Sachen8259A);
    case 144: return new ColorDreams();
    case 145: return new Sachen_145();
    case 146: return new Nina03_06(false);
    case 147: return new Sachen_147();
    case 148: return new Sachen_148();
    case 149: return new Sachen_149();
    case 150: case 243: return new Sachen74LS374N();
    case 152: return new Bandai74161_7432(true);
    case 154: return new Namco108_154();
    case 155: return new MMC1_155();
    case 156: return new DaouInfosys();
    case 158: return new Rambo1_158();
    case 172: return new Txc22211B();
    case 173: return new Txc22211C();
    case 180: return new UnRom_180();
    case 184: return new Sunsoft184();
    case 206: return new Namco108();
    case 207: return new TaitoX1005(true);
    case 218: return new MagicFloor218();
    case 228: return new ActionEnterprises();
    case 232: return new BF9096();
    case 240: return new Mapper240();
    case 246: return new Mapper246();
    }
    return nullptr;
}
unique_ptr<BaseMapper> nes_board(const RomData& data) { return unique_ptr<BaseMapper>(board(data)); }
