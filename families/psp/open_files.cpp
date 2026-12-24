// SPDX-License-Identifier: GPL-3.0-or-later
// open_files.cpp: see open_files.h
#include "open_files.h"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <system_error>
#include <thread>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace psp_files {
namespace {

// NEW: a file that is being written. WHOLE: one that is finished, but another program held the old one, so that it couldn't take its
// place; the next start puts it there
const char NEW[] = ".recomparch-new", WHOLE[] = ".recomparch-whole";
const int BUSY = 30, MORE = 6;      // pictures: written to in the last half second; the next of several files may follow

struct Open {
	fs::path path;
	bool write = false, beside = false, wrote = false, failed = false;
	int quiet = 0;                  // pictures since it was opened or written to
};
std::recursive_mutex g_lock;        // (PPSSPP reads and writes some files on a thread of its own)
std::map<unsigned, Open> g_open;
int g_closed = MORE;                // pictures since a file that was written to was closed
enum { PLAYING, STOPPED, ENDED } g_state = PLAYING;

fs::path from_utf8(const std::string &text)
{
	try { return fs::path(std::u8string(text.begin(), text.end())).lexically_normal(); }
	catch (const std::exception &) { return {}; }       // (not UTF-8: Windows has no such name)
}
std::string to_utf8(const fs::path &path)
{
	const std::u8string u = path.u8string();
	return { u.begin(), u.end() };
}
fs::path with(fs::path path, const char *ending) { return path += ending; }
bool ends_with(const std::string &name, const char *ending) { return name.size() > strlen(ending) && name.compare(name.size() - strlen(ending), std::string::npos, ending) == 0; }

// (the memory stick doesn't tell large letters from small ones)
bool same(const fs::path &a, const fs::path &b)
{
	auto x = a.begin(), y = b.begin();
	for (; x != a.end() && y != b.end(); ++x, ++y)
		if (!same_name(to_utf8(*x), to_utf8(*y))) return false;
	return x == a.end() && y == b.end();
}
bool inside(const fs::path &path, const fs::path &folder)
{
	auto x = path.begin(), y = folder.begin();
	for (; x != path.end() && y != folder.end() && !y->empty(); ++x, ++y)
		if (!same_name(to_utf8(*x), to_utf8(*y))) return false;
	return y == folder.end() || y->empty();
}
const Open *made(const fs::path &path)      // its new contents lie beside it
{
	for (const auto &[handle, o] : g_open)
		if (o.beside && same(o.path, path)) return &o;
	return nullptr;
}

bool replace(const fs::path &from, const fs::path &to)
{
#ifdef _WIN32
	// (a virus scanner or a backup program may hold a file for a moment)
	for (int i = 0; i < 40; i++)
	{
		if (MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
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
bool may_be_written(const fs::path &path)
{
#ifdef _WIN32
	FILE *f = _wfopen(path.c_str(), L"r+b");
#else
	FILE *f = fopen(path.c_str(), "r+b");
#endif
	return f && fclose(f) == 0;
}

// (so that after a power cut the name can't be there with nothing in it)
void to_disk(const fs::path &path)
{
#ifdef _WIN32
	const HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (h != INVALID_HANDLE_VALUE) { FlushFileBuffers(h); CloseHandle(h); }
#else
	const int f = open(path.c_str(), O_WRONLY | O_CLOEXEC);
	if (f >= 0) { fsync(f); close(f); }
#endif
}

void put_in_place(const fs::path &path)
{
	const fs::path beside = with(path, NEW);
	to_disk(beside);
	if (replace(beside, path)) return;
	fprintf(stderr, "PSP: a file couldn't be put in its place, another program may hold it; the next start tries again\n");
	std::error_code e;
	fs::rename(beside, with(path, WHOLE), e);
}
}

bool same_name(const std::string &a, const std::string &b)
{
	const auto low = [](char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; };
	return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [&](char x, char y) { return low(x) == low(y); });
}

void start(const std::string &stick)
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	g_open.clear();
	g_closed = MORE;
	g_state = PLAYING;
	std::error_code e;
	std::vector<fs::path> left;
	for (fs::recursive_directory_iterator it(from_utf8(stick), fs::directory_options::skip_permission_denied, e), end; !e && it != end; it.increment(e))
	{
		const std::string name = to_utf8(it->path().filename());
		std::error_code no;
		if ((ends_with(name, NEW) || ends_with(name, WHOLE)) && it->is_regular_file(no)) left.push_back(it->path());
	}
	for (const fs::path &path : left)
	{
		const std::string name = to_utf8(path.filename());
		if (ends_with(name, WHOLE)) replace(path, path.parent_path() / from_utf8(name.substr(0, name.size() - strlen(WHOLE))));
		else fs::remove(path, e);
	}
}

Way way(const std::string &name, bool write, bool create, bool empty, bool must_be_new)
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	const Way itself = { "", false }, beside = { NEW, false };
	const fs::path path = from_utf8(name);
	if (path.empty()) return itself;
	if (made(path)) return beside;                          // (one file, however often it is open)
	std::error_code e;
	const fs::file_status status = fs::status(path, e);
	const bool there = fs::exists(status);
	if (!write || (there && (!fs::is_regular_file(status) || !empty || (create && must_be_new))) || (!there && !create)) return itself;
	if (!fs::is_directory(path.parent_path(), e) || to_utf8(path.filename()).size() > 200) return itself;
	for (const auto &[handle, o] : g_open)
		if (same(o.path, path)) return itself;              // (somebody reads or changes the old one)
	const fs::path fresh = with(path, NEW);
	fs::remove(fresh, e);
	if (there)
	{
		// The old contents come along: PPSSPP empties a file only when it is closed, because a PSP's program can still find them.
		if (!may_be_written(path)) return itself;           // (and is told so)
		if (!fs::copy_file(path, fresh, e))
		{
			fs::remove(fresh, e);
			return { "", true };
		}
	}
	return beside;
}

