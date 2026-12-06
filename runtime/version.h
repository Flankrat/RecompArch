// SPDX-License-Identifier: GPL-2.0-only
#pragma once

// Build version: the release tag (e.g. "v1.0.0") or `git describe` of a local build.
// Defined in the generated recomp_version.cpp (tools/version.cmake).
extern const char g_version[];
// The commit the build was made from (40 hex digits; empty without git). A release redone
// under the same version differs from an older download by it (ui/updater.cpp).
extern const char g_versionCommit[];
