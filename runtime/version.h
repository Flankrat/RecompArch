// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Version information baked into the build.

// The program's version: a release tag such as v1.0.0 or, for an untagged commit, git's description of it;
// set by CMake for each build in the generated recomp_version.cpp (tools/version.cmake).
extern const char g_version[];
// The commit the build was made from (40 hex digits; empty without git). A release redone
// under the same version differs from an older download by it (ui/updater.cpp).
extern const char g_versionCommit[];
