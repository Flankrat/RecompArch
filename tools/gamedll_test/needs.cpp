// SPDX-License-Identifier: GPL-3.0-or-later
// A library that needs another one from its own folder, as an Xbox or Xbox 360 game's library
// needs its toolkit's (tools/gamedll_test/main.cpp)
#ifdef _WIN32
extern "C" __declspec(dllimport) int RecompNeeded_Forty();
extern "C" __declspec(dllexport) int RecompSample_Answer() { return RecompNeeded_Forty() + 2; }
#else
extern "C" int RecompNeeded_Forty();
extern "C" __attribute__((visibility("default"))) int RecompSample_Answer() { return RecompNeeded_Forty() + 2; }
#endif
