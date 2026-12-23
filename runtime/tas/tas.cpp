// SPDX-License-Identifier: GPL-3.0-or-later
// Script player for --tas runs. The whole script is read and checked when it is loaded; while the
// game runs, controller polls advance it, presented frames take pictures and telemetry rows, and
// disc reads are recorded for `file` conditions.
#include "tas.h"
#include "../cpu/cpu.h"
#include "../cpu/game_dll.h"
#include "../cpu/ppc_context.h"
#include "../game_addrs.h"
#include "../gecko/gecko.h"
#include "../input/gamepad.h"
#include "../kernel/memory.h"
#include "../log.h"
#include "../platform/platform.h"
#include "../platform/utf8_path.h"
#include <atomic>
#include <cctype>
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <string_view>
#include <vector>
#ifdef _WIN32
#include <share.h>
#endif

namespace
{
// Every game address name of the build, in the order of g_gameAddrs (null-terminated).
const char* const kTasGameAddrNameOrder[] = {
#define GAME_ADDR_NAME(name) #name,
#include "game_addr_names.inc"
#undef GAME_ADDR_NAME
    nullptr,
};

constexpr int kTasStepsPerPoll = 10000;
constexpr int kTasDeepestInclude = 9;
constexpr double kTasTapRelease = 0.1;
constexpr double kTasDefaultTapLength = 0.1;
constexpr double kTasDefaultMashPeriod = 0.2;
constexpr double kTasUntilMashPeriod = 0.2;
constexpr double kTasDefaultUntilLimit = 60.0;
constexpr unsigned kTasCsvFlushEvery = 60;

// One player's share of what a command (or the background) presses.
struct TasFeedPart
{
    uint16_t held = 0;
    bool analogTouched = false;
    float axes[6] = { 0, 0, 0, 0, 0, 0 };   // LT LX LY RT RX RY
    float pointer[2] = { -1.0f, -1.0f };    // x, y; below 0 leaves the pad alone
};

enum class TasMemKind : uint8_t { F32, S16, S32, S8, U16, U32, U8 };
enum class TasRelation : uint8_t { Never, Eq, Ge, Gt, Le, Lt, Ne };

struct TasGuestTest
{
    bool onDiscReads = false;
    std::string needle;        // disc-read form
    TasMemKind width = TasMemKind::U8;
    std::string addressText;
    TasRelation relation = TasRelation::Never;
    double threshold = 0;
};

enum class TasActionKind : uint8_t
{
    Assert, AwaitTrue, CallSnap, Exit, HoldFor, LoopClose, LoopOpen, MarkReads, MemDump,
    Note, PauseFor, PulseFor, SetBackdrop, Snapshot, TapFor, Toggle,
};

struct TasAction
{
    TasActionKind kind = TasActionKind::Note;
    int srcLine = 0;
    double span = 0;           // duration
    double cadence = 0;        // mash period
    double limit = kTasDefaultUntilLimit;
    TasFeedPart feed[2];       // players 1 and 2
    std::vector<TasGuestTest> tests;
    std::string label;         // log text, NAME, option id, check message
    bool labelGiven = false;
    bool flag = false;         // option on/off
    int number = 0;            // repeat count, quit code
};

struct TasCsvColumn
{
    std::string title;
    TasMemKind width = TasMemKind::U8;
    std::string addressText;
};

struct TasRunState
{
    std::vector<TasAction> actions;
    std::vector<size_t> loopReturn;    // per action: where a closing `end` jumps back to
    std::vector<TasCsvColumn> columns;
    std::atomic<bool> live{ false };
    std::atomic<int> padCount{ 1 };
    std::filesystem::path outRoot;
    bool outChosen = false;

    // guest (poll) thread
    size_t cursor = 0;
    bool entered = false;
    double enteredAt = 0;
    std::vector<int> loopCounters;
    TasFeedPart backdrop[2];
    GamepadState secondPad;
    double callsSince = 0;

    // shared with the render and disc threads
    std::mutex shareLock;
    std::optional<std::string> pendingShot;
    std::string markerText;
    bool markerFresh = false;
    std::vector<std::string> discReads;
    size_t readsMark = 0;

    // telemetry (render thread, plus the flush at quit)
    std::mutex csvLock;
    std::string csvPath;
    bool csvTried = false;
    FILE* csv = nullptr;
    unsigned csvRows = 0;
};

// The run state lives on the heap and is never destroyed: the render and disc-read threads can
// still call in while the process is ending (after main returns, or during exit()), and a
// function-local static would already have been torn down by then (its mutexes included).
TasRunState& TasRun()
{
    static TasRunState* const state = new TasRunState;
    return *state;
}

// Thrown while loading for a number that cannot be converted.
struct TasNumberFault
{
    std::string why;
};

bool TasIsDigit(char c) { return c >= '0' && c <= '9'; }

double TasGuestSeconds()
{
    const int64_t ticks = (int64_t)(Timebase_Now() - g_tbBootValue);
    return (double)ticks / (double)TB_FREQ;
}

// A path as text for log lines. Goes through UTF-8, so a folder name outside the Windows code
// page (the exe in a Japanese-named folder, ...) is shown instead of throwing; never throws.
std::string TasShowPath(const std::filesystem::path& p) noexcept
{
    try
    {
        return PathToUtf8(p);
    }
    catch (...)
    {
        return "(a path that cannot be shown as text)";
    }
}

// ---------------------------------------------------------------- guest memory and addresses

bool TasGuestSpanReadable(uint32_t addr, uint32_t bytes)
{
    const uint32_t region = addr >> 28;
    const uint64_t reach = (uint64_t)(addr & 0x0FFFFFFFu) + bytes;
    if (region == 0x8 || region == 0xC) return reach <= MEM1_SIZE;
    if (region == 0x9 || region == 0xD) return reach <= MEM2_SIZE;
    return false;
}

// Value of a game address name in the current release; false for unknown names.
bool TasLookupGameAddr(std::string_view name, uint32_t& value)
{
    // Telemetry rows read this from the render thread, so like the run state it is never
    // destroyed (a late frame during process exit must not find it torn down).
    static const std::map<std::string, size_t, std::less<>>* const byName = [] {
        auto* built = new std::map<std::string, size_t, std::less<>>;
        for (size_t k = 0; kTasGameAddrNameOrder[k]; ++k) built->emplace(kTasGameAddrNameOrder[k], k);
        return built;
    }();
    const auto hit = byName->find(name);
    if (hit == byName->end()) return false;
    value = g_gameAddrs[hit->second];
    return true;
}

// Walks one address expression; the text is re-read at every use.
class TasAddressWalker
{
public:
    explicit TasAddressWalker(std::string_view text) : m_text(text) {}

