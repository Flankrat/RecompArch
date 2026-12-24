// SPDX-License-Identifier: GPL-3.0-or-later
// Saves are written whole or not at all: save_files.h says how.
#include "save_files.h"

#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <set>
#include <system_error>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <io.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <strings.h>
#include <sys/file.h>
#include <unistd.h>
#endif

// tools/tests/psp/save_run.cpp lets each of these steps fail, or ends the program there
#ifndef PSP_SAVES_STEP
#define PSP_SAVES_STEP() true
#endif

namespace fs = std::filesystem;

namespace psp_saves {
namespace {

std::recursive_mutex g_lock;    // (a save dialog works on a thread of its own)
fs::path g_stick;
const char HEAD[] = "RecompArch PSP save 1\n", TAIL[] = "end\n", PLACE[] = "PSP/SAVEDATA/";
const size_t FILES_MOST = 64, LIST_MOST = 65536;

struct Waiting { std::string name; unsigned long long size, sum; };

// Is it UTF-8? On Windows a path can't be made from anything else (the C++ library throws)
bool utf8(const std::string &text)
{
	for (size_t i = 0; i < text.size();)
	{
		const unsigned char c = (unsigned char)text[i++];
		const int more = c < 0x80 ? 0 : c >= 0xC2 && c < 0xE0 ? 1 : c >= 0xE0 && c < 0xF0 ? 2 : c >= 0xF0 && c < 0xF5 ? 3 : -1;
		if (more < 0) return false;
		uint32_t v = more ? c & (0x3Fu >> more) : c;
		for (int k = 0; k < more; k++, i++)
		{
			if (i >= text.size() || ((unsigned char)text[i] & 0xC0) != 0x80) return false;
			v = v << 6 | ((unsigned char)text[i] & 0x3Fu);
		}
		if ((more == 2 && v < 0x800) || (more == 3 && (v < 0x10000 || v > 0x10FFFF)) || (v >= 0xD800 && v < 0xE000)) return false;
	}
	return true;
}

fs::path from_utf8(const std::string &text) { return fs::path(std::u8string(text.begin(), text.end())); }
fs::path waiting_folder() { return g_stick / "PSP" / "SYSTEM" / "RECOMPARCH_SAVING"; }
fs::path waiting_file(size_t n) { return waiting_folder() / std::to_string(n); }

unsigned long long sum_of(const void *data, size_t size)
{
	const unsigned char *p = (const unsigned char *)data;
	unsigned long long h = 0xCBF29CE484222325ull;
	while (size--) h = (h ^ *p++) * 0x100000001B3ull;
	return h;
}

FILE *open_file(const fs::path &path, bool write)
{
#ifdef _WIN32
	return _wfopen(path.c_str(), write ? L"wb" : L"rb");
#else
	return fopen(path.c_str(), write ? "wb" : "rb");
#endif
}

// Written, and really on the disk, or false
bool write_file(const fs::path &path, const void *data, size_t size)
{
	FILE *f = open_file(path, true);
	if (!f) return false;
	const size_t half = size / 2;
	bool good = PSP_SAVES_STEP() && fwrite(data, 1, half, f) == half && fflush(f) == 0;
	good = good && PSP_SAVES_STEP() && fwrite((const char *)data + half, 1, size - half, f) == size - half;
	good = fflush(f) == 0 && good;
#ifdef _WIN32
	good = good && _commit(_fileno(f)) == 0;
#else
	good = good && fsync(fileno(f)) == 0;
#endif
	return fclose(f) == 0 && good;
}

bool read_file(const fs::path &path, std::string *text, size_t most)
{
	FILE *f = open_file(path, false);
	if (!f) return false;
	text->clear();
	char part[16384];
	size_t n;
	while ((n = fread(part, 1, sizeof part, f)) > 0 && text->size() <= most) text->append(part, n);
	const bool good = !ferror(f) && text->size() <= most;
	fclose(f);
	return good;
}

// The folder's own entry (a rename) on the disk too. Windows does that with the rename itself
void folder_to_disk(const fs::path &path)
{
#ifndef _WIN32
	const int fd = open(path.c_str(), O_RDONLY);
	if (fd >= 0) { fsync(fd); close(fd); }
#else
	(void)path;
#endif
}

bool replace(const fs::path &from, const fs::path &to)
{
	if (!PSP_SAVES_STEP()) return false;
#ifdef _WIN32
	// (a virus scanner or a backup program may hold a file for a moment)
	for (int i = 0; i < 40; i++)
	{
		if (MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
		const DWORD why = GetLastError();
		if (why != ERROR_ACCESS_DENIED && why != ERROR_SHARING_VIOLATION && why != ERROR_LOCK_VIOLATION) return false;
		std::this_thread::sleep_for(std::chrono::milliseconds(25));
	}
	return false;
#else
	std::error_code e;
	fs::rename(from, to, e);
	return !e;
#endif
}

// A name Windows keeps for a device ("NUL", also "NUL.BIN" or "com1"): writing to it writes to nothing, so the save
// would be lost without a word. Refused on every system alike
bool device_name(const std::string &part)
{
	std::string base = part.substr(0, part.find('.'));
	while (!base.empty() && base.back() == ' ') base.pop_back();
	for (char &c : base) c = (char)toupper((unsigned char)c);
	if (base == "CON" || base == "PRN" || base == "AUX" || base == "NUL" || base == "CONIN$" || base == "CONOUT$") return true;
	const bool port = base.compare(0, 3, "COM") == 0 || base.compare(0, 3, "LPT") == 0;
	// (COM0 to COM9, and with a raised 1, 2 or 3 in UTF-8: Windows keeps those too)
	return port && ((base.size() == 4 && base[3] >= '0' && base[3] <= '9') || base == base.substr(0, 3) + "\xC2\xB9"
	                || base == base.substr(0, 3) + "\xC2\xB2" || base == base.substr(0, 3) + "\xC2\xB3");
}

// "PSP/SAVEDATA/FOLDER/FILE" (or without a folder, which some homebrew does) and nothing else: the list is a file, so it may say anything.
// A name some PC can't write is refused on all of them, before anything is written: found out later, after the list
// counts, it would be in the way of every next start. (A few games may use the PSP's own coding for Japanese
// letters; they are told that saving failed. The signs below aren't allowed on a memory stick either)
bool allowed(const std::string &name)
{
	if (name.compare(0, sizeof PLACE - 1, PLACE) != 0 || name.size() > 400 || !utf8(name)) return false;
	size_t parts = 0;
	for (size_t at = sizeof PLACE - 1; at <= name.size(); parts++)
	{
		size_t end = name.find('/', at);
		if (end == std::string::npos) end = name.size();
		const std::string part = name.substr(at, end - at);
		if (part.empty() || part.find_first_not_of('.') == std::string::npos || device_name(part)) return false;
		for (const char c : part) if ((unsigned char)c < 32 || strchr("\\:<>\"|?*", c)) return false;
		at = end + 1;
	}
	return parts == 1 || parts == 2;
}

// Where it belongs on this PC. The PSP doesn't tell capitals from small letters: a file that is there already,
// written differently, is the one that is meant
fs::path target(const std::string &name)
{
	fs::path path = g_stick;
	for (size_t at = 0; at < name.size();)
	{
		size_t end = name.find('/', at);
		if (end == std::string::npos) end = name.size();
		const std::string part = name.substr(at, end - at);
		fs::path next = path / from_utf8(part);
#ifndef _WIN32
		std::error_code e;
		if (!fs::exists(next, e))
			for (fs::directory_iterator it(path, e), none; !e && it != none; it.increment(e))
				if (!strcasecmp(it->path().filename().c_str(), part.c_str())) { next = it->path(); break; }
#endif
		path = next;
		at = end + 1;
	}
	return path;
}

// Can `to` be replaced by a rename? Asked for every file before the list counts: found out only afterwards, a file
// that can't be put in its place would leave half a save and be in the way of every next start.
// No: a folder of that name, a folder that can't be written to, a name this PC can't make (too long). A read-only mark
// (Windows; a save copied from a disc or a backup has it) is taken away: the PSP knows no such mark
bool can_replace(const fs::path &to)
{
	std::error_code e;
	const fs::path folder = to.parent_path();
	const fs::file_status status = fs::status(to, e);
	if (fs::exists(status))
	{
		if (fs::is_directory(status)) return false;
#ifdef _WIN32
		const DWORD marks = GetFileAttributesW(to.c_str());
		if (marks == INVALID_FILE_ATTRIBUTES) return false;
		if ((marks & FILE_ATTRIBUTE_READONLY) && !SetFileAttributesW(to.c_str(), marks & ~FILE_ATTRIBUTE_READONLY)) return false;
		return true;
#else
		return access(folder.c_str(), W_OK) == 0;       // (a rename changes the folder, not the file)
#endif
	}
	// Not there yet: make it and let it go again. On Windows the system removes it by itself, also if we die here
	const bool made = !fs::exists(folder, e);
	fs::create_directories(folder, e);
#ifdef _WIN32
	const HANDLE probe = CreateFileW(to.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
	const bool good = probe != INVALID_HANDLE_VALUE;
	if (good) CloseHandle(probe);
#else
	const int probe = open(to.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
	const bool good = probe >= 0;
	if (good) { close(probe); unlink(to.c_str()); }
#endif
	if (made) fs::remove(folder, e);        // (put_in_place makes it again; only removed when it is empty)
	return good;
}

// Throws the waiting files away; the list first, so that no half-emptied folder ever counts
bool discard()
{
	std::error_code e;
	const fs::path folder = waiting_folder();
	if (!PSP_SAVES_STEP()) return false;
	fs::remove(folder / "list", e);
	if (e) return false;
	folder_to_disk(folder);
	fs::remove(folder / "list.new", e);
	fs::remove(folder / "tried", e);
	for (size_t i = 0; i < FILES_MOST; i++)
		if (fs::remove(waiting_file(i), e) && !PSP_SAVES_STEP()) return true;
	fs::remove(folder, e);      // (only when it is empty)
	return true;
}

bool read_list(std::vector<Waiting> *list)
{
	std::string text;
	if (!read_file(waiting_folder() / "list", &text, LIST_MOST)) return false;
	const size_t head = sizeof HEAD - 1, tail = sizeof TAIL - 1;
	if (text.size() < head + tail || text.compare(0, head, HEAD) != 0 || text.compare(text.size() - tail, tail, TAIL) != 0) return false;
	for (size_t at = head; at < text.size() - tail;)
	{
		const size_t end = text.find('\n', at);
		if (end == std::string::npos || end >= text.size() - tail) return false;
		const std::string line = text.substr(at, end - at);
		Waiting w;
		int skip = 0;
		if (sscanf(line.c_str(), "%llu %llx %n", &w.size, &w.sum, &skip) != 2 || !skip) return false;
		w.name = line.substr((size_t)skip);
		if (!allowed(w.name) || list->size() == FILES_MOST) return false;
		list->push_back(w);
		at = end + 1;
	}
	return !list->empty();
}

enum class Put { All, None, Some };

// Renames what waits over the old files. After a crash a file that isn't in the waiting folder any more has been
// moved already. Right after writing (`now`) it means that somebody took it away: this save has failed
Put put_in_place(const std::vector<Waiting> &list, bool now)
{
	std::error_code e;
	size_t moved = 0;
	for (size_t i = 0; i < list.size(); i++)
		if (!fs::exists(waiting_file(i), e))
		{
			if (now) return Put::None;
			moved++;
		}
	for (size_t i = 0; i < list.size(); i++)
	{
		if (!fs::exists(waiting_file(i), e))
		{
			if (now) return moved ? Put::Some : Put::None;
			continue;
		}
		const fs::path to = target(list[i].name);
		fs::create_directories(to.parent_path(), e);
		if (!replace(waiting_file(i), to)) return moved ? Put::Some : Put::None;
		folder_to_disk(to.parent_path());
		moved++;
	}
	discard();
	return Put::All;
}

bool finish_locked()
{
	std::error_code e;
	if (g_stick.empty() || !fs::exists(waiting_folder(), e)) return true;
	std::vector<Waiting> list;
	if (!fs::exists(waiting_folder() / "list", e)) return discard();       // never got as far as counting
	if (!read_list(&list)) return discard();                                // (not ours, or damaged)
	// A waiting file that isn't what was written (a disk that lied) must not replace a good one
	for (size_t i = 0; i < list.size(); i++)
	{
		std::string data;
		if (!fs::exists(waiting_file(i), e)) continue;
		if (fs::file_size(waiting_file(i), e) != list[i].size) return discard();
		if (!read_file(waiting_file(i), &data, (size_t)list[i].size)) return false;
		if (data.size() != list[i].size || sum_of(data.data(), data.size()) != list[i].sum) return discard();
	}
	return put_in_place(list, false) == Put::All;
}

// A finished save that can't be put in its place. The first start that finds it says so: another program may hold a
// file for a while. The next one moves the waiting files, whole and with their list, to
// PSP/SYSTEM/RECOMPARCH_UNFINISHED/<n> and goes on, so that one save can't keep every game on this stick from starting
// for good. (What was already replaced stays: that save may then be part new, part old)
bool put_aside()
{
	std::error_code e;
	const fs::path folder = waiting_folder(), tried = folder / "tried";
	if (!fs::exists(tried, e))
	{
		if (FILE *f = open_file(tried, true)) fclose(f);
		return false;
	}
	const fs::path aside = g_stick / "PSP" / "SYSTEM" / "RECOMPARCH_UNFINISHED";
	fs::create_directories(aside, e);
	for (int n = 1; n <= 999; n++)
	{
		const fs::path to = aside / std::to_string(n);
		if (fs::exists(to, e)) continue;
		fs::rename(folder, to, e);
		return !e;
	}
	return false;
}

}

std::string make_stick(const std::string &folder)
{
	std::error_code e;
	if (folder.empty()) return "";
#ifdef _WIN32
	if (!utf8(folder)) return "";
#endif
	const fs::path stick = fs::absolute(from_utf8(folder), e);
	if (e) return "";
	fs::create_directories(stick / "PSP" / "SAVEDATA", e);
	const fs::path probe = stick / "PSP" / "recomparch.tmp";
	const bool good = !e && write_file(probe, ".", 1);
	fs::remove(probe, e);
	const std::u8string name = stick.u8string();
	return good ? std::string(name.begin(), name.end()) : "";
}

// The stick is held by an open file, so that the system lets go of it however the program ends
#ifdef _WIN32
static HANDLE g_held = INVALID_HANDLE_VALUE;
static void let_go() { if (g_held != INVALID_HANDLE_VALUE) CloseHandle(g_held); g_held = INVALID_HANDLE_VALUE; }
#else
static int g_held = -1;
static void let_go() { if (g_held >= 0) close(g_held); g_held = -1; }
#endif

// False: another program has it. Where files can't be held (some network drives) nobody can tell: then it goes on, and
// commit() still notices when its files are taken away
static bool hold()
{
	std::error_code e;
	const fs::path name = g_stick / "PSP" / "SYSTEM" / "RECOMPARCH_IN_USE";
	fs::create_directories(name.parent_path(), e);
#ifdef _WIN32
	for (int i = 0; i < 20; i++)        // (a virus scanner may look at it for a moment)
	{
		g_held = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (g_held != INVALID_HANDLE_VALUE || GetLastError() != ERROR_SHARING_VIOLATION) return true;
		std::this_thread::sleep_for(std::chrono::milliseconds(25));
	}
	return false;
#else
	g_held = open(name.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0666);
	if (g_held < 0 || flock(g_held, LOCK_EX | LOCK_NB) == 0 || errno != EWOULDBLOCK) return true;
	let_go();
	return false;
#endif
}

static std::set<unsigned> g_open;       // files open for writing
static int g_quiet = 1000;              // pictures since one was opened, written or closed

void file_opened(unsigned handle)
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	g_open.insert(handle);
	g_quiet = 0;
}

void file_written(unsigned handle)
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	if (g_open.count(handle)) g_quiet = 0;
}

void file_closed(unsigned handle)
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	if (g_open.erase(handle)) g_quiet = 0;
}

void tick()
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	if (g_quiet < 1000) g_quiet++;
}

