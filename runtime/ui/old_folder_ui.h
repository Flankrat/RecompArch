// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// "Bring in an older RecompArch folder..." (old_folder.h), used by the hub in a Flatpak build.
void OldFolderUI_Open();
// The window is open or the copy runs: no game may start then (it would write its saves meanwhile)
bool OldFolderUI_Busy();
// Draws the window while it is open; true: the program is to close now (the copy is in)
bool OldFolderUI_Draw();
// Before the program ends: stops a copy under way
void OldFolderUI_Stop();
