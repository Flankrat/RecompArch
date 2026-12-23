// SPDX-License-Identifier: GPL-3.0-or-later
// What the NAND holds before the game starts (main.cpp calls NAND_InitSystemFiles after
// IOS_Init): the folders a console always has, the system settings (SYSCONF, written each boot so
// config.ini changes apply), the system menu's setting.txt, and WiiConnect24's files. Nothing a
// game already changed is overwritten, except SYSCONF's values below.
#include "device.h"
#include "fs_filesystem.h"
#include "settings_handler.h"
#include "sysconf.h"

#include "../config.h"
#include "../dolphin_flags.h"
#include "../gx/video.h"
#include "../region.h"

#include <cstring>
#include <iterator>
#include <string>
#include <vector>

#include "wc24_seed.inc"

namespace
{
using namespace IOS::HLE;
constexpr FS::Modes kRW{FS::Mode::ReadWrite, FS::Mode::ReadWrite, FS::Mode::ReadWrite};

// a folder and the folders above it, where missing
void MakeFolder(FS::FileSystem& fs, const std::string& path)
{
    fs.CreateFullPath(0, 0, path + "/", 0, kRW);
}

// a file with these bytes, only if there is no such file yet
void SeedFile(FS::FileSystem& fs, const std::string& path, const std::vector<u8>& bytes)
{
    if (fs.GetMetadata(0, 0, path)) return;   // (there already: the game's or an earlier run's)
    const std::string parent = path.substr(0, path.rfind('/'));
    MakeFolder(fs, parent);
    if (fs.CreateFile(0, 0, path, 0, kRW) != FS::ResultCode::Success) return;
    auto file = fs.OpenFile(0, 0, path, FS::Mode::Write);
    if (!file || !file->Write(bytes.data(), bytes.size()))
        LOG_WARN("NAND: could not write {}", path);
}

// SYSCONF with RecompArch's settings on top of what is there (or Dolphin's defaults)
void WriteSysconf(std::shared_ptr<FS::FileSystem> fs)
{
    SysConf conf(fs);   // (loads the NAND's, or the defaults)
    using E = SysConf::Entry;
    conf.SetData<u8>("IPL.LNG", E::Byte, (u8)g_config.language);
    conf.SetData<u8>("IPL.AR", E::Byte, g_config.widescreen ? 1 : 0);
    conf.SetData<u8>("IPL.PGS", E::Byte, (g_videoConfig.dolphinFlags & DF_NO_PROGRESSIVE) ? 0 : 1);
    // PAL60: on for PAL games, off for NTSC ones, as Dolphin (some crash with it on: Doc Louis's
    // Punch-Out!!). Written for both: a game's USA and European releases can share a NAND
    const bool pal = std::strcmp(Region_Current().video, "PAL") == 0;
    conf.SetData<u8>("IPL.E60", E::Byte, pal ? 1 : 0);
    // the sound mode a game reads (SCGetSoundMode): stereo where there is no entry yet (the
    // defaults in sysconf.cpp have none), as Dolphin; a stored choice (0 mono, 2 surround) stays
    if (!conf.GetEntry("IPL.SND")) conf.SetData<u8>("IPL.SND", E::Byte, 1);
    conf.SetData<u8>("IPL.SSV", E::Byte, 1);
    conf.SetData<u8>("IPL.EULA", E::ByteBool, 1);
    conf.SetData<u32>("IPL.CB", E::Long, 0);
    conf.SetData<u8>("BT.BAR", E::Byte, 1);
    conf.SetData<u8>("BT.MOT", E::Byte, 1);
    conf.SetData<u32>("NET.WCFG", E::Long, 1);
    // the console's country (first byte of IPL.SADR)
    if (SysConf::Entry* sadr = conf.GetOrAddEntry("IPL.SADR", E::BigArray))
    {
        if (sadr->bytes.size() < 0x1008) sadr->bytes.resize(0x1008);
        sadr->bytes[0] = Region_Current().country;
    }
    // the console's nickname: UTF-16BE, 10 characters at most, then a NUL and the length
    if (SysConf::Entry* nik = conf.GetOrAddEntry("IPL.NIK", E::SmallArray))
    {
        static const char kNick[] = "Recomp";
        std::vector<u8> bytes(22, 0);
        for (size_t i = 0; kNick[i]; i++) bytes[2 * i + 1] = (u8)kNick[i];
        bytes[21] = (u8)(sizeof(kNick) - 1);
        nik->bytes = std::move(bytes);
    }
    // (SysConf writes the file when it goes: through /tmp/SYSCONF and a rename)
}
}   // namespace

// setting.txt: the system menu's settings for the release being played, encrypted as a console
// stores them (Dolphin's SettingsWriter)
std::vector<uint8_t> BuildSettingTxt()
{
    const GameRelease& r = Region_Current();
    Common::SettingsWriter w;
    w.AddSetting("AREA", r.area);
    w.AddSetting("MODEL", r.model);
    w.AddSetting("DVD", "0");
    w.AddSetting("MPCH", "0x7FFE");
    w.AddSetting("CODE", r.code);
    w.AddSetting("SERNO", "123456789");
    w.AddSetting("VIDEO", r.video);
    w.AddSetting("GAME", r.game);
    const Common::SettingsBuffer& b = w.GetBytes();
    return std::vector<uint8_t>(b.begin(), b.end());
}

void NAND_InitSystemFiles()
{
    EmulationKernel& k = EmulationKernel::Get();
    std::shared_ptr<FS::FileSystem> fs = k.GetFS();
    if (!fs) return;
    k.GetFSCore();   // (FS starts: /tmp is cleared, as on a console)

    for (const std::string& dir : {std::string("/shared2/sys"), Region_TitleDataDir(),
                                   std::string("/title/00000001/00000002/data"), std::string("/tmp"),
                                   std::string("/meta"), std::string("/sys")})
    {
        MakeFolder(*fs, dir);
    }

    WriteSysconf(fs);

    // the system menu's setting.txt, only when there is none
    SeedFile(*fs, "/title/00000001/00000002/data/setting.txt", BuildSettingTxt());

    // WiiConnect24's files as a console leaves them (Mario Kart Wii needs them), only where missing
    for (const Wc24File& f : kWc24Files)
    {
        std::vector<u8> bytes(f.size, 0);
        for (size_t i = 0; i < f.count; i++)
        {
            const Wc24Run& run = f.runs[i];
            if ((size_t)run.offset + run.length <= bytes.size() && (size_t)run.at + run.length <= sizeof(kWc24Bytes))
                std::memcpy(bytes.data() + run.offset, kWc24Bytes + run.at, run.length);
        }
        SeedFile(*fs, f.path, bytes);
    }
}
