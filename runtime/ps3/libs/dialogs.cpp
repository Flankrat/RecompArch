// SPDX-License-Identifier: GPL-3.0-or-later
// cellSysutil's message dialogs: a sentence with "OK", with "yes" and "no", or with one or two bars that fill.
// Names, ids and numbers from PSL1GHT's sysutil/msg.h and libsysutil export list (MIT, 44970be).
//
// NOT SHOWN YET: the sentence goes to the log (a question also over the game: its answer may matter), and after a second of guest time the answer is the one on which the
// console puts the cursor: OK, "yes", or "no" where the game asks for that. A dialog without buttons stays until the
// game closes it. The game hears the answer as on the console, when it asks the system for news (sysUtilCheckCallback).
#include "../lv2/lv2.h"

#include <algorithm>
#include <cstring>

namespace ps3::lv2
{
namespace
{
constexpr uint32_t kYesNo = 16, kOkButton = 32, kCursorNo = 256, kOneBar = 4096, kTwoBars = 8192;
constexpr uint32_t kAnswerYes = 1, kAnswerNo = 2, kAnswerNone = 0xFFFFFFFF; // msgButton (OK is 1 too)
struct Dialog
{
    bool open = false;
    uint32_t type = 0, function = 0;
    uint64_t argument = 0;
    uint64_t answer_at = kNever;
    uint32_t answer = 0;
    uint32_t bars[2] = {};
};
Dialog s_dialog;

uint32_t Show(uint32_t type, const std::string& text, uint32_t function, uint64_t argument)
{
    if (s_dialog.open) return kBusy; // (the library's own number is unsettled)
    s_dialog = { true, type, function, argument };
    Log("dialog, not shown yet: \"" + text + "\"");
    if (type & (kYesNo | kOkButton))
    {
        s_dialog.answer_at = After(1'000'000);
        s_dialog.answer = type & kYesNo && type & kCursorNo ? kAnswerNo : kAnswerYes;
        if (type & kYesNo) TellPlayer("The game asked a question", "\"" + text + "\" Questions can't be shown yet. The answer it suggests is taken: " + (s_dialog.answer == kAnswerNo ? "no." : "yes."));
    }
    return kOk;
}
uint32_t Open(uint32_t type, uint32_t text, uint32_t function, uint64_t argument) { return Show(type, ReadText(text, 512), function, argument); }
uint32_t OpenError(uint32_t code, uint32_t function, uint64_t argument)
{
    char text[40];
    std::snprintf(text, sizeof text, "error %08X", code);
    return Show(kOkButton, text, function, argument);
}
uint32_t Abort() // it is gone, and nobody is told
{
    if (!s_dialog.open) return kInvalid;
    s_dialog = {};
    return kOk;
}
// Closed by the game, after so many milliseconds (a float, so not in a general register): its function is told "no button"
void Close(Ppu& c)
{
    if (!s_dialog.open) return AnswerError(c, kInvalid);
    const double wait = c.f[1].d;
    s_dialog.answer_at = wait > 0 && wait < 1e6 ? After(uint64_t(wait * 1000) + 1) : Now();
    s_dialog.answer = kAnswerNone;
    AnswerError(c, kOk);
}
bool HasBar(uint32_t n) { return s_dialog.open && (n == 0 ? (s_dialog.type & (kOneBar | kTwoBars)) != 0 : n == 1 && s_dialog.type & kTwoBars); }
uint32_t BarText(uint32_t n, uint32_t text)
{
    if (!HasBar(n)) return kInvalid;
    ReadText(text, 64);
    return kOk;
}
uint32_t BarReset(uint32_t n)
{
    if (!HasBar(n)) return kInvalid;
    s_dialog.bars[n] = 0;
    return kOk;
}
uint32_t BarMore(uint32_t n, uint32_t percent)
{
    if (!HasBar(n)) return kInvalid;
    s_dialog.bars[n] = std::min(100u, s_dialog.bars[n] + std::min(percent, 100u));
    return kOk;
}
} // namespace

void Dialogs_Check(Ppu& c)
{
    if (!s_dialog.open || Now() < s_dialog.answer_at) return;
    const Dialog d = s_dialog;
    s_dialog = {}; // first: the function may open the next one
    if (d.function) CallProgram(c, d.function, { uint64_t(int64_t(int32_t(d.answer))), d.argument });
}
void Dialogs_Start()
{
    s_dialog = {};
    AddLibrary({ { "cellSysutil", 0xF81ECA25, LV2_CALL(Open) }, { "cellSysutil", 0x7603D3DB, LV2_CALL(Open) }, { "cellSysutil", 0x3E22CB4B, LV2_CALL(OpenError) },
                 { "cellSysutil", 0x62B0F803, LV2_CALL(Abort) }, { "cellSysutil", 0x20543730, Close }, { "cellSysutil", 0x9D6AF72A, LV2_CALL(BarText) },
                 { "cellSysutil", 0x7BC2C8A8, LV2_CALL(BarReset) }, { "cellSysutil", 0x94862702, LV2_CALL(BarMore) } });
}
} // namespace ps3::lv2
