// SPDX-License-Identifier: GPL-3.0-or-later
// save_files.h: writes the files of one save together, so that a full disk, a crash or a power cut leaves
// either the whole old save or the whole new one, never a mix. No PPSSPP in here: tools/tests/psp builds it alone.
//
// How: every new file is first written in full into a waiting folder on the memory stick (the old save isn't
// touched). When all of them are on the disk, a list of them is put there by renaming it, which happens
// entirely or not at all: from that moment the new save counts. Then each file is renamed over the old one,
// which needs no room. If the program dies on the way, the next start finds the list and does the rest; files
// without a list are the remains of a save that never got that far, and are thrown away.
#pragma once
#include <cstddef>
#include <string>
#include <vector>

namespace psp_saves {

// Makes the folder that is to be the memory stick (UTF-8) and tries it out: its full name, or "" when nothing
// can be written there. A game that is told so only when it saves has already lost something
std::string make_stick(const std::string &folder);
// Uses that folder from now on, and keeps it for this program alone until close_stick(): a second one would take a
// save that is being written for the remains of a crash. Then ends or throws away what an earlier run left
enum class Stick {
	Ready,
	InUse,          // another program (or another start of this one) uses it: nothing was touched
	Waiting,        // a finished save is waiting but couldn't be put in its place (another program may hold the files)
	PutAside,       // the same at the next start again: its files were moved to PSP/SYSTEM/RECOMPARCH_UNFINISHED/<n>,
	                // and the stick is ready. That save may be part new, part old
};
Stick open_stick(const std::string &folder);
void close_stick();
// The same again for the current stick: before anything is read or written. Quick when nothing waits
bool finish();

// Files a game writes by itself, piece by piece and without the system's dialog: stopped in the middle, such a file
// would stay short. PPSSPP's file system tells of each one (tools/psp/ppsspp_cuts.py); tick() is one picture's time.
// writing(): one is open and was written to in the last half second, or one was closed a moment ago (games often
// write several). Whoever stops the console lets it run on for as long, within a limit (psp_base_stop)
void file_opened(unsigned handle);
void file_written(unsigned handle);
void file_closed(unsigned handle);
void tick();
bool writing();

// Exactly `size` bytes to `to`: what `from` has, then zeros. (The list of files in a save's PARAM.SFO: a damaged or
// foreign one may be shorter or longer than it should be)
void copy_padded(void *to, size_t size, const void *from, size_t have);

class Files {
public:
	Files();
	~Files();               // without commit() nothing has happened
	Files(const Files &) = delete;
	Files &operator=(const Files &) = delete;
	// `name`: where it belongs, as the PSP writes it: "ms0:/PSP/SAVEDATA/ABCD12345SAVE/DATA.BIN"
	bool add(const std::string &name, const void *data, size_t size);
	// True: the new save is in its place. False: the game is told that saving failed. The old save is
	// still whole then, but for one case: some files were already replaced when another program held on to the
	// next one. The rest waits and is put there by the next finish()
	bool commit();

private:
	struct Entry { std::string name; size_t size; unsigned long long sum; };
	std::vector<Entry> entries_;
	bool good_;
	bool done_ = false;
};

}
