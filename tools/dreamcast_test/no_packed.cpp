// SPDX-License-Identifier: GPL-3.0-or-later
// no_packed.cpp: for tools/tests/test_dreamcast.py only. Stands in for runtime/disc/disc_packed.cpp, so that the test can
// link the disc reader (CUE, GDI, plain images) without libchdr, which only the CMake build fetches. CHD and CSO are refused.
#include "disc/disc_parts.h"

namespace discs {

Layout OpenChd(std::shared_ptr<Bytes>, const std::string& name) { throw Error(name + ": CHD is not in this test build."); }
std::shared_ptr<Bytes> OpenCso(std::shared_ptr<Bytes>, const std::string& name) { throw Error(name + ": CSO is not in this test build."); }

}   // namespace discs
