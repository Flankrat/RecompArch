// SPDX-License-Identifier: GPL-3.0-or-later
// The console's h264 library: films a game plays from its files. The game hands over the stream piece by piece and is called
// back with each picture, written into memory it gave. The numbers the game sees (sizes of memory, answers, how many pictures
// are held back, the layout of the callback's data) are as in Cemu (H264Dec.cpp); written new. The pictures themselves: cafe_film_decoder.h.
#include <algorithm>
#include <bit>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <utility>

#include "cafe_film_decoder.h"
#include "cafe_life.h"
#include "cafe_loader.h"
#include "cafe_threads.h"
#include "common/PPCCallback.h"

namespace cafe
{
namespace
{
constexpr uint32 kFine = 0, kBadStream = 0x01000000, kBadParameter = 0x01010000;
constexpr uint32 kPicture = 0x80 | 100, kPictureResult = 100;        // what Execute answers, and each picture says
constexpr uint64 kEachPiece = Espresso::CORE_CLOCK / 1000 * 3;       // 3 ms of the console's time, whatever the PC needs
constexpr size_t kHeldBack = 5;                                      // pictures, unless the game wants each at once
constexpr size_t kMostWaiting = 64;                                  // pieces no picture ever came for are forgotten then

// What lies in the memory the game sets aside for a film (as much as MemoryRequirement says; we need little of it)
struct GameFilm
{
    uint32be session;
    MEMPTR<uint8> stream;
    uint32be size;
    uint64be time;                   // (a double, as the game gave it)
    MEMPTR<void> tell;               // the game's function for a picture
    uint32be user;
    uint8be atOnce, begun, waitsForWhole;
};
struct Piece { uint64 time; MEMPTR<uint8> image; };
struct Session
{
    std::unique_ptr<FilmDecoder> decoder;                            // only the works' thread
    std::vector<FilmPicture> made;                                   // by it, for the guest thread that waits meanwhile
    std::deque<FilmPicture> ready;
    std::map<uint32, Piece> pieces;                                  // handed in, their picture not handed out yet
    uint32 next = 1;
    bool said = false;                                               // in the log, what it is
};
std::mutex s_lock;                   // for the list. (One film is one guest thread's at a time)
std::map<uint32, std::shared_ptr<Session>> s_sessions;
uint32 s_nextSession = 1;
FilmFormat s_asked;                  // the last film the game asked about (under s_lock)
bool s_told;                         // that there are no films

std::shared_ptr<Session> Find(const GameFilm* film)
{
    std::lock_guard lock(s_lock);
    const auto it = film ? s_sessions.find(film->session) : s_sessions.end();
    return it == s_sessions.end() ? nullptr : it->second;
}

struct PictureData                   // for the game's function
{
    /* +0x00 */ uint32be result, unused04;
    /* +0x08 */ uint64be time;
    /* +0x10 */ uint32be width, height, bytesPerRow;
    /* +0x1C */ uint32be cropped, top, bottom, left, right;
    /* +0x30 */ uint32be aspect[5];
    /* +0x44 */ MEMPTR<uint8> image;
    /* +0x48 */ uint32be hasMore, more, unused50[10];
};
static_assert(sizeof(PictureData) == 0x78);
struct PictureList
{
    uint32be count;
    MEMPTR<MEMPTR<PictureData>> pictures;
    uint32be user;
};

// Writes the picture where the game wants it, whole blocks of 16 wide and high, and calls the game
void HandOut(GameFilm* film, const FilmPicture& picture, const Piece& piece)
{
    const FilmFormat& f = picture.format;
    const uint32 row = (f.width + 0xFF) & ~0xFFu, wide = f.ShownWidth(), high = f.ShownHeight();
    const auto put = [&](uint8* to, const std::vector<uint8_t>& from, uint32 left, uint32 top, uint32 shown, uint32 rows) {
        // (what is cropped away repeats the last line shown: a game that draws a little too much shows no green edge)
        for (uint32 y = 0; y < rows; y++)
        {
            const uint32 line = y < top ? 0 : std::min(y - top, shown - 1);
            memcpy(to + (size_t)y * row + left, &from[(size_t)line * wide], wide);
        }
    };
    if (uint8* image = piece.image.GetPtr())
    {
        const uint32 left = 2 * f.left, top = (f.halves ? 4 : 2) * f.top;
        put(image, picture.brightness, left, top, high, f.height);
        put(image + (size_t)row * f.height, picture.colour, left, top / 2, high / 2, f.height / 2);
    }
    if (!film->tell) return;
    StackAllocator<PictureData> dataOnStack;
    StackAllocator<MEMPTR<PictureData>, 2> pointersOnStack;
    StackAllocator<PictureList> listOnStack;
    PictureData* data = dataOnStack.GetPointer();
    memset((void*)data, 0, sizeof *data);
    data->result = kPictureResult;
    data->time = piece.time;
    data->width = f.width;
    data->height = f.height;
    data->bytesPerRow = row;
    data->cropped = f.cropped;
    data->top = f.top;
    data->bottom = f.bottom;
    data->left = f.left;
    data->right = f.right;
    data->image = piece.image;
    pointersOnStack.GetPointer()[0] = data;
    PictureList* list = listOnStack.GetPointer();
    list->count = 1;
    list->pictures = pointersOnStack.GetPointer();
    list->user = film->user;
    PPCCoreCallback(film->tell.GetMPTR(), list);
}
void HandOutUntil(GameFilm* film, Session& session, size_t held)
{
    while (!session.ready.empty() && session.pieces.size() > held)
    {
        const FilmPicture picture = std::move(session.ready.front());
        session.ready.pop_front();
        const auto it = session.pieces.find(picture.number);
        if (it == session.pieces.end()) continue;
        const Piece piece = it->second;
        session.pieces.erase(it);
        HandOut(film, picture, piece);
    }
}

// How much memory a film of that level needs, in KB
uint32 MemoryForLevel(uint32 level)
{
    static const struct { uint32 upTo, size; } kLevels[] = {
        { 0x0A, 0x18C }, { 0x0B, 0x384 }, { 0x14, 0x948 }, { 0x15, 0x1290 }, { 0x1E, 0x1FA4 }, { 0x1F, 0x4650 },
        { 0x20, 0x5000 }, { 0x29, 0x8000 }, { 0x2A, 0x8800 }, { 0x32, 0x1AF40 }, { 0x33, 0x2D000 },
    };
    for (const auto& one : kLevels)
        if (level <= one.upTo) return one.size;
    return 0x2D000;
}
uint32 H264DECMemoryRequirement(uint32 profile, uint32 level, uint32 width, uint32 height, uint32be* size)
{
    if (width < 32 || height < 32 || width > 2800 || height > 1408 || !size || level >= 52 || (profile != 66 && profile != 77 && profile != 100)) return kBadParameter;
    *size = MemoryForLevel(level) * 1024 + 0x447;
    // (kept as films are: whole blocks of 16, and what is over is cropped away)
    std::lock_guard lock(s_lock);
    s_asked = {};
    s_asked.width = (width + 15) & ~15u;
    s_asked.height = (height + 15) & ~15u;
    s_asked.right = (s_asked.width - width) / 2;
    s_asked.bottom = (s_asked.height - height) / 2;
    s_asked.cropped = s_asked.right || s_asked.bottom;
    return kFine;
}
uint32 H264DECCheckMemSegmentation() { return kFine; }

// The first part of the stream whose kind (its number, 5 bits, and the two bits of its rank) is wanted. The console counts from the zero before the mark.
template <class Wanted>
uint32 FindPart(const uint8* s, uint32 size, uint32be* offset, Wanted wanted)
{
    if (!s || size < 4 || !offset) return kBadParameter;
    for (uint32 i = 0; i + 4 < size; i++)
        if (!s[i] && !s[i + 1] && s[i + 2] == 1 && wanted(s[i + 3] & 0x9F))
        {
            *offset = i ? i - 1 : 0;
            return kFine;
        }
    return kBadStream;
}
uint32 H264DECFindDecstartpoint(const uint8* s, uint32 size, uint32be* offset) { return FindPart(s, size, offset, [](int kind) { return kind == 7; }); }
uint32 H264DECFindIdrpoint(const uint8* s, uint32 size, uint32be* offset) { return FindPart(s, size, offset, [](int kind) { return kind == 5 || kind == 7 || kind == 8; }); }
uint32 H264DECGetImageSize(const uint8* s, sint32 size, sint32 offset, uint32be* width, uint32be* height)
{
    if (!s || size < 4 || offset < 0 || !width || !height || offset + 4 >= size) return kBadParameter;
    // (the offset may lie on the mark's last byte: its zeros are looked for before it)
    const sint32 from = std::max(offset - 2, 0);
    FilmFormat format;
    std::lock_guard lock(s_lock);
    if (!FilmFormatOf(s + from, (size_t)(size - from), s_asked, format)) return kBadStream;
    *width = format.width;
    *height = format.height;
    return kFine;
}
// How long the next picture's part of the stream is: up to the mark after its last slice
uint32 H264DECCheckDecunitLength(void*, const uint8* s, uint32 size, uint32 offset, uint32be* length)
{
    if (!s || !length || size < 4 || offset >= size) return kBadParameter;
    s += offset;
    size -= offset;
    bool slices = false;
    for (uint32 i = 0; i + 4 < size; i++)
    {
        if (s[i] || s[i + 1] || s[i + 2] != 1) continue;
        const uint32 kind = s[i + 3] & 0x1F;
        const bool slice = kind == 1 || kind == 5, first = s[i + 4] & 0x80;       // (a picture's first slice begins with block 0, written as a 1)
        if (slices && (!slice || first))
        {
            *length = i && !s[i - 1] ? i - 1 : i;
            return kFine;
        }
        slices |= slice;
        i += 2;
    }
    return kBadStream;
}

uint32 H264DECInitParam(uint32, GameFilm* film)
{
    memset((void*)film, 0, sizeof *film);
    return kFine;
}
uint32 H264DECSetParam_FPTR_OUTPUT(GameFilm* film, void* function) { film->tell = function; return kFine; }
uint32 H264DECSetParam_OUTPUT_PER_FRAME(GameFilm* film, uint32 on) { film->atOnce = on != 0; return kFine; }
uint32 H264DECSetParam_USER_MEMORY(GameFilm* film, uint32be* value) { film->user = *value; return kFine; }
uint32 H264DECSetParam(GameFilm* film, uint32 which, void* value)
{
    if (which == 1) film->tell = value;
    else if (which == 0x70000001) film->user = MEMPTR<void>(value).GetMPTR();
    else if (which == 0x20000002) film->atOnce = *(uint8*)value != 0;
    else if (which != 0x20000030) LOG_WARN("a film's setting {:X} is not known", which);       // (that one: Mario Kart 8 sets it; its meaning isn't known either)
    return kFine;
}
uint32 H264DECOpen(GameFilm* film)
{
    std::lock_guard lock(s_lock);
    film->session = s_nextSession;
    s_sessions[s_nextSession++] = std::make_shared<Session>();
    return kFine;
}
uint32 H264DECClose(GameFilm* film)
{
    std::lock_guard lock(s_lock);
    if (film) s_sessions.erase(film->session);
    return kFine;
}
void TellWhyNot()
{
    if (WhyNoFilms() && !std::exchange(s_told, true)) TellPlayer("The game plays a film", WhyNoFilms());
}
uint32 H264DECBegin(GameFilm* film)
{
    const auto session = Find(film);
    if (!session) return kBadParameter;
    // (begun again, somewhere else in the stream: up to the next whole picture nothing can be shown)
    film->waitsForWhole = film->begun;
    film->begun = 1;
    {
        std::lock_guard lock(s_lock);
        if (!session->decoder) session->decoder = std::make_unique<FilmDecoder>(!film->atOnce, s_asked);
    }
    TellWhyNot();
    return kFine;
}
uint32 H264DECSetBitstream(GameFilm* film, uint8* stream, uint32 size, double time)
{
    film->stream = stream;
    film->size = size;
    film->time = std::bit_cast<uint64>(time);
    return kFine;
}
bool BeginsWhole(const uint8* s, uint32 size)
{
    for (uint32 i = 0; i + 4 < size; i++)
        if (!s[i] && !s[i + 1] && s[i + 2] == 1)
            if (const int kind = s[i + 3] & 0x1F; kind == 5 || kind == 1) return kind == 5;
    return false;
}
uint32 H264DECExecute(GameFilm* film, uint8* image)
{
    const auto session = Find(film);
    if (!session || !session->decoder || !film->stream) return kBadParameter;
    if (film->waitsForWhole)
    {
        if (!BeginsWhole(film->stream.GetPtr(), film->size)) return 0x400;
        film->waitsForWhole = 0;
    }
    const uint32 number = session->next++;
    session->pieces[number] = { film->time, MEMPTR<uint8>(image) };
    if (session->pieces.size() > kMostWaiting) session->pieces.erase(session->pieces.begin());
    // (a copy: the memory is the game's, and another of its threads may already read the next piece into it)
    const std::vector<uint8> bytes(film->stream.GetPtr(), film->stream.GetPtr() + film->size);
    bool fine = false;
    HostWork(kEachPiece, [&] { fine = session->decoder->Decode(bytes.data(), bytes.size(), number, session->made); });
    TellWhyNot();                                                // (it may only show now that the decoder can't)
    if (!fine) LOG_WARN("a piece of a film could not be read ({} bytes)", bytes.size());
    if (!session->made.empty() && !std::exchange(session->said, true))
        LOG_INFO("a film: {} x {}{}{}", session->made[0].format.ShownWidth(), session->made[0].format.ShownHeight(), film->atOnce ? ", each picture at once" : "", WhyNoFilms() ? ", black" : "");
    for (FilmPicture& picture : session->made) session->ready.push_back(std::move(picture));
    session->made.clear();
    HandOutUntil(film, *session, film->atOnce ? 0 : kHeldBack);
    return kPicture;
}
uint32 H264DECFlush(GameFilm* film)
{
    const auto session = Find(film);
    if (!session || !session->decoder) return kFine;
    HostWork(kEachPiece, [&] { session->decoder->Flush(session->made); });
    for (FilmPicture& picture : session->made) session->ready.push_back(std::move(picture));
    session->made.clear();
    HandOutUntil(film, *session, 0);
    session->pieces.clear();
    session->ready.clear();
    return kFine;
}
}

void ForgetFilms()
{
    std::lock_guard lock(s_lock);
    s_sessions.clear();
    s_asked = {};
    s_told = false;
}
void InitializeFilms()
{
    ForgetFilms();
    cafeExportRegister("h264", H264DECMemoryRequirement, 0);
    cafeExportRegister("h264", H264DECCheckMemSegmentation, 0);
    cafeExportRegister("h264", H264DECFindDecstartpoint, 0);
    cafeExportRegister("h264", H264DECFindIdrpoint, 0);
    cafeExportRegister("h264", H264DECGetImageSize, 0);
    cafeExportRegister("h264", H264DECCheckDecunitLength, 0);
    cafeExportRegister("h264", H264DECInitParam, 0);
    cafeExportRegister("h264", H264DECSetParam_FPTR_OUTPUT, 0);
    cafeExportRegister("h264", H264DECSetParam_OUTPUT_PER_FRAME, 0);
    cafeExportRegister("h264", H264DECSetParam_USER_MEMORY, 0);
    cafeExportRegister("h264", H264DECSetParam, 0);
    cafeExportRegister("h264", H264DECOpen, 0);
    cafeExportRegister("h264", H264DECClose, 0);
    cafeExportRegister("h264", H264DECBegin, 0);
    cafeExportRegister("h264", H264DECSetBitstream, 0);
    cafeExportRegister("h264", H264DECExecute, 0);
    cafeExportRegister("h264", H264DECFlush, 0);
    cafeExportRegisterFunc(H264DECFlush, "h264", "H264DECEnd", 0);
}
}
