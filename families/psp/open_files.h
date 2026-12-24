// SPDX-License-Identifier: GPL-3.0-or-later
// open_files.h: the files a PSP program has open on the memory stick, so that ending the game never leaves half of one. (Saves through
// the system's dialog are written whole by save_files.h; this is about files a game writes by itself, piece by piece.)
//
// A file that is written anew (opened to be emptied, or not there yet) lies beside the old one, as NAME.recomparch-new, until the
// program closes it; then it takes the old one's place, which happens entirely or not at all. A program that is killed on the way leaves
// the old file. The game sees nothing of it: the file is where it should be, with what was written so far. PPSSPP's file system asks
// here (tools/psp/ppsspp_cuts.py). A file changed in place (opened without emptying it) isn't covered: for it, and so that the new
// one isn't lost either, whoever stops the console lets it run on while writing() says so (psp_base_stop).
// No PPSSPP in here: tools/tests/psp/open_run.cpp builds it alone. Names are full ones, UTF-8.
#pragma once
#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

namespace psp_files {

// A new session with this memory stick: nothing is open, and what an earlier run left beside its files goes away
void start(const std::string &stick);

struct Way {
	const char *ending;     // added to the name that is opened: "" or ".recomparch-new"
	bool refused;           // there is no room for the new file: the program is told that it can't be opened
};
// Before a file is opened. With an ending, everything for it is there: opening the file under that name does what the program asked
Way way(const std::string &path, bool write, bool create, bool empty, bool must_be_new);
// Whether it could be opened. handle: the console's number for it
void opened(unsigned handle, const std::string &path, bool write, const Way &way);
void failed(const std::string &path, const Way &way);
void written(unsigned handle, bool whole);      // whole: every byte could be written
void closed(unsigned handle);                   // (after the PC's file is closed)

// Where a file's contents are now: beside it, or the name itself
std::string real(const std::string &path);
// Whether it, or something in this folder, lies beside its place now: it can't be renamed or deleted (Windows can't while it is open)
bool busy(const std::string &path);

// One picture's time. writing(): a file is open and was written to in the last half second, or one was closed a moment ago (games
// often write several)
void tick();
bool writing();
// The console is switched off: files that are closed from now on are those the program left open. ended: the program was through by
// itself; else a new file that was still being written, or that nothing was written to yet, doesn't replace an old one
void stopping(bool ended);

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