bool writing()
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	return g_quiet < (g_open.empty() ? 6 : 30);
}

Stick open_stick(const std::string &folder)
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	g_open.clear();
	g_quiet = 1000;
	let_go();
	g_stick = from_utf8(folder);
	if (!hold())
	{
		g_stick.clear();
		return Stick::InUse;
	}
	if (finish_locked()) return Stick::Ready;
	if (put_aside()) return Stick::PutAside;
	let_go();
	g_stick.clear();
	return Stick::Waiting;
}

void close_stick()
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	let_go();
	g_stick.clear();
}

void copy_padded(void *to, size_t size, const void *from, size_t have)
{
	if (have > size) have = size;
	if (have) memcpy(to, from, have);
	memset((char *)to + have, 0, size - have);
}

bool finish()
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	return finish_locked();
}

Files::Files()
{
	g_lock.lock();
	good_ = !g_stick.empty() && finish_locked();
}

Files::~Files()
{
	if (!done_ && !entries_.empty()) discard();
	g_lock.unlock();
}

bool Files::add(const std::string &name, const void *data, size_t size)
{
	std::error_code e;
	std::string plain = name.compare(0, 5, "ms0:/") == 0 ? name.substr(5) : name;
	for (size_t at; (at = plain.find("//")) != std::string::npos;) plain.erase(at, 1);
	good_ = good_ && allowed(plain) && entries_.size() < FILES_MOST;
	if (!good_) return false;
	fs::create_directories(waiting_folder(), e);
	const size_t n = entries_.size();
	entries_.push_back({ plain, size, sum_of(data, size) });
	return good_ = write_file(waiting_file(n), data, size);
}

bool Files::commit()
{
	if (!good_ || done_) return false;
	if (entries_.empty()) return true;
	// Each file must be replaceable before the list counts (can_replace says why). Refused here, nothing has changed:
	// the waiting files go, and the old save is whole
	for (const Entry &entry : entries_)
		if (!can_replace(target(entry.name))) return good_ = false;
	std::string text = HEAD;
	std::vector<Waiting> list;
	for (const Entry &entry : entries_)
	{
		char start[64];
		snprintf(start, sizeof start, "%llu %016llx ", (unsigned long long)entry.size, entry.sum);
		text += start + entry.name + "\n";
		list.push_back({ entry.name, entry.size, entry.sum });
	}
	text += TAIL;
	const fs::path folder = waiting_folder();
	if (!write_file(folder / "list.new", text.data(), text.size())) return false;       // (thrown away at the end)
	folder_to_disk(folder);
	if (!replace(folder / "list.new", folder / "list")) return false;
	folder_to_disk(folder);
	const Put how = put_in_place(list, true);
	done_ = how != Put::None;       // None: the old save is untouched, so the new one is withdrawn
	return how == Put::All;
}

}
