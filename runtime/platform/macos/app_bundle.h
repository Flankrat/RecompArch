// SPDX-License-Identifier: GPL-3.0-or-later
// macOS app bundles: RecompArch.app is a folder whose layout macOS knows (tools/package_macos.py
// makes it).
//   Contents/MacOS/       the program
//   Contents/Frameworks/  SDL3 and MoltenVK
//   Contents/Resources/   everything that lies beside the program on the other systems
// Only paths are looked at, no file, so the rules are tested on every system (tools/platform_test).
#pragma once
#include <filesystem>

// Contents/Resources when programDir is the MacOS folder of an app bundle, else empty: a program
// built in out/ or unpacked into a plain folder.
inline std::filesystem::path AppBundle_Resources(const std::filesystem::path& programDir)
{
    const std::filesystem::path contents = programDir.parent_path();
    if (programDir.filename() != "MacOS" || contents.filename() != "Contents" ||
        contents.parent_path().extension() != ".app")
        return {};
    return contents / "Resources";
}

inline std::filesystem::path AppBundle_Frameworks(const std::filesystem::path& programDir)
{
    return programDir.parent_path() / "Frameworks";
}