    bool Resolve(uint32_t& result)
    {
        return SumUntilStop(result) && m_pos == m_text.size();
    }

private:
    std::string_view m_text;
    size_t m_pos = 0;

    bool SumUntilStop(uint32_t& total)
    {
        if (!OneTerm(total)) return false;
        while (m_pos < m_text.size() && (m_text[m_pos] == '+' || m_text[m_pos] == '-'))
        {
            const bool adding = m_text[m_pos++] == '+';
            uint32_t operand = 0;
            if (!OneTerm(operand)) return false;
            total = adding ? total + operand : total - operand;
        }
        return true;
    }

    bool OneTerm(uint32_t& value)
    {
        if (m_pos >= m_text.size()) return false;
        const char lead = m_text[m_pos];
        if (std::isalpha((unsigned char)lead) || lead == '_')
        {
            size_t stop = m_pos;
            while (stop < m_text.size() && (std::isalnum((unsigned char)m_text[stop]) || m_text[stop] == '_')) ++stop;
            uint32_t named = 0;
            if (TasLookupGameAddr(m_text.substr(m_pos, stop - m_pos), named) && named != 0)
            {
                m_pos = stop;
                value = named;
                return true;
            }
        }
        if (lead == '[') return Deref(value);
        if (lead == 'p' || lead == 'P') return ProbeSlot(value);
        return HexLiteral(value);
    }

    int m_depth = 0;   // brackets open now

    bool Deref(uint32_t& value)
    {
        // (each bracket is a call deeper: a line of nothing but brackets would run out of stack)
        if (m_depth >= 64) return false;
        ++m_pos;
        uint32_t inner = 0;
        ++m_depth;
        const bool summed = SumUntilStop(inner);
        --m_depth;
        if (!summed) return false;
        if (m_pos >= m_text.size() || m_text[m_pos] != ']') return false;
        ++m_pos;
        if (!TasGuestSpanReadable(inner, 4)) return false;
        value = Read32(inner);
        return true;
    }

    bool ProbeSlot(uint32_t& value)
    {
        size_t at = m_pos + 1;
        unsigned slot = 0;
        bool sawDigit = false, tooHigh = false;
        while (at < m_text.size() && TasIsDigit(m_text[at]))
        {
            sawDigit = true;
            if (!tooHigh)
            {
                slot = slot * 10 + (unsigned)(m_text[at] - '0');
                tooHigh = slot >= 16;
            }
            ++at;
        }
        if (!sawDigit || tooHigh) return false;
        const uint32_t stored = g_tasProbe[slot];
        if (stored == 0) return false;
        m_pos = at;
        value = stored;
        return true;
    }

