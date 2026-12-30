// SPDX-License-Identifier: GPL-3.0-or-later
// open_files.h: the files a PSP program writes on the memory stick by itself, piece by piece, so that ending the game at any moment never
// leaves half of one. (Saves through the system's dialog are written whole by save_files.h.)
//
// - What a program writes lies beside the file, as NAME.recomparch-new, until the last one who may write closes it; then it takes the
//   file's place, which happens entirely or not at all (runtime/platform/save_file.h). It doesn't matter whether the file is written anew
//   or changed in place, or whether somebody reads it meanwhile.
// - A file that stays open is put in its place every few seconds, counted from the last time, and once more when the game is stopped. But
//   one that was begun empty over an older one may be half a save of a game that hangs: it waits half a minute, never replaces a longer one
//   before it is closed, and at Stop the older one stays.
// - A deleted file is only hidden from the program at first. It goes for good when a new one takes its place, or a few seconds later if
//   none is being written.
// - Whoever stops the console lets it run on while writing() says so (psp_base_stop). What is unfinished then is thrown away.
// - A file that can't take its place (another program of the PC has it open) is kept beside it under save_file.h's name, the player is
//   told, the game reads the new one, and it is tried again, also at the next start.
// The game sees nothing of all this: every file is where it should be, with what was written so far. PPSSPP's file system asks here
// (tools/psp/ppsspp_cuts.py). Files of more than 256 MiB are no saves and are changed where they are.
//
// No PPSSPP in here: tools/tests/psp/open_run.cpp builds it alone. Names are full ones, UTF-8.
#pragma once
#include <algorithm>
#include <cstddef>
#include <mutex>
#include <string>
#include <vector>

namespace psp_files {

// A new session with this memory stick: nothing is open. What an earlier run left unfinished beside its files goes away, and what it
// finished but couldn't put in its place is put there now
void start(const std::string &stick);

struct Way {
	std::string name;       // the file in the same folder that is opened instead; "": the one that was asked for
	bool missing = false;   // the program has deleted it
	bool refused = false;   // there is no room for the new file: the program is told that it can't be opened
};
// Before a file is opened. With a name, everything for it is there: opening that one does what the program asked
Way way(const std::string &path, bool write, bool create, bool empty, bool must_be_new);
// Whether it could be opened. handle: the console's number for it
void opened(unsigned handle, const std::string &path, bool write, const Way &way);
void failed(const std::string &path);
// Is this one reading the file whose new contents have just come to lie elsewhere? Then it goes on in real(path). True once
bool follows(unsigned handle, const std::string &path);
// Held while the PC's file is written, so that nobody copies half of it. whole: every byte could be written. end: where the file ends for
// the program, if the PC's file still has more behind it (PPSSPP cuts it when it is closed); else -1
std::recursive_mutex &lock();
void written(unsigned handle, bool whole, long long end);
void closed(unsigned handle);                   // (after the PC's file is closed)

enum class Done { Yes, No, NotOurs };           // NotOurs: PPSSPP does it as it always did
Done remove(const std::string &path);
Done rename(const std::string &from, const std::string &to);     // (nothing that is there is replaced)

// Where a file's contents are now: beside it, or the name itself. For a deleted file a name that isn't there
std::string real(const std::string &path);

// One picture's time. writing(): a file is open and was written to in the last half second, or one was closed or deleted a moment ago
// (games often write several)
void tick();
bool writing();
// The console is switched off: files that are closed from now on are those the program left open. ended: the program was through by
// itself; else a file that was still being written, or that nothing was written to yet, doesn't replace the old one
void stopping(bool ended);
// The player stops the game, which runs on for a moment without its usual pace: from now on nothing is put in its place or goes for good
// because of the time, and all waiting for other programs together takes no longer than this
void hurry(int ms);
void stopped();                                 // (after the last one is closed)
// While one of these lives, all files that are closed are one save: the program doesn't end between two of them (platform/save_gate.h)
struct Together {
	Together();
	~Together();
	Together(const Together &) = delete;
	Together &operator=(const Together &) = delete;
};

// What the player should know, oldest first. False: nothing more
bool tell(std::string &text, bool &warning);

// A folder's list as the program should see it. Info has a name and an order; list: what the PC says is in the folder
std::string place_of(const std::string &folder, const std::string &name, bool &hidden);     // the file whose new contents this is, or ""
unsigned long long size_of(const std::string &folder, const std::string &name);             // (Windows' lists have an open file's size of before)
bool same_name(const std::string &a, const std::string &b);
template <class Info> void listing(const std::string &folder, std::vector<Info> &list)
{
	std::vector<Info> seen, made;
	bool any = false;
	for (Info &info : list)
	{
		bool hidden = false;
		const std::string name = place_of(folder, info.name, hidden);
		any |= hidden;
		if (!hidden) seen.push_back(info);
		else if (!name.empty()) { made.push_back(info); made.back().size = size_of(folder, info.name); made.back().name = name; }
	}
	if (!any) return;
	for (const Info &info : made)
	{
		auto old = std::find_if(seen.begin(), seen.end(), [&](const Info &i) { return same_name(i.name, info.name); });
		if (old == seen.end()) seen.push_back(info);
		else { const std::string name = old->name; *old = info; old->name = name; }
	}
	std::sort(seen.begin(), seen.end());
	list = seen;
}

}
