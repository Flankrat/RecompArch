// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: what a PSP program is told about a file on the memory stick, the same on Windows and Linux.
//
// PPSSPP hands on what the PC says, and that differs: when a file was made and last opened (Linux has no
// "made", it gives the last change of the file's entry; both are the moment somebody copied the game),
// parts of a second, rights, the size of a folder. A program calculates with it, which takes console time:
// Extreme Tux Racer ran 3 microseconds apart on Windows and Linux after a second, and then drew other
// random numbers. The one time that is the same everywhere, and stays when a file is copied, is that of its
// last change; it stands for all three. (Two things still come from the PC: its time zone, in which PPSSPP
// hands the time on, and the time of the last change itself.)
#pragma once
#include "Common/File/DirListing.h"

inline void same_on_every_pc(File::FileInfo &info)
{
    info.atime = info.ctime = info.mtime;
    info.atimeUs = info.ctimeUs = info.mtimeUs = 0;
    info.access = (info.isWritable ? 0666 : 0444) | (info.isDirectory ? 0111 : 0);     // (as PPSSPP has it on Windows)
    if (info.isDirectory) info.size = 0;
}