    bool HexLiteral(uint32_t& value)
    {
        size_t at = m_pos;
        if (m_text.size() - at >= 2 && m_text[at] == '0' && (m_text[at + 1] == 'x' || m_text[at + 1] == 'X')) at += 2;
        const size_t firstDigit = at;
        uint32_t acc = 0;
        while (at < m_text.size() && std::isxdigit((unsigned char)m_text[at]))
        {
            const char c = m_text[at];
            const uint32_t nibble = TasIsDigit(c) ? (uint32_t)(c - '0') : (uint32_t)(std::tolower((unsigned char)c) - 'a' + 10);
            acc = (acc << 4) | nibble;   // more than eight digits keep the low 32 bits
            ++at;
        }
        if (at == firstDigit) return false;
        m_pos = at;
        value = acc;
        return true;
    }
};

uint32_t TasMemKindBytes(TasMemKind kind)
{
    switch (kind)
    {
    case TasMemKind::U8:
    case TasMemKind::S8: return 1;
    case TasMemKind::U16:
    case TasMemKind::S16: return 2;
    default: return 4;
    }
}

// Reads a typed guest value at an expression; false if it cannot be evaluated or read.
bool TasSampleGuest(TasMemKind kind, const std::string& addressText, double& out)
{
    uint32_t addr = 0;
    if (!TasAddressWalker(addressText).Resolve(addr)) return false;
    if (!TasGuestSpanReadable(addr, TasMemKindBytes(kind))) return false;
    switch (kind)
    {
    case TasMemKind::U8: out = (double)Read8(addr); break;
    case TasMemKind::S8: out = (double)(int8_t)Read8(addr); break;
    case TasMemKind::U16: out = (double)Read16(addr); break;
    case TasMemKind::S16: out = (double)(int16_t)Read16(addr); break;
    case TasMemKind::U32: out = (double)Read32(addr); break;
    case TasMemKind::S32: out = (double)(int32_t)Read32(addr); break;
    case TasMemKind::F32:
    {
        const uint32_t bits = Read32(addr);
        float f;
        std::memcpy(&f, &bits, sizeof f);
        out = (double)f;
        break;
    }
    }
    return true;
}

bool TasTestHolds(TasRunState& run, const TasGuestTest& test)
{
    if (test.onDiscReads)
    {
        std::lock_guard<std::mutex> hold(run.shareLock);
        for (size_t k = run.readsMark; k < run.discReads.size(); ++k)
            if (run.discReads[k].find(test.needle) != std::string::npos) return true;
        return false;
    }
    double seen = 0;
    if (!TasSampleGuest(test.width, test.addressText, seen)) return false;
    switch (test.relation)
    {
    case TasRelation::Eq: return seen == test.threshold;
    case TasRelation::Ne: return seen != test.threshold;
    case TasRelation::Lt: return seen < test.threshold;
    case TasRelation::Le: return seen <= test.threshold;
    case TasRelation::Gt: return seen > test.threshold;
    case TasRelation::Ge: return seen >= test.threshold;
    default: return false;
    }
}

// ---------------------------------------------------------------- words and numbers

struct TasWordSpan
{
    std::string text;
    size_t stop = 0;   // offset in the line just past the word
};

// The words of one line, consumed front to back; a partly used word can be handed back.
class TasLineWords
{
public:
    explicit TasLineWords(const std::string& line)
    {
        size_t at = 0;
        while (at < line.size())
        {
            while (at < line.size() && std::isspace((unsigned char)line[at])) ++at;
            const size_t from = at;
            while (at < line.size() && !std::isspace((unsigned char)line[at])) ++at;
            if (at > from) m_queue.push_back({ line.substr(from, at - from), at });
        }
    }
    bool Take(TasWordSpan& word)
    {
        if (m_queue.empty()) return false;
        word = std::move(m_queue.front());
        m_queue.pop_front();
        return true;
    }
    void HandBack(std::string rest, size_t stop) { m_queue.push_front({ std::move(rest), stop }); }

private:
    std::deque<TasWordSpan> m_queue;
};

// Length of the longest leading decimal real in `w` (0 if none), and its value.
size_t TasScanDecimal(const std::string& w, double& value)
{
    size_t at = 0, mantissaDigits = 0;
    if (at < w.size() && (w[at] == '+' || w[at] == '-')) ++at;
    while (at < w.size() && TasIsDigit(w[at])) ++at, ++mantissaDigits;
    if (at < w.size() && w[at] == '.')
    {
        ++at;
        while (at < w.size() && TasIsDigit(w[at])) ++at, ++mantissaDigits;
    }
    if (mantissaDigits == 0) return 0;
    if (at < w.size() && (w[at] == 'e' || w[at] == 'E'))
    {
        size_t probe = at + 1;
        if (probe < w.size() && (w[probe] == '+' || w[probe] == '-')) ++probe;
        const size_t expFrom = probe;
        while (probe < w.size() && TasIsDigit(w[probe])) ++probe;
        if (probe > expFrom) at = probe;
    }
    const std::string piece = w.substr(0, at);
    errno = 0;
    value = std::strtod(piece.c_str(), nullptr);
    if (errno == ERANGE && std::isinf(value)) return 0;
    return at;
}

// A decimal real in a fixed position; what follows the number becomes the next word.
bool TasTakeDecimal(TasLineWords& words, double& value)
{
    TasWordSpan word;
    if (!words.Take(word)) return false;
    const size_t used = TasScanDecimal(word.text, value);
    if (used == 0) return false;
    if (used < word.text.size()) words.HandBack(word.text.substr(used), word.stop);
    return true;
}

enum class TasIntScan : uint8_t { Absent, Fits, Overflows };

// Leading decimal integer; on overflow `value` is clamped to the int range.
TasIntScan TasScanInt(const std::string& w, int& value)
{
    size_t at = 0;
    bool negative = false;
    if (at < w.size() && (w[at] == '+' || w[at] == '-')) negative = w[at++] == '-';
    const size_t from = at;
    long long magnitude = 0;
    bool huge = false;
    while (at < w.size() && TasIsDigit(w[at]))
    {
        if (!huge)
        {
            magnitude = magnitude * 10 + (w[at] - '0');
            huge = magnitude > (long long)INT_MAX + 1;
        }
        ++at;
    }
    if (at == from) return TasIntScan::Absent;
    const long long signedValue = negative ? -magnitude : magnitude;
    if (huge || signedValue > INT_MAX || signedValue < INT_MIN)
    {
        value = negative ? INT_MIN : INT_MAX;
        return TasIntScan::Overflows;
    }
    value = (int)signedValue;
    return TasIntScan::Fits;
}

bool TasTakeStrictInt(TasLineWords& words, int& value)
{
    TasWordSpan word;
    return words.Take(word) && TasScanInt(word.text, value) == TasIntScan::Fits;
}

bool TasLooksLikeLooseNumber(const std::string& w)
{
    return !w.empty() && (TasIsDigit(w[0]) || w[0] == '.');
}

// Free-standing numbers in hold/tap/mash/set use the C library's general conversion.
double TasConvertLoose(const std::string& w)
{
    errno = 0;
    char* end = nullptr;
    const double v = std::strtod(w.c_str(), &end);
    if (end == w.c_str()) throw TasNumberFault{ "'" + w + "' is not a number" };
    if (errno == ERANGE)
    {
        const char* side = std::isinf(v) ? "too large" : "too small";
        throw TasNumberFault{ "'" + w + "' is " + side + " to be held in a double" };
    }
    return v;
}

float TasConvertAxisValue(const std::string& text)
{
    errno = 0;
    char* end = nullptr;
    const float v = std::strtof(text.c_str(), &end);
    if (end == text.c_str()) throw TasNumberFault{ "input value '" + text + "' is not a number" };
    if (errno == ERANGE)
    {
        const char* side = std::isinf(v) ? "too large" : "too small";
        throw TasNumberFault{ "input value '" + text + "' is " + side + " to be held in a float" };
    }
    return v;
}

bool TasReadMemKind(const std::string& w, TasMemKind& kind)
{
    static const std::map<std::string, TasMemKind, std::less<>> byName = {
        { "f32", TasMemKind::F32 }, { "s16", TasMemKind::S16 }, { "s32", TasMemKind::S32 }, { "s8", TasMemKind::S8 },
        { "u16", TasMemKind::U16 }, { "u32", TasMemKind::U32 }, { "u8", TasMemKind::U8 },
    };
    const auto hit = byName.find(w);
    if (hit == byName.end()) return false;
    kind = hit->second;
    return true;
}

TasRelation TasReadRelation(const std::string& w)
{
    static const std::map<std::string, TasRelation, std::less<>> byText = {
        { "!=", TasRelation::Ne }, { "<", TasRelation::Lt }, { "<=", TasRelation::Le },
        { "==", TasRelation::Eq }, { ">", TasRelation::Gt }, { ">=", TasRelation::Ge },
    };
    const auto hit = byText.find(w);
    return hit == byText.end() ? TasRelation::Never : hit->second;
}

// ---------------------------------------------------------------- input words

bool TasAbsorbInputPart(std::string_view part, TasFeedPart& into)
{
    const size_t eq = part.find('=');
    if (eq != std::string_view::npos)
    {
        const float amount = TasConvertAxisValue(std::string(part.substr(eq + 1)));
        const std::string_view key = part.substr(0, eq);
        static const char* const kAxisKeys[6] = { "LT", "LX", "LY", "RT", "RX", "RY" };
        for (int k = 0; k < 6; ++k)
        {
            if (key == kAxisKeys[k])
            {
                into.axes[k] = amount;
                into.analogTouched = true;
                return true;
            }
        }
        if (key == "PX") { into.pointer[0] = amount; return true; }
        if (key == "PY") { into.pointer[1] = amount; return true; }
        return false;
    }
    static const std::map<std::string, uint16_t, std::less<>> buttonBits = [] {
        std::map<std::string, uint16_t, std::less<>> bits;
        bits["A"] = PAD_A;
        bits["B"] = PAD_B;
        bits["BACK"] = PAD_BACK;
        bits["DOWN"] = PAD_DPAD_DOWN;
        bits["HOME"] = PAD_HOME;
        bits["LB"] = PAD_LB;
        bits["LEFT"] = PAD_DPAD_LEFT;
        bits["LS"] = PAD_LTHUMB;
        bits["NONE"] = 0;
        bits["RB"] = PAD_RB;
        bits["RIGHT"] = PAD_DPAD_RIGHT;
        bits["RS"] = PAD_RTHUMB;
        bits["START"] = PAD_START;
        bits["UP"] = PAD_DPAD_UP;
        bits["X"] = PAD_X;
        bits["Y"] = PAD_Y;
        return bits;
    }();
    const auto hit = buttonBits.find(part);
    if (hit == buttonBits.end()) return false;
    into.held = (uint16_t)(into.held | hit->second);
    return true;
}

// Adds one input word (optionally `P2:`-prefixed) to the two players' feeds. Every part is
// visited even after one is not recognised, so that a value which fails to convert anywhere in
// the word throws first; the word only counts as bad script once all of its values converted.
bool TasAbsorbInputWord(const std::string& word, TasFeedPart (&feeds)[2])
{
    std::string_view rest = word;
    int who = 0;
    if (rest.substr(0, 3) == "P2:")
    {
        who = 1;
        rest.remove_prefix(3);
    }
    if (rest.empty()) return true;
    bool everyPartKnown = true;
    size_t from = 0;
    for (;;)
    {
        const size_t plus = rest.find('+', from);
        const size_t stop = plus == std::string_view::npos ? rest.size() : plus;
        if (stop == from)
            everyPartKnown = false;
        else if (!TasAbsorbInputPart(rest.substr(from, stop - from), feeds[who]))
            everyPartKnown = false;
        if (plus == std::string_view::npos || plus + 1 == rest.size()) return everyPartKnown;
        from = plus + 1;
    }
}

void TasMergeFeed(GamepadState& pad, const TasFeedPart& part)
{
    pad.buttons = (uint16_t)(pad.buttons | part.held);
    if (part.analogTouched)
    {
        pad.lt = part.axes[0];
        pad.lx = part.axes[1];
        pad.ly = part.axes[2];
        pad.rt = part.axes[3];
        pad.rx = part.axes[4];
        pad.ry = part.axes[5];
    }
    if (part.pointer[0] >= 0) pad.px = part.pointer[0];
    if (part.pointer[1] >= 0) pad.py = part.pointer[1];
}

// ---------------------------------------------------------------- loading

struct TasLoadSink
{
    std::vector<TasAction> actions;
    std::vector<TasCsvColumn> columns;
    int padsDeclared = 0;
};

void TasReadScriptFile(const std::filesystem::path& file, int depth, TasLoadSink& sink);

// Text after the keyword with leading spaces (only spaces) removed.
std::string TasRestOfLine(const std::string& line, size_t from)
{
    while (from < line.size() && line[from] == ' ') ++from;
    return from < line.size() ? line.substr(from) : std::string();
}

// The words after `until`/`check`.
bool TasReadConditions(TasLineWords& words, const std::string& line, bool isCheck, TasAction& act)
{
    TasWordSpan word;
    while (words.Take(word))
    {
        if (word.text == "timeout")
        {
            if (!TasTakeDecimal(words, act.limit)) return false;
        }
        else if (word.text == "mash")
        {
            TasWordSpan input;
            if (!words.Take(input) || !TasAbsorbInputWord(input.text, act.feed)) return false;
        }
        else if (word.text == "and")
        {
        }
        else if (isCheck && word.text == "msg")
        {
            act.labelGiven = true;
            act.label = line.substr(word.stop);
            break;
        }
        else
        {
            TasGuestTest test;
            if (word.text == "file")
            {
                TasWordSpan needle;
                if (!words.Take(needle)) return false;
                test.onDiscReads = true;
                test.needle = needle.text;
            }
            else
            {
                TasWordSpan where, relation;
                if (!TasReadMemKind(word.text, test.width)) return false;
                if (!words.Take(where) || !words.Take(relation)) return false;
                test.addressText = where.text;
                test.relation = TasReadRelation(relation.text);
                if (!TasTakeDecimal(words, test.threshold)) return false;
            }
            act.tests.push_back(std::move(test));
        }
    }
    return !act.tests.empty();
}

enum class TasKeywordRole : uint8_t { Action, Include, Players, Watch };

struct TasKeywordInfo
{
    TasKeywordRole role;
    TasActionKind kind;
};

bool TasFindKeyword(const std::string& word, TasKeywordInfo& info)
{
    static const std::map<std::string, TasKeywordInfo, std::less<>> byWord = [] {
        std::map<std::string, TasKeywordInfo, std::less<>> table;
        const auto act = [&](const char* w, TasActionKind k) { table[w] = { TasKeywordRole::Action, k }; };
        act("calls", TasActionKind::CallSnap);
        act("check", TasActionKind::Assert);
        act("dump", TasActionKind::MemDump);
        act("end", TasActionKind::LoopClose);
        act("filemark", TasActionKind::MarkReads);
        act("hold", TasActionKind::HoldFor);
        act("log", TasActionKind::Note);
        act("mash", TasActionKind::PulseFor);
        act("option", TasActionKind::Toggle);
        act("quit", TasActionKind::Exit);
        act("repeat", TasActionKind::LoopOpen);
        act("set", TasActionKind::SetBackdrop);
        act("shot", TasActionKind::Snapshot);
        act("tap", TasActionKind::TapFor);
        act("until", TasActionKind::AwaitTrue);
        act("wait", TasActionKind::PauseFor);
        table["include"] = { TasKeywordRole::Include, TasActionKind::Note };
        table["players"] = { TasKeywordRole::Players, TasActionKind::Note };
        table["watch"] = { TasKeywordRole::Watch, TasActionKind::Note };
        return table;
    }();
    const auto hit = byWord.find(word);
    if (hit == byWord.end()) return false;
    info = hit->second;
    return true;
}

// Words of hold/tap/mash/set after any fixed fields: inputs and free-standing numbers.
// `onNumber` receives each number.
template <typename NumberSink>
bool TasReadInputsAndNumbers(TasLineWords& words, TasAction& act, NumberSink onNumber)
{
    TasWordSpan word;
    while (words.Take(word))
    {
        if (TasLooksLikeLooseNumber(word.text))
            onNumber(TasConvertLoose(word.text));
        else if (!TasAbsorbInputWord(word.text, act.feed))
            return false;
    }
    return true;
}

bool TasBuildAction(TasActionKind kind, TasLineWords& words, const std::string& line, size_t afterKeyword, TasAction& act)
{
    act.kind = kind;
    switch (kind)
    {
    case TasActionKind::PauseFor:
        return TasTakeDecimal(words, act.span);
    case TasActionKind::HoldFor:
        if (!TasTakeDecimal(words, act.span)) return false;
        return TasReadInputsAndNumbers(words, act, [&](double v) { act.span = v; });
    case TasActionKind::TapFor:
    case TasActionKind::PulseFor:
    {
        const bool ok = TasReadInputsAndNumbers(words, act, [&](double v) {
            if (act.span == 0) act.span = v;
            else act.cadence = v;
        });
        if (!ok) return false;
        if (kind == TasActionKind::TapFor)
        {
            if (act.span == 0) act.span = kTasDefaultTapLength;
            return true;
        }
        if (act.cadence == 0) act.cadence = kTasDefaultMashPeriod;
        return act.span != 0;
    }
    case TasActionKind::SetBackdrop:
        return TasReadInputsAndNumbers(words, act, [](double) {});
    case TasActionKind::AwaitTrue:
        return TasReadConditions(words, line, false, act);
    case TasActionKind::Assert:
        return TasReadConditions(words, line, true, act);
    case TasActionKind::Note:
        act.label = TasRestOfLine(line, afterKeyword);
        return true;
    case TasActionKind::Snapshot:
    case TasActionKind::MemDump:
    case TasActionKind::CallSnap:
        act.label = TasRestOfLine(line, afterKeyword);
        return !act.label.empty();
    case TasActionKind::Toggle:
    {
        TasWordSpan id, state;
        if (!words.Take(id) || !words.Take(state)) return false;
        if (state.text != "on" && state.text != "off") return false;
        act.label = id.text;
        act.flag = state.text == "on";
        return true;
    }
    case TasActionKind::LoopOpen:
        return TasTakeStrictInt(words, act.number);
    case TasActionKind::Exit:
    {
        TasWordSpan code;
        if (words.Take(code) && TasScanInt(code.text, act.number) == TasIntScan::Absent) act.number = 0;
        return true;
    }
    case TasActionKind::LoopClose:
    case TasActionKind::MarkReads:
        return true;
    }
    return false;
}

// One line with its comment and CR already removed; false means a parse error.
bool TasInterpretLine(const std::string& line, int lineNo, const std::filesystem::path& file, int depth, TasLoadSink& sink)
{
    TasLineWords words(line);
    TasWordSpan head;
    if (!words.Take(head)) return true;
    TasKeywordInfo info{};
    if (!TasFindKeyword(head.text, info)) return false;

    switch (info.role)
    {
    case TasKeywordRole::Include:
    {
        TasWordSpan target;
        const std::string name = words.Take(target) ? target.text : std::string();
        if (depth >= kTasDeepestInclude) return false;
        TasReadScriptFile(file.parent_path() / name, depth + 1, sink);
        return true;
    }
    case TasKeywordRole::Watch:
    {
        TasWordSpan title, type, where;
        TasCsvColumn column;
        if (!words.Take(title) || !words.Take(type) || !words.Take(where)) return false;
        if (!TasReadMemKind(type.text, column.width)) return false;
        column.title = title.text;
        column.addressText = where.text;
        sink.columns.push_back(std::move(column));
        return true;
    }
    case TasKeywordRole::Players:
    {
        int count = 0;
        if (!TasTakeStrictInt(words, count) || (count != 1 && count != 2)) return false;
        sink.padsDeclared = count;
        return true;
    }
    case TasKeywordRole::Action:
        break;
    }

    TasAction act;
    act.srcLine = lineNo;
    if (!TasBuildAction(info.kind, words, line, head.stop, act)) return false;
    sink.actions.push_back(std::move(act));
    return true;
}

void TasReadScriptFile(const std::filesystem::path& file, int depth, TasLoadSink& sink)
{
    // A folder is never a script. (On Linux a folder can be opened as a stream and simply reads
    // as nothing, so without this an include naming a folder would quietly add no commands.)
    std::error_code kindProbe;
    if (std::filesystem::is_directory(file, kindProbe))
        FATAL("TAS: {} is a folder, not a script file", TasShowPath(file));
    std::ifstream in(file, std::ios::binary);
    if (!in.is_open()) FATAL("TAS: cannot open script file {}", TasShowPath(file));
    std::string text;
    int lineNo = 0;
    while (std::getline(in, text))
    {
        ++lineNo;
        if (!text.empty() && text.back() == '\r') text.pop_back();
        const size_t hash = text.find('#');
        if (hash != std::string::npos) text.erase(hash);
        if (!TasInterpretLine(text, lineNo, file, depth, sink))
            FATAL("TAS: {} line {} is not valid script: {}", TasShowPath(file.filename()), lineNo, text);
    }
    if (in.bad()) FATAL("TAS: could not read all of {}", TasShowPath(file));
}

// For each `end`, the action after its matching `repeat` (0 when there is none).
void TasLinkLoops(TasRunState& run)
{
    run.loopReturn.assign(run.actions.size(), 0);
    std::vector<size_t> openers;
    for (size_t k = 0; k < run.actions.size(); ++k)
    {
        if (run.actions[k].kind == TasActionKind::LoopOpen)
            openers.push_back(k);
        else if (run.actions[k].kind == TasActionKind::LoopClose && !openers.empty())
        {
            run.loopReturn[k] = openers.back() + 1;
            openers.pop_back();
        }
    }
}

// ---------------------------------------------------------------- running

void TasPostMarker(TasRunState& run, const std::string& text)
{
    LOG_INFO("TAS: {}", text);
    std::lock_guard<std::mutex> hold(run.shareLock);
    run.markerText = text;
    run.markerFresh = true;
}

[[noreturn]] void TasEndRun(TasRunState& run, int code)
{
    LOG_INFO("TAS: quit with exit code {}", code);
    {
        std::lock_guard<std::mutex> hold(run.csvLock);
        if (run.csv) std::fflush(run.csv);
    }
    Gamepad_StopRumble();
    Platform_Terminate(code);
}

// Makes sure an output subfolder exists before a file goes into it. Nothing is thrown: when the
// folder cannot be made (a plain file holds its name, the location is read-only, ...) a warning
// is logged and false comes back, so the caller drops that one file and the script moves on.
// Every later write calls this again, so a folder that becomes possible later is picked up.
bool TasEnsureFolder(const std::filesystem::path& folder)
{
    std::error_code fault;
    std::filesystem::create_directories(folder, fault);
    std::error_code probe;
    if (!fault && std::filesystem::is_directory(folder, probe)) return true;
    LOG_WARN("TAS: cannot make output folder {} ({}); this file is not written",
             TasShowPath(folder), fault ? fault.message() : std::string("not a folder"));
    return false;
}

// `name + ext` inside `folder`. Turning the script's NAME into a path can throw on Windows (bytes
// the code page has no character for); that is handled like an unmakeable folder (B24a): one
// warning, the file is skipped, nothing is thrown.
std::optional<std::filesystem::path> TasFileIn(const std::filesystem::path& folder, const std::string& name, const char* ext)
{
    try
    {
        // (a name may hold a folder, "menu/title", but the file stays inside the output folder:
        // scripts are shared, and one must not be able to write over files elsewhere)
        const std::filesystem::path file = std::filesystem::path(name + ext);
        const std::filesystem::path plain = file.lexically_normal();
        if (file.has_root_path() || plain.empty() || *plain.begin() == ".." || name.find('\0') != std::string::npos)
        {
            LOG_WARN("TAS: the name {}{} is outside the output folder; this file is not written", name, ext);
            return std::nullopt;
        }
        return folder / file;
    }
    catch (const std::exception&)
    {
        LOG_WARN("TAS: the name {}{} cannot be made into a file path here; this file is not written", name, ext);
        return std::nullopt;
    }
}

// Files are opened through the wide (Windows) or native path itself, never through a narrow
// text form of it, so a folder name outside the code page needs no conversion here.
// True when the file was opened and every byte written; false (after a warning naming the file)
// when it could not be opened or written, so the caller never reports a file that is not there.
bool TasWriteBytes(const std::filesystem::path& target, const void* data, size_t bytes)
{
    FILE* f = _wfopen(target.c_str(), L"wb");
    if (!f)
    {
        LOG_WARN("TAS: cannot open {} for writing", TasShowPath(target));
        return false;
    }
    const bool written = std::fwrite(data, 1, bytes, f) == bytes;
    const bool closed = std::fclose(f) == 0;
    if (!written || !closed) LOG_WARN("TAS: writing {} failed", TasShowPath(target));
    return written && closed;
}

void TasDumpGuestMemory(TasRunState& run, const std::string& name)
{
    const std::filesystem::path folder = run.outRoot / "dumps";
    if (!TasEnsureFolder(folder)) return;
    const std::optional<std::filesystem::path> low = TasFileIn(folder, name, ".mem1");
    if (!low) return;
    const std::optional<std::filesystem::path> high = TasFileIn(folder, name, ".mem2");
    if (!high) return;
    const bool lowOk = TasWriteBytes(*low, GuestPtr(0x80000000u), MEM1_SIZE);
    const bool highOk = TasWriteBytes(*high, GuestPtr(0x90000000u), MEM2_SIZE);
    if (lowOk && highOk)
        LOG_INFO("TAS: guest memory saved as {}", name);
    else
        LOG_WARN("TAS: guest memory dump {} was not saved completely", name);
}

void TasSnapshotCallCounts(TasRunState& run, const std::string& name)
{
    uint32_t* counters = GameDll_CallCounts();
    if (!counters)
    {
        LOG_WARN("TAS: calls {} skipped: this game library has no call counters "
                 "(rebuild it with tools/build_game_dll.py --call-counts)", name);
        return;
    }
    const double now = TasGuestSeconds();
    const double interval = now - run.callsSince;
    if (name != "-")
    {
        const std::filesystem::path folder = run.outRoot / "dumps";
        std::optional<std::filesystem::path> target;
        if (TasEnsureFolder(folder)) target = TasFileIn(folder, name, ".calls");
        if (target)
        {
            FILE* f = _wfopen(target->c_str(), L"wb");
            if (f)
            {
                const bool written = std::fwrite(&interval, sizeof interval, 1, f) == 1 &&
                                     std::fwrite(counters, sizeof(uint32_t), PPC_CALL_COUNTS, f) == PPC_CALL_COUNTS;
                const bool closed = std::fclose(f) == 0;
                if (written && closed)
                    LOG_INFO("TAS: call counts saved as {} covering {:.2f} s", name, interval);
                else
                    LOG_WARN("TAS: call counts {} were not saved: writing {} failed", name, TasShowPath(*target));
            }
            else
                LOG_WARN("TAS: call counts {} were not saved: cannot open {} for writing", name, TasShowPath(*target));
        }
    }
    std::memset(counters, 0, sizeof(uint32_t) * PPC_CALL_COUNTS);
    run.callsSince = now;
}

void TasSwitchOption(const std::string& id, bool on)
{
    bool matched = false;
    const uint32_t total = GameOptions_Count();
    for (uint32_t k = 0; k < total; ++k)
    {
        const char* optionId = GameOptions_Get(k).id;
        if (optionId && id == optionId)
        {
            GameOptions_Set(k, on, false);
            matched = true;
        }
    }
    if (!matched) LOG_WARN("TAS: no game option with id {}", id);
}

void TasMoveTo(TasRunState& run, size_t index)
{
    run.cursor = index;
    run.entered = false;
}

// Visits the current action. Returns true when it keeps running past this poll (its input,
// if any, goes to `active`); otherwise it has moved the cursor on.
bool TasVisit(TasRunState& run, double now, TasFeedPart (&active)[2])
{
    TasAction& act = run.actions[run.cursor];
    if (!run.entered)
    {
        run.entered = true;
        run.enteredAt = now;
    }
    const double age = now - run.enteredAt;
    const size_t following = run.cursor + 1;

    switch (act.kind)
    {
    case TasActionKind::PauseFor:
        if (age >= act.span) break;
        return true;
    case TasActionKind::HoldFor:
        if (age >= act.span) break;
        active[0] = act.feed[0];
        active[1] = act.feed[1];
        return true;
    case TasActionKind::TapFor:
        if (age >= act.span + kTasTapRelease) break;
        if (age < act.span)
        {
            active[0] = act.feed[0];
            active[1] = act.feed[1];
        }
        return true;
    case TasActionKind::PulseFor:
        if (age >= act.span) break;
        if (std::fmod(age, act.cadence) < act.cadence / 2) active[0] = act.feed[0];
        active[1] = act.feed[1];   // player 2 is held for the whole span
        return true;
    case TasActionKind::AwaitTrue:
    {
        bool all = true;
        for (const TasGuestTest& test : act.tests) all = all && TasTestHolds(run, test);
        if (all)
        {
            LOG_INFO("TAS: until at line {} met after {:.2f} s", act.srcLine, age);
            break;
        }
        if (age >= act.limit)
        {
            LOG_WARN("TAS: FAIL until at line {} still unmet after {:.0f} s", act.srcLine, act.limit);
            TasEndRun(run, 3);
        }
        if (std::fmod(age, kTasUntilMashPeriod) < kTasUntilMashPeriod / 2) active[0] = act.feed[0];
        active[1] = act.feed[1];
        return true;
    }
    case TasActionKind::Assert:
    {
        bool all = true;
        for (const TasGuestTest& test : act.tests) all = all && TasTestHolds(run, test);
        const std::string tail = act.labelGiven && !act.label.empty() ? ":" + act.label : std::string();
        LOG_INFO("TAS: {} check at line {}{}", all ? "PASS" : "FAIL", act.srcLine, tail);
        break;
    }
    case TasActionKind::SetBackdrop:
        run.backdrop[0] = act.feed[0];
        run.backdrop[1] = act.feed[1];
        break;
    case TasActionKind::Note:
        TasPostMarker(run, act.label);
        break;
    case TasActionKind::Snapshot:
    {
        std::lock_guard<std::mutex> hold(run.shareLock);
        run.pendingShot = act.label;
        break;
    }
    case TasActionKind::MemDump:
        TasDumpGuestMemory(run, act.label);
        break;
    case TasActionKind::CallSnap:
        TasSnapshotCallCounts(run, act.label);
        break;
    case TasActionKind::Toggle:
        TasSwitchOption(act.label, act.flag);
        break;
    case TasActionKind::LoopOpen:
        run.loopCounters.push_back(act.number);
        break;
    case TasActionKind::LoopClose:
        if (run.loopCounters.empty()) break;
        if (--run.loopCounters.back() > 0)
        {
            TasMoveTo(run, run.loopReturn[run.cursor]);
            return false;
        }
        run.loopCounters.pop_back();
        break;
    case TasActionKind::MarkReads:
    {
        size_t mark = 0;
        {
            std::lock_guard<std::mutex> hold(run.shareLock);
            run.readsMark = run.discReads.size();
            mark = run.readsMark;
        }
        LOG_INFO("TAS: filemark set at {} recorded reads", mark);
        break;
    }
    case TasActionKind::Exit:
        TasEndRun(run, act.number);
    }
    TasMoveTo(run, following);
    return false;
}

// The end check runs once more after the last allowed step, so a script whose final step is the
// poll's last one still ends in this poll instead of the next.
void TasAdvance(TasRunState& run, double now, TasFeedPart (&active)[2])
{
    for (int steps = 0;; ++steps)
    {
        if (run.cursor >= run.actions.size())
        {
            TasPostMarker(run, "end of script reached");
            TasEndRun(run, 0);
        }
        if (steps == kTasStepsPerPoll || TasVisit(run, now, active)) return;
    }
}

// Render thread. The renderer's BMP writer takes the path itself (wide on Windows), so an out
// folder (the exe's folder by default) with characters outside the code page works like any
// other. An unmakeable shots folder is skipped with a warning (B24a).
void TasTakePicture(TasRunState& run, const std::string& name, void (*saveShot)(const std::filesystem::path& path))
{
    const std::filesystem::path folder = run.outRoot / "shots";
    if (!TasEnsureFolder(folder)) return;
    const std::optional<std::filesystem::path> target = TasFileIn(folder, name, ".bmp");
    if (!target) return;
    if (saveShot) saveShot(*target);
}

void TasAppendTelemetryRow(TasRunState& run)
{
    std::lock_guard<std::mutex> hold(run.csvLock);
    if (!run.csvTried)
    {
        run.csvTried = true;
        run.csv = _fsopen(run.csvPath.c_str(), "w", _SH_DENYWR);
        if (!run.csv) return;
        std::string header = "t,marker";
        for (const TasCsvColumn& column : run.columns) header += "," + column.title;
        std::fprintf(run.csv, "%s\n", header.c_str());
    }
    if (!run.csv) return;

    char number[64];
    std::snprintf(number, sizeof number, "%.4f", TasGuestSeconds());
    std::string row = number;
    row += ',';
    {
        std::lock_guard<std::mutex> share(run.shareLock);
        if (run.markerFresh)
        {
            std::string cleaned = run.markerText;
            for (char& c : cleaned)
                if (c == ',' || c == '"') c = ' ';
            row += cleaned;
            run.markerFresh = false;
        }
    }
    for (const TasCsvColumn& column : run.columns)
    {
        row += ',';
        double value = 0;
        if (TasSampleGuest(column.width, column.addressText, value))
        {
            std::snprintf(number, sizeof number, "%.6g", value);
            row += number;
        }
    }
    std::fprintf(run.csv, "%s\n", row.c_str());
    if (++run.csvRows % kTasCsvFlushEvery == 0) std::fflush(run.csv);
}
} // namespace