void opened(unsigned handle, const std::string &path, bool write, const Way &way)
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	Open &o = g_open[handle] = {};
	o.path = from_utf8(path);
	o.write = write;
	if (!*way.ending) return;
	if (const Open *first = made(o.path)) o.path = first->path, o.failed = first->failed, o.wrote = first->wrote;
	o.beside = true;
}

void failed(const std::string &path, const Way &way)
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	std::error_code e;
	if (*way.ending && !made(from_utf8(path))) fs::remove(with(from_utf8(path), way.ending), e);
}

void written(unsigned handle, bool whole)
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	const auto it = g_open.find(handle);
	if (it == g_open.end()) return;
	it->second.quiet = 0;
	for (auto &[other, o] : g_open)
		if (other == handle || (o.beside && it->second.beside && same(o.path, it->second.path)))
		{
			o.wrote = true;
			o.failed |= !whole;
		}
}

void closed(unsigned handle)
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	const auto it = g_open.find(handle);
	if (it == g_open.end()) return;
	const Open o = it->second;
	g_open.erase(it);
	if (o.write) g_closed = 0;
	if (!o.beside || made(o.path)) return;                  // (the last one that has it open puts it there)
	std::error_code e;
	const bool cut = g_state == STOPPED && (o.quiet < BUSY || !o.wrote) && fs::exists(o.path, e);
	if (o.failed || cut) fs::remove(with(o.path, NEW), e);  // (the old one stays; if writing failed, the program was told)
	else put_in_place(o.path);
}

std::string real(const std::string &path)
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	if (g_open.empty()) return path;
	const Open *o = made(from_utf8(path));
	return o ? to_utf8(with(o->path, NEW)) : path;
}

bool busy(const std::string &path)
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	const fs::path p = from_utf8(path);
	return std::any_of(g_open.begin(), g_open.end(), [&](const auto &o) { return o.second.beside && inside(o.second.path, p); });
}

void tick()
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	for (auto &[handle, o] : g_open)
		if (o.quiet < BUSY) o.quiet++;
	if (g_closed < MORE) g_closed++;
}

bool writing()
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	return g_closed < MORE || std::any_of(g_open.begin(), g_open.end(), [](const auto &o) { return o.second.write && o.second.quiet < BUSY; });
}

void stopping(bool ended)
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	g_state = ended ? ENDED : STOPPED;
}

unsigned long long size_of(const std::string &folder, const std::string &name)
{
	std::error_code e;
	const uintmax_t size = fs::file_size(from_utf8(folder) / from_utf8(name), e);
	return e ? 0 : size;
}

std::string place_of(const std::string &folder, const std::string &name, bool &hidden)
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	hidden = ends_with(name, NEW) || ends_with(name, WHOLE);
	if (!ends_with(name, NEW)) return {};
	const std::string place = name.substr(0, name.size() - strlen(NEW));
	return made(from_utf8(folder) / from_utf8(place)) ? place : std::string();
}

}
