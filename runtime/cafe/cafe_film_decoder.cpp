// SPDX-License-Identifier: GPL-3.0-or-later
// Stands in for a decoder of films, which RecompArch doesn't have: a black picture for every piece, as large as the game said.
#include "cafe_film_decoder.h"

namespace cafe
{
struct FilmDecoder::Inside { FilmFormat format; };

const char* WhyNoFilms() { return "RecompArch can't show the films of Wii U games yet. The picture stays black until this one is over; the game goes on after it."; }
bool FilmFormatOf(const uint8_t*, size_t, const FilmFormat& asked, FilmFormat& format)
{
    format = asked;
    return asked.width && asked.height;
}
FilmDecoder::FilmDecoder(bool, const FilmFormat& asked) : m(std::make_unique<Inside>(Inside{ asked })) {}
FilmDecoder::~FilmDecoder() = default;
bool FilmDecoder::Decode(const uint8_t*, size_t, uint32_t number, std::vector<FilmPicture>& out)
{
    if (!m->format.width) return false;
    const size_t points = (size_t)m->format.ShownWidth() * m->format.ShownHeight();
    out.push_back({ m->format, number, std::vector<uint8_t>(points, 16), std::vector<uint8_t>(points / 2, 128) });       // (black, as television counts it)
    return true;
}
void FilmDecoder::Flush(std::vector<FilmPicture>&) {}
}