// ---------------------------------------------------------------- entry points

void Tas_Load(const char* scriptPath)
{
    TasRunState& run = TasRun();
    // Name of the script for a failed load: the absolute path once it could be put into text,
    // the argument exactly as passed before that.
    std::string shownName;
    const auto nameForFailure = [&]() -> const char* {
        if (!shownName.empty()) return shownName.c_str();
        return scriptPath ? scriptPath : "";
    };
    try
    {
        const std::string given = scriptPath ? scriptPath : "";
        if (given.empty()) FATAL("TAS: no script path given (empty --tas argument '{}')", given);
        std::error_code ec;
        const std::filesystem::path full = std::filesystem::absolute(given, ec);
        if (ec) FATAL("TAS: cannot resolve the script path {}", given);
        if (!std::filesystem::exists(full, ec)) FATAL("TAS: script {} does not exist", given);
        if (std::filesystem::is_directory(full, ec)) FATAL("TAS: --tas {} names a folder, not a script file", given);
        shownName = TasShowPath(full);

        TasLoadSink sink;
        TasReadScriptFile(full, 0, sink);

        const size_t newActions = sink.actions.size(), newColumns = sink.columns.size();
        for (TasAction& act : sink.actions) run.actions.push_back(std::move(act));
        for (TasCsvColumn& column : sink.columns) run.columns.push_back(std::move(column));
        if (sink.padsDeclared) run.padCount = sink.padsDeclared;
        TasLinkLoops(run);
        if (!run.outChosen)
        {
            run.outRoot = Platform_UserDir();
            run.outChosen = true;
        }
        run.live = true;
        LOG_INFO("TAS: loaded {} with {} commands and {} watches", shownName, newActions, newColumns);
    }
    catch (const TasNumberFault& fault)
    {
        FATAL("TAS: {}: unusable number: {}", nameForFailure(), fault.why);
    }
    catch (const std::exception& failure)
    {
        // Anything else the standard library throws while the script or an include is read
        // (allocation, path text conversion, stream errors) stops the program the same way.
        FATAL("TAS: {}: the C++ library failed while loading: {}", nameForFailure(), failure.what());
    }
}

