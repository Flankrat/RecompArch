// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: stands in for a part of PPSSPP that is not used here (tools/psp/ppsspp_cuts.py): only
// the names the rest of PPSSPP mentions, and nothing behind them.
#pragma once
#include "Core/FileLoaders/LocalFileLoader.h"
// (games are files on this PC, never on a server)
struct HTTPFileLoader : LocalFileLoader { using LocalFileLoader::LocalFileLoader; };
