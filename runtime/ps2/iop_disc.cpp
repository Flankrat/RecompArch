// SPDX-License-Identifier: GPL-3.0-or-later
// Written for RecompArch. See iop.h: the disc in the drive, as files (cdrom0:) and as the drive itself (the calls of PS2SDK's libcdvd).
//
// WHAT THIS IS, IN PLAIN WORDS
// A disc's program reads it in two ways: it opens "cdrom0:\DATA\MAP.BIN;1" like any file, or it asks the drive for sectors by their number.
// Both end in the disc's image, which runtime/disc reads (.iso, .cue with .bin, .chd). The numbers and buffers of the calls are the ones of
// PS2SDK's ee/rpc/cdvd (AFL-2.0, facts only, no code). A real drive takes its time; this one has everything ready at once.
#include "iop.h"

#include "disc/disc_files.h"
#include "iop_words.h"

namespace iop
{
namespace
{
constexpr int32_t E_NO_ENTRY = -2, E_IO = -5;
constexpr uint32_t MOST = 32u << 20;
// What sceCdGetError tells.
constexpr uint32_t OK = 0, UNKNOWN = 0x10, NO_DISC = 0x12, PARAMETER = 0x22, READ_ERROR = 0x30;
constexpr uint32_t READY = 2, NOT_READY = 6;    // sceCdDiskReady's answers
constexpr uint32_t STOPPED = 0, PAUSED = 0x0A;  // sceCdStatus's: a drive that has read its sectors waits at the next one
} // namespace

bool Side::OnDisc(const std::string& device) const
{
    return disc && (device.empty() || device == "cdrom" || (device == "cdfs" && std::find(loaded_.begin(), loaded_.end(), "cdfs_driver") != loaded_.end()));
}
int32_t Side::FindOnDisc(const std::string& path, DiscFile& out) { return DiscFiles_Find(*disc, path, out) ? 0 : E_NO_ENTRY; }

// Bytes of a file, from any place in it.
int32_t Side::ReadDisc(const Open& file, std::vector<uint8_t>& out)
{
    std::vector<uint8_t> sectors(64 * 2048);
    for (size_t done = 0; done < out.size();)
    {
        const uint64_t at = file.at + done, inside = at % 2048;
        const uint32_t some = (uint32_t)std::min<uint64_t>((inside + out.size() - done + 2047) / 2048, 64);
        if (!disc->read_data(file.sector + at / 2048, some, sectors.data()))
            return Miss("sectors from " + std::to_string(file.sector + at / 2048) + " on: the disc's image doesn't have them, or is damaged there"), E_IO;
        const size_t n = std::min<size_t>(out.size() - done, some * 2048u - inside);
        std::memcpy(out.data() + done, sectors.data() + inside, n);
        done += n;
    }
    return 0;
}

// Sectors into the memory of the main processor or of this side. `form`: how much of each one the program wants.
uint32_t Side::DiscToMemory(uint32_t sector, uint32_t count, uint32_t to, uint32_t form, bool here)
{
    const uint32_t size = form == 1 ? 2328 : form == 2 ? 2340 : form == 3 ? 2352 : 2048;
    if (!disc)
        return NO_DISC;
    if (form > 3)
        return Miss("sectors with subchannels from the drive"), UNKNOWN;
    if (count > MOST / size)
        return PARAMETER;
    std::vector<uint8_t> d(64 * 2352);
    for (uint32_t done = 0; done < count;)
    {
        const uint32_t some = form ? 1 : std::min(count - done, 64u), from = sector + done;
        bool good = from >= sector;
        if (form == 0)
            good = good && disc->read_data(from, some, d.data());
        else if (form == 1) // a sector of film or sound: without its head
            good = good && disc->read_mode2(from, d.data()), std::memmove(d.data(), d.data() + 8, size);
        else
            good = good && disc->read_raw(from, d.data()), std::memmove(d.data(), d.data() + 2352 - size, size);
        if (!good)
            return Miss("sectors from " + std::to_string(from) + " on: the disc's image doesn't have them, or is damaged there"), READ_ERROR;
        const uint32_t at = to + done * size, bytes = some * size;
        if (here && at < ram_.size() && bytes <= ram_.size() - at)
            std::memcpy(&ram_[at], d.data(), bytes);
        else if (here || !(write_main && write_main(at, d.data(), bytes)))
            return PARAMETER;
        done += some;
    }
    return OK;
}

// A film or a song that is read bit by bit. The console fills a store in the background; here every sector is there when it is asked for.
uint32_t Side::Stream(const Args& a)
{
    const uint32_t sector = U(a, 0), count = U(a, 1), order = U(a, 3);
    switch (order)
    {
    case 1: case 4: case 9: // begin at a sector, go to another one
        stream_at_ = sector, streams_ = order == 1 || streams_;
        return disc != nullptr;
    case 2: // so many of them: how many came, and above that the error
    {
        if (!streams_ || count > 0x7FFF)
            return 0;
        drive_error_ = DiscToMemory(stream_at_, count, U(a, 2), stream_form_, false);
        if (drive_error_)
            return drive_error_ << 16;
        stream_at_ += count;
        return count;
    }
    case 3:
        streams_ = false;
        return 1;
    case 5: // the store: its size in sectors, in how many parts, where
        streams_ = false, stream_store_ = sector;
        return 1;
    case 6:
        return streams_ ? stream_store_ : 0;
    case 7: case 8: // rest, go on
        return 1;
    }
    Miss("streams from the disc, order " + std::to_string(order));
    return 0;
}

bool Side::Drive(uint32_t service, uint32_t function, Args& a, uint32_t size)
{
    switch (service)
    {
    case S_DRIVE_BEGIN: // (the modules' versions: 0, as the ones in the console's ROM answer; the library then does without newer calls)
        for (uint32_t n = 0; n < 4; n++)
            Set(a, n, 0);
        return true;
    case S_DRIVE_READY: case S_DRIVE_READY2:
        Set(a, 0, disc ? READY : NOT_READY);
        return true;
    case S_DRIVE_SEARCH: // three forms, by their length: the file's description (32 bytes, the newer ones 36), its name, where the description goes
    {
        const uint32_t head = size >= 0x128 ? 36 : 32, to = U(a, head / 4 + 64);
        DiscFile f;
        const std::string path = Text(a, head, 256);
        if (!disc || FindOnDisc(path.substr(path.find(':') + 1), f) != 0)
            return Set(a, 0, 0), true;
        uint8_t d[36]{}; // (its date stays empty)
        const uint32_t sector = (uint32_t)f.sector, length = f.size;
        const std::string name = f.folder ? f.name : f.name + ";1";
        std::memcpy(d, &sector, 4), std::memcpy(d + 4, &length, 4), std::memcpy(d + 8, name.data(), std::min<size_t>(name.size(), 15));
        d[24] = f.folder ? 2 : 0;
        return Set(a, 0, write_main && write_main(to, d, head)), true;
    }
    case S_DRIVE_SYSTEM: return DriveSystem(function, a);
    }
    // The drive's own orders. The first three: sector, how many, where to, how (its third byte: the form), where the ends go, where the progress goes.
    switch (function)
    {
    case 1: case 2: case 0x0D:
    {
        const uint32_t pattern = U(a, 3) >> 16 & 0xFF, count = U(a, 1), ends = U(a, 4), progress = U(a, 5);
        const uint32_t form = function == 2 ? (pattern ? 4 : 3) : pattern < 3 ? pattern : 0;
        const bool nothing = function == 2 && !count; // (PS2SDK asks for no music at all to see how long the ends are)
        drive_error_ = nothing ? OK : DiscToMemory(U(a, 0), count, U(a, 2), form, function == 0x0D);
        // The ends that the console's transfers can't put in place, twice 16 bytes: none, everything is written at once.
        const uint8_t none[48]{};
        if (function != 0x0D && ends && write_main)
            write_main(ends, none, sizeof none);
        const uint32_t bytes = drive_error_ ? 0 : count * (form == 1 ? 2328 : form == 2 ? 2340 : 2048);
        if (function == 1 && progress && write_main)
            write_main(progress, &bytes, 4);
        return true;
    }
    case 5: case 6: case 7: case 8: // go to a sector, turn, stand still, rest
        drive_error_ = disc ? OK : NO_DISC, drive_stands_ = function == 7;
        return true;
    case 9:
        stream_form_ = U(a, 3) == 1 ? std::min(U(a, 4) >> 16 & 0xFF, 2u) : stream_form_;
        Set(a, 0, Stream(a));
        return true;
    case 0x0E:
        Set(a, 0, disc ? READY : NOT_READY);
        return true;
    case 0x0F: // up to 64 pieces, three words each: sector, how many, where to (its lowest bit: this side's memory); all ones end the list
    {
        const uint32_t form = std::min(U(a, 65 * 3) >> 16 & 0xFF, 2u), progress = U(a, 65 * 3 + 1);
        uint32_t bytes = 0;
        drive_error_ = OK;
        for (uint32_t n = 0; n < 64 && !drive_error_ && U(a, n * 3) != ~0u && U(a, n * 3 + 1) != ~0u && U(a, n * 3 + 2) != ~0u; n++)
        {
            drive_error_ = DiscToMemory(U(a, n * 3), U(a, n * 3 + 1), U(a, n * 3 + 2) & ~1u, form, U(a, n * 3 + 2) & 1);
            bytes += drive_error_ ? 0 : U(a, n * 3 + 1) * (form == 1 ? 2328 : form == 2 ? 2340 : 2048);
        }
        if (progress && write_main)
            write_main(progress, &bytes, 4);
        return true;
    }
    }
    drive_error_ = UNKNOWN;
    Set(a, 0, 0), Set(a, 1, 0);
    return false;
}

bool Side::DriveSystem(uint32_t function, Args& a)
{
    switch (function)
    {
    case 1: // the clock: Japan's time, in decimal digits
    {
        const std::array<uint8_t, 6> now = clock ? clock() : std::array<uint8_t, 6>{26, 12, 24, 12, 0, 0};
        const auto digits = [](uint8_t v) { return (uint8_t)(v / 10 << 4 | v % 10); };
        const uint8_t d[8] = {0, digits(now[5]), digits(now[4]), digits(now[3]), 0, digits(now[2]), digits(now[1]), digits(now[0])};
        Set(a, 0, 1), std::memcpy(&a[4], d, 8);
        return true;
    }
    case 3: // what kind of disc: a PlayStation 2 CD, one with music, a DVD
    {
        // (an .iso doesn't say which: what is longer than any CD is a DVD)
        const bool music = disc && std::any_of(disc->tracks().begin(), disc->tracks().end(), [](const DiscTrack& t) { return t.kind == DiscTrackKind::Audio; });
        const bool dvd = disc && (disc->medium() == DiscMedium::Dvd || (disc->medium() == DiscMedium::Data && disc->sectors() > 450000));
        Set(a, 0, !disc ? 0 : dvd ? 0x14 : music ? 0x13 : 0x12);
        return true;
    }
    case 4:
        Set(a, 0, drive_error_);
        return true;
    case 5: // the tray stays shut: 2 asks whether it was open since the last time
        Set(a, 0, 1), Set(a, 1, 0);
        return true;
    case 0x0C:
        Set(a, 0, disc && !drive_stands_ ? PAUSED : STOPPED);
        return true;
    case 0x16: case 0x22: // break off (nothing is under way), CD or DVD
        Set(a, 0, 1);
        return true;
    }
    Set(a, 0, 0), Set(a, 1, 0);
    return false;
}
} // namespace iop