void Tas_SetTelemetry(const char* csvPath)
{
    TasRunState& run = TasRun();
    std::lock_guard<std::mutex> hold(run.csvLock);
    run.csvPath = csvPath ? csvPath : "";
}

void Tas_SetOutDir(const char* folder)
{
    TasRunState& run = TasRun();
    const std::string given = folder ? folder : "";
    // On Windows the folder text is turned into a path through the code page, which throws for
    // bytes it has no character for. Treat that like any other bad start-up option: stop with a
    // clear message instead of letting the exception escape from main's set-up.
    try
    {
        const std::filesystem::path asked(given);
        std::error_code ec;
        const std::filesystem::path full = std::filesystem::absolute(asked, ec);
        run.outRoot = ec ? asked : full;
    }
    catch (const std::exception&)
    {
        FATAL("TAS: the output folder given ({}) cannot be made into a path here", given);
    }
    run.outChosen = true;
}

bool Tas_Active()
{
    return TasRun().live.load();
}

int Tas_Players()
{
    return TasRun().padCount.load();
}

bool Tas_Poll(int index, GamepadState& state)
{
    TasRunState& run = TasRun();
    if (!run.live.load()) return false;
    if (index == 0)
    {
        GamepadState first, second;
        first.connected = true;
        second.connected = run.padCount.load() == 2;
        TasFeedPart active[2];
        TasAdvance(run, TasGuestSeconds(), active);
        TasMergeFeed(first, active[0]);
        TasMergeFeed(second, active[1]);
        TasMergeFeed(first, run.backdrop[0]);
        TasMergeFeed(second, run.backdrop[1]);
        state = first;
        run.secondPad = second;
        return true;
    }
    if (index == 1 && run.padCount.load() == 2)
        state = run.secondPad;
    else
        state = GamepadState{};
    return true;
}

void Tas_OnPresent(void (*saveShot)(const std::filesystem::path& path))
{
    TasRunState& run = TasRun();
    if (!run.live.load()) return;
    std::optional<std::string> picture;
    {
        std::lock_guard<std::mutex> hold(run.shareLock);
        picture.swap(run.pendingShot);
    }
    if (picture) TasTakePicture(run, *picture, saveShot);
    bool wanted = false;
    {
        std::lock_guard<std::mutex> hold(run.csvLock);
        wanted = !run.csvPath.empty();
    }
    if (wanted) TasAppendTelemetryRow(run);
}

void Tas_OnFileRead(const std::string& hostPath)
{
    TasRunState& run = TasRun();
    if (!run.live.load()) return;
    LOG_INFO("TAS: disc read {}", hostPath);
    std::lock_guard<std::mutex> hold(run.shareLock);
    run.discReads.push_back(hostPath);
}
