// SPDX-License-Identifier: MPL-2.0
// Copyright Cemu contributors (https://github.com/cemu-project/Cemu)
// This Source Code Form is subject to the terms of the Mozilla Public License, v. 2.0. If a copy of the
// MPL was not distributed with this file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// From Cemu, src/Cafe/HW/Latte/Core/LatteTiming.h, commit cf79c58637cd.
// Modified for RecompArch: see LatteTiming.cpp.
#pragma once

void LatteTiming_signalVsync(); // the television changes its picture; under the scheduler lock
