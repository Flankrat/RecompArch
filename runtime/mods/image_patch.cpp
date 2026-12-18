// SPDX-License-Identifier: GPL-2.0-or-later
#include "image_patch.h"
#include "../install/install.h"
#include "../log.h"
#include "file_map.h"
#include "patch_apply.h"

#include <cmath>
#include <format>
#include <fstream>
#include <iterator>
#include <new>

namespace fs = std::filesystem;

namespace
{
constexpr uint64_t kGiB = 1ull << 30;

bool ReadAll(const fs::path& p, std::vector<uint8_t>& out)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

bool WriteAll(const fs::path& p, const std::vector<uint8_t>& data)
{
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::binary);
    f.write((const char*)data.data(), (std::streamsize)data.size());
    return (bool)f;
}

std::string Utf8(const fs::path& p)
{
    auto u = p.u8string();
    return std::string(u.begin(), u.end());
}

// "11.9" for a size in GB, one decimal
std::string Gb(uint64_t bytes) { return std::format("{:.1f}", (double)bytes / (double)kGiB); }

void Say(const ImagePatchStatus& status, const std::string& text)
{
    LOG_INFO("mods: {}", text);
    if (status) status(text);
}

// One pass over the jobs, in memory or through files. outOfMemory: an in-memory pass ran
// out (the caller tries again through files).
ImagePatchResult Convert(const fs::path& image, const fs::path& installDir, const fs::path& workDir,
                         const std::vector<ImagePatchJob>& jobs, std::atomic<bool>* cancel,
                         const ImagePatchStatus& status, bool disk, bool& outOfMemory)
{
    ImagePatchResult res;
    res.why.assign(jobs.size(), "");
    outOfMemory = false;
    auto failAll = [&](const std::string& why) {
        for (auto& w : res.why) w = why;
        return res;
    };
    uint64_t size = Install_DiscSize(image);
    if (!size) return failAll("cannot read your disc image");
    std::error_code ec;

    // the source: in memory, or mapped (the image itself when it is a plain ISO, else a
    // plain copy written to a temporary file)
    std::vector<uint8_t> isoMem;
    FileMap isoMap;
    const uint8_t* src = nullptr;
    std::string error;
    if (disk)
    {
        fs::create_directories(workDir, ec);
        if (Install_IsPlainIso(image))
        {
            if (!isoMap.OpenRead(image, error)) return failAll("cannot read your disc image: " + error);
        }
        else
        {
            Say(status, "Reading the disc image into a temporary file...");
            if (!isoMap.Create(workDir / "source.iso", size, error)) return failAll(error);
            if (!Install_ReadIsoInto(image, isoMap.Data(), size, error, cancel))
                return failAll("cannot read your disc image: " + error);
        }
        src = isoMap.data();
    }
    else
    {
        Say(status, "Reading the disc image...");
        // Install_ReadIso sets outOfMemory itself (true only when the image's buffer could not
        // be allocated), so the caller's second pass through files no longer hangs on its text
        if (!Install_ReadIso(image, isoMem, error, cancel, &outOfMemory))
            return failAll("cannot read your disc image: " + error);
        src = isoMem.data();
    }

    std::vector<uint8_t> dol, patch, outMem;
    ReadAll(installDir / "sys" / "main.dol", dol);
    for (size_t i = 0; i < jobs.size(); i++)
    {
        std::string name = Utf8(jobs[i].patch.filename());
        PatchFormat fmt = Patch_FormatOf(name);
        if (!ReadAll(jobs[i].patch, patch))
        {
            res.why[i] = "cannot read the patch";
            continue;
        }
        try
        {
            // the patched image: a vector, or a temporary file (deleted when closed)
            PatchVectorOutput vecOut(outMem);
            FileMap fileOut;
            PatchOutput* out = &vecOut;
            if (disk)
            {
                if (!fileOut.Create(workDir / "patched.iso", 0, error))
                {
                    res.why[i] = error;
                    continue;
                }
                out = &fileOut;
            }
            // for the image: the files of the patched image that differ from the install
            auto forImage = [&](std::string& err) {
                Say(status, std::format("Applying {}{}...", name, disk ? " (through files on disk: slower)" : ""));
                if (!Patch_Apply(fmt, patch, src, size, *out, err)) return false;
                Say(status, "Comparing the patched image with the installed game...");
                std::vector<std::string> changed;
                if (!Install_DiffIso(out->Data(), out->Size(), installDir, jobs[i].outDir, changed, err, cancel))
                    return true;   // err says why
                if (changed.empty()) err = "the patched image has the same game files as yours";
                else LOG_INFO("mods: {} changes {} game files", name, changed.size());
                return true;
            };
            // for the program alone (an unnamed main.dol patch): the patched main.dol
            auto forDol = [&](std::string& err) {
                std::vector<uint8_t> newDol;
                if (dol.empty() || !Patch_Apply(fmt, patch, dol, newDol, err) || newDol == dol) return false;
                if (!WriteAll(jobs[i].outDir / "sys" / "main.dol", newDol)) err = "cannot write the patched main.dol";
                else LOG_INFO("mods: {} is a patch for main.dol", name);
                return true;
            };
            // IPS has no checksums and reaches only the first 16 MB: an unnamed one is far
            // more likely main.dol's, so that is tried first; the other formats refuse a
            // wrong file. Each says whether the patch applied; its string is then "" or what
            // went wrong after that, else why it didn't apply.
            bool ips = fmt == PatchFormat::Ips;
            std::string first, second;
            if (ips ? forDol(first) : forImage(first))
                res.why[i] = first;
            else if (ips ? forImage(second) : forDol(second))
                res.why[i] = second;
            else
                res.why[i] = !first.empty() ? first : !second.empty() ? second : "it doesn't fit your disc image";
            outMem.clear();
            outMem.shrink_to_fit();   // an image's worth of memory
            if (!disk && res.why[i] == kPatchNoRoom) outOfMemory = true;
        }
        catch (const std::bad_alloc&)
        {
            outMem.clear();
            outMem.shrink_to_fit();
            res.why[i] = kPatchNoRoom;
            if (!disk) outOfMemory = true;
        }
        catch (const std::exception& e)
        {
            res.why[i] = std::string("it could not be applied: ") + e.what();
        }
    }
    return res;
}
}   // namespace

