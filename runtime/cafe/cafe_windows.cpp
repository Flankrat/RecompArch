// SPDX-License-Identifier: GPL-3.0-or-later
// The windows the console draws over a game that asks for them: erreula (a message with a button or two) and swkbd (a
// keyboard). Neither is drawn yet: a message goes to the player as a notice and counts as answered with its first
// button; a text asked for is "Player". States, layouts and names as in Cemu (erreula.cpp, swkbd.cpp); written new.
#include <string>

#include "cafe_life.h"
#include "cafe_loader.h"

namespace cafe
{
namespace
{
enum State : uint32 { kHidden = 0, kVisible = 2 };
struct Message                       // what the game wants said (AppearArg)
{
    /* +0x00 */ uint32be type, screen, controller, hold, code, framesPerSecond;
    /* +0x18 */ MEMPTR<uint16be> text, button1, button2, title;
};
State s_message, s_keyboard;
bool s_answered;
constexpr char16_t kTyped[] = u"Player";
struct Typed { uint16be text[8]; };
CafeStaticVar<Typed> s_typed{coreinit::g_coreinitStaticData};

std::string Utf8(const uint16be* text)
{
    std::string out;
    for (size_t i = 0; text && text[i] && i < 1024; i++)
    {
        uint32 c = text[i];
        if (c >= 0xD800 && c < 0xDC00 && text[i + 1]) c = 0x10000 + ((c & 0x3FF) << 10) + (text[++i] & 0x3FF);
        if (c < 0x80) out += (char)c;
        else if (c < 0x800) { out += (char)(0xC0 | c >> 6); out += (char)(0x80 | (c & 0x3F)); }
        else if (c < 0x10000) { out += (char)(0xE0 | c >> 12); out += (char)(0x80 | (c >> 6 & 0x3F)); out += (char)(0x80 | (c & 0x3F)); }
        else { out += (char)(0xF0 | c >> 18); out += (char)(0x80 | (c >> 12 & 0x3F)); out += (char)(0x80 | (c >> 6 & 0x3F)); out += (char)(0x80 | (c & 0x3F)); }
    }
    return out;
}
uint32 One() { return 1; }
uint32 Zero() { return 0; }
void Nothing() {}
void ShowMessage(const Message* message)
{
    s_message = kVisible;
    s_answered = true;
    const std::string title = Utf8(message->title.GetPtr());
    TellPlayer(title.empty() ? "The game says" : title, message->type == 0 ? std::format("Error {}-{:04}", (uint32)message->code / 10000, (uint32)message->code % 10000)
                                                                          : Utf8(message->text.GetPtr()));
}
void HideMessage() { s_message = kHidden; }
uint32 MessageState() { return s_message; }
uint32 MessageAnswered() { return s_answered; }
uint32 MessageAnsweredRight() { return 0; }

uint32 ShowKeyboard() { s_keyboard = kVisible; return 1; }
uint32 HideKeyboard() { s_keyboard = kHidden; return 1; }
uint32 KeyboardState() { return s_keyboard; }
uint32 KeyboardDone(uint8* changed) { if (changed) *changed = 0; return s_keyboard == kVisible; }
uint16be* KeyboardText()
{
    for (size_t i = 0; i < std::size(kTyped); i++) s_typed->text[i] = kTyped[i];
    return s_typed->text;
}
}

void InitializeWindows()
{
    s_message = s_keyboard = kHidden;
    s_answered = false;
    cafeExportRegisterFunc(One, "erreula", "ErrEulaCreate__3RplFPUcQ3_2nn7erreula10RegionTypeQ3_2nn7erreula8LangTypeP8FSClient", 0);
    cafeExportRegisterFunc(ShowMessage, "erreula", "ErrEulaAppearError__3RplFRCQ3_2nn7erreula9AppearArg", 0);
    cafeExportRegisterFunc(HideMessage, "erreula", "ErrEulaDisappearError__3RplFv", 0);
    cafeExportRegisterFunc(MessageState, "erreula", "ErrEulaGetStateErrorViewer__3RplFv", 0);
    cafeExportRegisterFunc(MessageAnswered, "erreula", "ErrEulaIsDecideSelectButtonError__3RplFv", 0);
    cafeExportRegisterFunc(MessageAnswered, "erreula", "ErrEulaIsDecideSelectLeftButtonError__3RplFv", 0);
    cafeExportRegisterFunc(MessageAnsweredRight, "erreula", "ErrEulaIsDecideSelectRightButtonError__3RplFv", 0);
    for (const char* name : { "ErrEulaGetResultCode__3RplFv", "ErrEulaGetResultType__3RplFv", "ErrEulaIsAppearHomeNixSign__3RplFv", "ErrEulaIsSelectCursorActive__3RplFv", "ErrEulaGetSelectButtonNumError__3RplFv" })
        cafeExportRegisterFunc(Zero, "erreula", name, 0);
    for (const char* name : { "ErrEulaDestroy__3RplFv", "ErrEulaCalc__3RplFRCQ3_2nn7erreula14ControllerInfo", "ErrEulaDrawTV__3RplFv", "ErrEulaDrawDRC__3RplFv",
                              "ErrEulaAppearHomeNixSign__3RplFRCQ3_2nn7erreula14HomeNixSignArg", "ErrEulaDisappearHomeNixSign__3RplFv",
                              "ErrEulaChangeLang__3RplFQ3_2nn7erreula8LangType", "ErrEulaSetControllerRemo__3RplFQ3_2nn7erreula14ControllerType",
                              "ErrEulaPlayAppearSE__3RplFb", "ErrEulaSetVersion__3RplFi", "ErrEulaPlayDisappearSE__3RplFb", "ErrEulaJump__3RplFPCcUi" })
        cafeExportRegisterFunc(Nothing, "erreula", name, 0);

    cafeExportRegisterFunc(One, "swkbd", "SwkbdCreate__3RplFPUcQ3_2nn5swkbd10RegionTypeUiP8FSClient", 0);
    cafeExportRegisterFunc(ShowKeyboard, "swkbd", "SwkbdAppearInputForm__3RplFRCQ3_2nn5swkbd9AppearArg", 0);
    cafeExportRegisterFunc(HideKeyboard, "swkbd", "SwkbdDisappearInputForm__3RplFv", 0);
    cafeExportRegisterFunc(KeyboardState, "swkbd", "SwkbdGetStateInputForm__3RplFv", 0);
    cafeExportRegisterFunc(KeyboardText, "swkbd", "SwkbdGetInputFormString__3RplFv", 0);
    cafeExportRegisterFunc(KeyboardDone, "swkbd", "SwkbdIsDecideOkButton__3RplFPb", 0);
    for (const char* name : { "SwkbdIsDecideCancelButton__3RplFPb", "SwkbdGetStateKeyboard__3RplFv", "SwkbdAppearKeyboard__3RplFRCQ3_2nn5swkbd11KeyboardArg",
                              "SwkbdDisappearKeyboard__3RplFv", "SwkbdIsNeedCalcSubThreadFont__3RplFv", "SwkbdIsNeedCalcSubThreadPredict__3RplFv", "SwkbdInitLearnDic__3RplFPv",
                              "SwkbdIsCoveredWithSubWindow__3RplFv", "SwkbdIsKeyboardTarget__3RplFPQ3_2nn5swkbd14IEventReceiver", "SwkbdIsSelectCursorActive__3RplFv" })
        cafeExportRegisterFunc(Zero, "swkbd", name, 0);
    for (const char* name : { "SwkbdDestroy__3RplFv", "SwkbdCalc__3RplFRCQ3_2nn5swkbd14ControllerInfo", "SwkbdDrawTV__3RplFv", "SwkbdDrawDRC__3RplFv",
                              "SwkbdSetReceiver__3RplFRCQ3_2nn5swkbd11ReceiverArg", "SwkbdGetDrawStringInfo__3RplFPQ3_2nn5swkbd14DrawStringInfo",
                              "SwkbdCalcSubThreadFont__3RplFv", "SwkbdCalcSubThreadPredict__3RplFv", "SwkbdMuteAllSound__3RplFb",
                              "SwkbdConfirmUnfixAll__3RplFv", "SwkbdGetKeyboardCondition__3RplFPQ3_2nn5swkbd17KeyboardCondition", "SwkbdInactivateSelectCursor__3RplFv",
                              "SwkbdSetControllerRemo__3RplFQ3_2nn5swkbd14ControllerType", "SwkbdSetCursorPos__3RplFi", "SwkbdSetEnableOkButton__3RplFb", "SwkbdSetSelectFrom__3RplFi",
                              "SwkbdSetUserControllerEventObj__3RplFPQ3_2nn5swkbd19IControllerEventObj", "SwkbdSetUserSoundObj__3RplFPQ3_2nn5swkbd9ISoundObj", "SwkbdSetVersion__3RplFi" })
        cafeExportRegisterFunc(Nothing, "swkbd", name, 0);
}
}
