// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// H.264 video into pictures, by the decoder the player's own system has. RecompArch ships none: the format is patented (in the
// United States until about the end of 2027), and the makers of these systems have licensed theirs.
// Windows: Media Foundation (win32/film_codec.cpp; the N editions have it only with the Media Feature Pack). Android: MediaCodec
// (android/film_codec.cpp). Linux: the FFmpeg the system has installed (linux/film_codec.cpp).
// Any thread, but one at a time for each FilmCodec.
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>

// One picture, only valid during the call that shows it. 8 bits a point; the colour has half as many columns and rows.
struct FilmPlanes
{
    const uint8_t* y = nullptr;
    const uint8_t* u = nullptr;
    const uint8_t* v = nullptr;
    size_t yRow = 0, uvRow = 0;      // bytes from one row to the next
    size_t uvStep = 1;               // bytes from one u to the next: 1, or 2 when u and v take turns
    uint32_t width = 0, height = 0;  // as stored (whole blocks of 16), or already without what the stream crops away
    uint32_t number = 0;             // of the piece it came with
};
using FilmShow = std::function<void(const FilmPlanes&)>;

class FilmCodec
{
public:
    virtual ~FilmCodec() = default;
    // One piece of the stream, with start marks: the parts of one picture, with its parameter sets the first time.
    // Shows what is ready, in the order of showing. picture: the piece holds one (else only sets and the like).
    // False: something in it could not be read.
    virtual bool Decode(const uint8_t* stream, size_t size, uint32_t number, bool picture, const FilmShow& show) = 0;
    // Shows all it still holds back. Nothing can be decoded with it afterwards.
    virtual void Drain(const FilmShow& show) = 0;
    // It failed for good: only a new one can go on
    virtual bool Broken() const { return false; }
};

// Null when this system can decode, else a sentence for the player: what is missing and how to get it. The first call loads the
// decoder, which can take long on a full computer: better before a game runs than in the middle of it
const char* FilmCodec_WhyNone();
// Whether it shows pictures in the order they are stored when the stream says that none is held back, whatever order they are
// meant to be shown in. (FFmpeg drops those that come too late then: it has to be left to bring them into order.)
bool FilmCodec_InStreamOrder();
// heldBack: how many pictures the stream may hold back to bring them into order. Null: it can't be done
std::unique_ptr<FilmCodec> FilmCodec_Open(uint32_t width, uint32_t height, uint32_t heldBack);
