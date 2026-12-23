// SPDX-License-Identifier: GPL-3.0-or-later
// The library recomparch_gamedll_test opens, and damages copies of (tools/gamedll_test/main.cpp).
// Some data makes it a few pages long, so that a copy can be cut in many places.
#ifdef _WIN32
#define SHOWN extern "C" __declspec(dllexport)
#else
#define SHOWN extern "C" __attribute__((visibility("default")))
#endif

SHOWN unsigned char RecompSample_Data[20000] = { 1, 2, 3 };
SHOWN int RecompSample_Answer() { return 42; }
