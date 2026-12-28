// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "family/family.h"

#include <string>

// The family's own checks, with programs made for them (own_test.cpp): 0 when all pass.
// self, library: this program and the family's library, to play a program in a process of its own that can be killed.
// code: a folder with the programs' translated code (<name>.dll or .so), or "" to have them interpreted. only_write: the programs are only put into `code`,
// so that tools/ps2/build_library.py can translate them.
int OwnTests(const RaFamily* family, const std::string& self, const std::string& library, const std::string& code, bool only_write);
