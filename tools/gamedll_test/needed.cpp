// SPDX-License-Identifier: GPL-3.0-or-later
// The library that needs.cpp needs (tools/gamedll_test/main.cpp)
#ifdef _WIN32
extern "C" __declspec(dllexport) int RecompNeeded_Forty() { return 40; }
#else
extern "C" __attribute__((visibility("default"))) int RecompNeeded_Forty() { return 40; }
#endif
