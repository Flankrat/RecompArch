// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A Wii U program's life as the console's system runs it: who it is, being told to leave, starting again.
#include "cafe_loader.h"

namespace cafe
{
void InitializeLife(const GameSetup& setup);
// Tells the game to leave the way the HOME menu does: it is asked to give up the screen, then to end.
// From any thread of the PC, also while it is still being loaded: then it is the first thing it hears.
void AskToLeave();
bool GaveUpScreen();                 // it did what it was asked: it is leaving. From any thread
void Step(const char* what);          // into the log, with its time: how far a game that was told to leave has come
void EndLife();                      // after it has ended
void InitializeOffline();            // the functions for going online: there is no network (cafe_offline.cpp)
void InitializeSaves();              // who plays, and that player's saves (cafe_saves.cpp)
void InitializeWindows();            // the console's own windows: messages, a keyboard (cafe_windows.cpp)
void InitializeZlib();               // packing and unpacking (cafe_zlib.cpp; needs zlib, so tests of the system leave it out)
void ForgetZlib();                   // the game is over
void InitializeFilms();              // h264 (cafe_films.cpp)
void ForgetFilms();
void InitializeSharedFonts(const std::string& file);   // the console's own fonts: a TrueType file, "": none (cafe_shared_fonts.cpp)
void InitializeLittleLibs();         // other controllers, a keyboard, the console's settings (cafe_little_libs.cpp)
}

namespace coreinit
{
uint32 OSGetUPID();
uint32 __OSGetProcessSDKVersion();
void OSReleaseForeground();
}
namespace proc_ui
{
void Initialize();
void ReleaseMemory();
}
