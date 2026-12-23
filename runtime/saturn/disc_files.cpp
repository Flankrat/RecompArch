// SPDX-License-Identifier: GPL-3.0-or-later
// A player's disc image as the console's drive wants it (disc.h, OpenDiscFile), on top of the reader all disc consoles
// share (runtime/disc). Only in builds that have that reader (cmake/saturn.cmake).
#include "disc.h"

#ifdef SATURN_HAS_DISC_READER
#include "disc/disc_image.h"
#endif

namespace saturn {

#ifdef SATURN_HAS_DISC_READER
namespace {
class File final : public DiscImage
{
public:
    explicit File(std::unique_ptr<DiscSource> s) : source(std::move(s))
    {
        for (const ::DiscTrack& t : source->tracks()) list.push_back({ t.kind != DiscTrackKind::Audio, int32_t(t.start), t.pregap });
    }
    const std::vector<DiscTrack>& tracks() const override { return list; }
    uint32_t sectors() const override { return uint32_t(source->sectors()); }
    bool read_raw(uint32_t sector, uint8_t out[2352]) override { return source->read_raw(sector, out); }
    bool read_data(uint32_t sector, uint8_t out[2048]) override { return source->read_data(sector, 1, out); }

private:
    std::unique_ptr<DiscSource> source;
    std::vector<DiscTrack> list;
};
}

std::shared_ptr<DiscImage> OpenDiscFile(const std::filesystem::path& path, std::string& error)
{
    std::unique_ptr<DiscSource> source = DiscImage_Open(path, &error);
    if (!source) return nullptr;
    if (source->medium() == DiscMedium::GdRom || source->medium() == DiscMedium::Dvd || source->sectors() > 500000)
    {
        error = "this is not a CD, so not a Saturn disc";
        return nullptr;
    }
    return std::make_shared<File>(std::move(source));
}
#else
std::shared_ptr<DiscImage> OpenDiscFile(const std::filesystem::path&, std::string& error)
{
    error = "this version of RecompArch can't read disc images for the Saturn yet";
    return nullptr;
}
#endif

} // namespace saturn
