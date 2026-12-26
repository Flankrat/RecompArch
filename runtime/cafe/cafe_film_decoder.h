// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The pictures of a film, on any thread of the PC. Nothing here knows the console (cafe_films.cpp does).
// The work is the system's own decoder's (platform/film_codec.h). Where there is none, a film is a black picture for every piece
// of it, so that a game goes on after it.
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace cafe
{
// What a film's pictures are like
struct FilmFormat
{
    uint32_t width = 0, height = 0;                              // as they are stored: whole blocks of 16
    bool cropped = false;
    uint32_t left = 0, right = 0, top = 0, bottom = 0;           // not shown, as the stream counts: two points each (top and
                                                                 // bottom: four when it may hold half pictures)
    bool halves = false;
    bool Differs(const FilmFormat& o) const { return width != o.width || height != o.height || left != o.left || right != o.right || top != o.top || bottom != o.bottom; }
    uint32_t ShownWidth() const { return width - 2 * (left + right); }
    uint32_t ShownHeight() const { return height - (halves ? 4 : 2) * (top + bottom); }
};
// What a film's pictures are like. asked: what the game said when it asked how much memory such a film needs. False: can't be said
bool FilmFormatOf(const uint8_t* stream, size_t size, const FilmFormat& asked, FilmFormat& format);
// Null when films are decoded, else what the player is told about it
const char* WhyNoFilms();
// What the stream itself says (its first sequence parameter set). False: there is none, or it is damaged or of a kind the console can't play either.
bool FindFilmFormat(const uint8_t* stream, size_t size, FilmFormat& format);

// The set `s` (its kind first, no start mark) as FilmDecoder hands it to the system's decoder. False: it can't be read. For the tests
bool SetForDecoder(const uint8_t* s, size_t size, bool inShownOrder, std::vector<uint8_t>& to, uint32_t& heldBack);

struct FilmPicture
{
    FilmFormat format;
    uint32_t number = 0;                                         // of the piece of the stream it came with
    std::vector<uint8_t> brightness, colour;                     // the shown part: rows of ShownWidth, colour (u, v) half as many rows
};
class FilmDecoder
{
public:
    // inShownOrder: else each picture at once, in the order of the stream. asked: as above
    FilmDecoder(bool inShownOrder, const FilmFormat& asked);
    ~FilmDecoder();
    // Pictures that are ready are added to `out`. False: a part of the stream could not be read.
    bool Decode(const uint8_t* stream, size_t size, uint32_t number, std::vector<FilmPicture>& out);
    void Flush(std::vector<FilmPicture>& out);                   // those it still holds back
private:
    struct Inside;
    std::unique_ptr<Inside> m;
};
}
