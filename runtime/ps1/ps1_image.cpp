// SPDX-License-Identifier: GPL-3.0-or-later
// ps1_image.cpp: see ps1_image.h.
#include "ps1/ps1_image.h"
#include "ps1/ps1_boot.h"

#include <atomic>
#include <new>

using namespace ps1_boot;

namespace
{
// ---- for the core (C)
std::atomic<uint64_t> s_read{ 0 };   // (the drive reads in a thread of its own)
DiscSource& Source(void* disc) { return *(DiscSource*)disc; }
int Raw(void* disc, uint32_t sector, uint8_t* out) { return s_read++, Source(disc).read_raw(sector, out); }
int Mode2(void* disc, uint32_t sector, uint8_t* out) { return Source(disc).read_mode2(sector, out); }
int UserData(void* disc, uint32_t sector, uint8_t* out) { return Source(disc).read_data(sector, 1, out); }
int Subcode(void* disc, uint32_t sector, uint8_t* out) { return Source(disc).subcode(sector, out); }

}   // namespace

uint64_t Ps1Image_SectorsRead() { return s_read; }

bool Ps1Image_Recognise(DiscSource& disc)
{
    Boot boot;
    return IsCd(disc) && ReadBoot(disc, boot) && !boot.newer;
}

std::unique_ptr<Ps1Image> Ps1Image_Of(std::shared_ptr<DiscSource> disc, std::string& error)
{
    Boot boot;
    const bool found = ReadBoot(*disc, boot);
    if (found && boot.newer) return error = "This is a PlayStation 2 disc, not a PlayStation one.", nullptr;
    if (!found || !IsCd(*disc)) return error = "This isn't a PlayStation disc: it has no SYSTEM.CNF and no PSX.EXE.", nullptr;
    auto out = std::make_unique<Ps1Image>();
    if (const std::string why = ReadProgram(*disc, boot, out->program); !why.empty()) return error = (char)std::toupper((unsigned char)why[0]) + why.substr(1) + ".", nullptr;
    out->start = boot.program;
    out->stack = boot.stack;
    out->id = IdOf(boot.program);
    out->region = RegionOf(*disc);
    // (the text decides; a disc without one: the program's own header, then its number, as Europe's begin SCES, SLES or SCED)
    const std::string header((const char*)out->program.data() + 0x4C, 64);
    out->european = !out->region.empty() ? out->region == "SCEE" : header.find("Europe") != std::string::npos || (out->id.size() > 2 && out->id[2] == 'E');
    out->volume = VolumeOf(*disc);
    for (const DiscTrack& t : disc->tracks())
    {
        if (t.session != disc->sessions().front().number) break;   // (the drive plays a disc's first session)
        const bool music = t.kind == DiscTrackKind::Audio;
        out->tracks.push_back({ (uint8_t)t.number, (uint8_t)(t.control ? t.control : music ? 0 : 4), music, (uint32_t)t.start, t.pregap });
    }
    out->source = std::move(disc);
    out->reader = { out->source.get(), Raw, Mode2, UserData, Subcode, out->tracks.data(), (uint32_t)out->tracks.size(),
                    (uint32_t)out->source->sessions().front().lead_out };
    return out;
}

std::unique_ptr<Ps1Image> Ps1Image_Open(const std::filesystem::path& path, std::string& error)
{
    try
    {
        std::shared_ptr<DiscSource> disc = DiscImage_Open(path, &error);
        return disc ? Ps1Image_Of(std::move(disc), error) : nullptr;
    }
    catch (const std::bad_alloc&) { error = "There isn't enough memory to open this disc image."; }
    return nullptr;
}