fs::path ImagePatch_SourceImage(const fs::path& installDir) { return Install_SourceImage(installDir); }

std::string ImagePatch_SetSourceImage(const fs::path& installDir, const fs::path& image, const std::string& gameId)
{
    std::string id = Install_GameId(image);
    if (id.empty()) return "That file is not a disc image the program can read.";
    if (id != gameId) return std::format("That disc image is {}, not the installed game ({}).", id, gameId);
    if (!Install_SetSourceImage(installDir, image)) return "Cannot write to the game's install folder.";
    LOG_INFO("mods: disc image for whole-image patches: {}", Utf8(image));
    return {};
}

bool ImagePatch_UseDisk(uint64_t discSize, uint64_t totalMemory)
{
    // a "12 GB" PC reports a little less (memory the hardware reserves), so the line is 11.5
    if (totalMemory < kGiB * 23 / 2) return true;
    // the image, the patched copy and xdelta's room to spare: 2.25 images, which must leave
    // a quarter of the memory for the system and everything else
    return discSize * 9 / 4 > totalMemory / 4 * 3;
}

ImagePatchResult ImagePatch_Convert(const fs::path& image, const fs::path& installDir, const fs::path& workDir,
                                    const std::vector<ImagePatchJob>& jobs, std::atomic<bool>* cancel,
                                    const ImagePatchStatus& status, ImagePatchMemory memory)
{
    uint64_t ram = FileMap_TotalMemory(), size = Install_DiscSize(image);
    bool disk = memory == ImagePatchMemory::Disk ||
                (memory == ImagePatchMemory::Auto && ImagePatch_UseDisk(size, ram));
    // disk space it takes: the patched copy (with xdelta's room) and, for an image that
    // isn't a plain ISO, a plain copy of it
    uint64_t space = size + size / 4 + (Install_IsPlainIso(image) ? 0 : size);
    auto slowNote = [&](const char* why) {
        return std::format("This PC has {} GB of memory, {}, so the disc image was patched through temporary files "
                           "on disk instead (slower; about {} GB of free disk space for a moment).",
                           ram ? Gb(ram) : std::string("an unknown amount of"), why, Gb(space));
    };
    LOG_INFO("mods: {} whole-image patch(es) for {} ({} GB image, {} GB of memory): {}", jobs.size(), Utf8(image),
             Gb(size), Gb(ram), disk ? "through files" : "in memory");
    if (disk)
        Say(status, std::format("This PC has less memory than patching the {} GB image in memory needs: it is "
                                "patched through temporary files on disk instead, which is slower...",
                                Gb(size)));
    bool outOfMemory = false;
    ImagePatchResult res = Convert(image, installDir, workDir, jobs, cancel, status, disk, outOfMemory);
    if (!disk && outOfMemory && !(cancel && *cancel))
    {
        // memory ran out after all (other programs use a lot of it): again, through files
        // (whatever the first pass wrote is the same files, written over)
        Say(status, "Not enough free memory: patching again through temporary files on disk, which is slower...");
        res = Convert(image, installDir, workDir, jobs, cancel, status, true, outOfMemory);
        res.note = slowNote("not enough of it free");
    }
    else if (disk && memory == ImagePatchMemory::Auto)
        res.note = slowNote(ram < kGiB * 23 / 2 ? "less than 12 GB" : "too little for this image");
    std::error_code ec;
    fs::remove_all(workDir, ec);   // its temporary files (closed, and deleted on close already)
    return res;
}
