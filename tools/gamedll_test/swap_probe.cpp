// SPDX-License-Identifier: GPL-3.0-or-later
// A library that only says which of two builds it is (SWAP_VERSION, CMakeLists.txt), for
// recomparch_gamedll_test's "rebuilt library" part.
#ifdef _WIN32
extern "C" __declspec(dllexport) int SwapProbe_Version() { return SWAP_VERSION; }
#else
extern "C" __attribute__((visibility("default"))) int SwapProbe_Version() { return SWAP_VERSION; }
#endif
