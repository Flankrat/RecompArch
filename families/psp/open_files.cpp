// SPDX-License-Identifier: GPL-3.0-or-later
// open_files.cpp: see open_files.h
#include "open_files.h"
#include "platform/save_file.h"

#include <chrono>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <list>
#include <map>
#include <memory>
#include <set>
#include <system_error>

namespace fs = std::filesystem;

namespace psp_files {
namespace {

// OURS marks what is ours beside a file. NEW: its new contents. PUT: a copy of them on its way to the place of a file that stays open
const char OURS[] = ".recomparch-", NEW[] = ".recomparch-new", PUT[] = ".recomparch-put";
const int BUSY = 30, MORE = 6;      // pictures: written to in the last half second; the next of several files may follow
const int EVERY = 300;              // pictures, five seconds: a file that stays open is put in its place, a deleted one goes for good
const int LONG = 1800;              // the first time for one that was begun empty over an older one
const int PATIENCE = 200;           // ms: how long the game stands still while another program holds a file. It is tried again later
const uintmax_t NO_SAVE = 256ull << 20;

struct Change {                     // of a file's contents, which lie elsewhere
	fs::path path, where;
	bool counts = false;            // also if nothing is written: it is new, or was emptied
	bool over = false;              // it was begun empty, and there is an older one
	bool wrote = false, failed = false, dirty = false;
	bool kept = false;              // the program keeps it open: an earlier state of it is in its place
	bool whole = false;             // finished, but another program kept it out of its place
	int quiet = 0, age = 0;         // pictures since it was opened or written to; since it was opened or put in its place
	long long end = -1;
};
struct Open {
	fs::path path;
	bool write = false, beside = false;
	int quiet = 0;
};
struct Deleted {
	fs::path path;
	std::string which;              // (if it is another file by now, e.g. from the save dialog, it isn't deleted any more)
	int age = 0;
};
std::chrono::steady_clock::time_point g_until;     // (hurry)
bool g_hurry = false;
std::recursive_mutex g_lock;        // (PPSSPP reads and writes some files on a thread of its own)
std::list<Change> g_changes;
std::map<unsigned, Open> g_open;
std::list<Deleted> g_deleted;
int g_closed = MORE;                // pictures since a file that was written to was closed
enum { PLAYING, STOPPED, ENDED } g_state = PLAYING;
struct Said { std::string text; bool warning; };
std::deque<Said> g_said;
std::set<fs::path> g_trouble;       // (the player is told once until it works again)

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
fs::path with(fs::path path, const std::string &ending) { return path += ending; }
bool ours(const fs::path &path) { return to_utf8(path.filename()).find(OURS) != std::string::npos || SaveFile_IsHelper(path); }
void say(const std::string &text, bool warning) { if (g_said.size() < 8) g_said.push_back({ text, warning }); }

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
Change *change_of(const fs::path &path)
{
	for (Change &c : g_changes)
		if (same(c.path, path)) return &c;
	return nullptr;
}
void remove_file(const fs::path &path)      // (never a folder)
{
	std::error_code e;
	if (fs::is_regular_file(fs::symlink_status(path, e))) fs::remove(path, e);
}
// Which file has this name now: its size and time. "": none, or no file
std::string which(const fs::path &path)
{
	std::error_code e;
	if (!fs::is_regular_file(fs::status(path, e))) return {};
	const uintmax_t size = fs::file_size(path, e);
	if (e) return {};
	const auto time = fs::last_write_time(path, e);
	return e ? std::string() : std::to_string(size) + " " + std::to_string((long long)time.time_since_epoch().count());
}
int patience()
{
	if (!g_hurry) return PATIENCE;
	const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(g_until - std::chrono::steady_clock::now()).count();
	return left < 0 ? 0 : left < PATIENCE ? (int)left : PATIENCE;
}
void drop(const Change *change)
{
	for (auto &[handle, o] : g_open)                    // (who reads it has the file that is in its place now)
		if (!o.write && same(o.path, change->path)) o.beside = false;
	g_changes.remove_if([&](const Change &c) { return &c == change; });
}
Deleted *deleted(const fs::path &path)
{
	for (auto d = g_deleted.begin(); d != g_deleted.end(); ++d)
		if (same(d->path, path))
		{
			if (which(d->path) == d->which) return &*d;
			g_deleted.erase(d);
			break;
		}
	return nullptr;
}
void not_deleted(const fs::path &path) { g_deleted.remove_if([&](const Deleted &d) { return same(d.path, path); }); }
void gone_for_good(const Deleted &d)
{
	if (which(d.path) != d.which) return;
	SaveFile_Forget(d.path);
	remove_file(d.path);
}
bool has_writer(const fs::path &path)
{
	return std::any_of(g_open.begin(), g_open.end(), [&](const auto &o) { return o.second.write && o.second.beside && same(o.second.path, path); });
}
bool may_be_written(const fs::path &path)
{
	FILE *f = SaveFile_Open(path, "r+b");
	return f && fclose(f) == 0;
}
uintmax_t size_now(const fs::path &path)
{
	std::error_code e;
	const uintmax_t size = fs::file_size(path, e);
	return e ? 0 : size;
}

bool commit(const fs::path &from, const fs::path &to, int wait_ms)
{
	std::string why;
	if (SaveFile_Commit(from, to, &why, { .keep = true, .wait_ms = wait_ms }))
	{
		not_deleted(to);
		g_trouble.erase(to);
		return true;
	}
	if (g_trouble.insert(to).second) say("A file couldn't be saved (" + to_utf8(to.filename()) + "): " + why + ".", true);
	return false;
}
// It is finished, but couldn't take its place: until it can, the program sees it where save_file.h has put it
void see_kept(const fs::path &path)
{
	if (change_of(path)) return;
	for (const SaveFileFound &f : SaveFile_Recover(path, 0))
	{
		if (f.state == SaveFileFound::Restored) { not_deleted(path); g_trouble.erase(path); }
		if (f.state != SaveFileFound::Waiting) continue;
		std::error_code e;
		Change c;
		c.path = path;
		c.where = path.parent_path() / f.file.filename();
		if (!fs::exists(c.where, e)) c.where = f.file;     // (the file is a link to one elsewhere)
		c.whole = true;
		g_changes.push_back(c);
		not_deleted(path);
		return;
	}
}
void throw_away(const Change *change)
{
	const Change c = *change;
	drop(change);
	remove_file(c.where);
	if (c.failed) not_deleted(c.path);      // (there was no room for the new one, so the old one is all there is)
	see_kept(c.path);
}

// The last one who may write has closed it
void finish(const Change *change)
{
	const Change c = *change;
	const bool cut = g_state == STOPPED && !c.kept && (c.over || c.quiet < BUSY || !c.wrote);
	if (!(c.counts || c.wrote) || c.failed || cut) return throw_away(change);
	drop(change);
	if (!commit(c.where, c.path, patience())) see_kept(c.path);
}

// The first `end` bytes of a file (-1: all), on the disk itself
bool copy_file(const fs::path &from, const fs::path &to, long long end)
{
	FILE *in = SaveFile_Open(from, "rb"), *out = in ? SaveFile_Open(to, "wb") : nullptr;
	std::vector<char> part(1 << 16);
	bool good = out != nullptr;
	for (size_t n = 1; good && n && end; end -= end < 0 ? 0 : (long long)n)
	{
		n = fread(part.data(), 1, end < 0 || end > (long long)part.size() ? part.size() : (size_t)end, in);
		good = fwrite(part.data(), 1, n, out) == n;
	}
	good = good && !ferror(in) && SaveFile_Flush(out);
	if (in) fclose(in);
	if (out) good = fclose(out) == 0 && good;
	if (!good) remove_file(to);
	return good;
}

// It stays open: what was written so far takes its place, and the program goes on in the file beside it
void put_so_far(Change &c)
{
	const fs::path copy = with(c.path, PUT);
	const uintmax_t size = c.end >= 0 ? (uintmax_t)c.end : size_now(c.where);
	c.age = c.over && !c.kept ? LONG - EVERY : 0;               // (the next time is in five seconds, either way)
	if (size > NO_SAVE || (c.over && !c.kept && size < size_now(c.path))) return;
	if (!copy_file(c.where, copy, c.end)) return;               // (no room: the old one stays)
	if (!commit(copy, c.path, 0)) return;
	c.age = 0;
	c.kept = true;
	c.dirty = false;
}
}

std::recursive_mutex &lock() { return g_lock; }

static std::vector<std::unique_ptr<SaveWriting>> g_together;    // (with the lock, so all of one thread's)
Together::Together() { g_lock.lock(); g_together.push_back(std::make_unique<SaveWriting>()); }
Together::~Together() { g_together.pop_back(); g_lock.unlock(); }

bool same_name(const std::string &a, const std::string &b)
{
	const auto low = [](char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; };
	return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [&](char x, char y) { return low(x) == low(y); });
}

void start(const std::string &stick)
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	g_open.clear();
	g_changes.clear();
	g_deleted.clear();
	g_trouble.clear();
	g_closed = MORE;
	g_state = PLAYING;
	g_hurry = false;
	std::error_code e, no;
	std::vector<fs::path> left;
	std::set<fs::path> folders;
	for (fs::recursive_directory_iterator it(from_utf8(stick), fs::directory_options::skip_permission_denied, e), end; !e && it != end; it.increment(e))
	{
		if (!it->is_regular_file(no)) continue;
		if (to_utf8(it->path().filename()).find(OURS) != std::string::npos) left.push_back(it->path());
		else if (SaveFile_IsHelper(it->path())) folders.insert(it->path().parent_path());
	}
	for (const fs::path &path : left) remove_file(path);
	for (const fs::path &folder : folders)
		for (const SaveFileFound &f : SaveFile_RecoverFolder(folder))
		{
			const std::string name = to_utf8(f.save.filename());
			if (f.state == SaveFileFound::Restored) say("A file that couldn't be saved in the last session is in its place now (" + name + ").", false);
			if (f.state == SaveFileFound::NotUsed)
				say("A file from an earlier session wasn't used, because " + name + " was changed since. It is kept beside it (" + to_utf8(f.file.filename()) + ").", true);
			if (f.state != SaveFileFound::Waiting) continue;
			say("Another program still has a file of this game open (" + name + "). The game uses the newer one that is kept beside it.", true);
			g_trouble.insert(f.save);
			see_kept(f.save);
		}
}

Way way(const std::string &name, bool write, bool create, bool empty, bool must_be_new)
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	fs::path path = from_utf8(name);
	if (path.empty()) return {};
	const auto named = [](const fs::path &file) { Way w; w.name = to_utf8(file.filename()); return w; };
	const Change *c = change_of(path);
	const Deleted *d = c ? nullptr : deleted(path);
	if (!write)
	{
		Way w = c ? named(c->where) : Way();
		w.missing = d != nullptr;
		return w;
	}
	if (c && (!c->whole || (create && must_be_new))) return named(c->where);        // (one file, however often it is open)
	if (c) path = c->path;
	if (d) path = d->path;
	const fs::path from = c ? c->where : path;
	std::error_code e;
	const fs::file_status status = fs::status(from, e);
	const bool there = !d && fs::exists(status);
	if (!there && !create) { Way w; w.missing = d != nullptr; return w; }
	if (there && (!fs::is_regular_file(status) || (create && must_be_new))) return {};
	if (!fs::is_directory(path.parent_path(), e) || to_utf8(path.filename()).size() > 200) return {};
	if (there && size_now(from) > NO_SAVE) return {};
	if (there && !c && !may_be_written(path)) return {};    // (and is told so)
	const fs::path fresh = with(path, NEW);
	remove_file(fresh);
	// The old contents come along, also if the file is emptied: PPSSPP does that only when it is closed, because a PSP's program can
	// still find them.
	if (there && !fs::copy_file(from, fresh, e))
	{
		remove_file(fresh);
		Way w;
		w.refused = true;
		return w;
	}
	if (c) drop(c);                                         // (what is kept stays there until this one is through)
	Change n;
	n.path = path;
	n.where = fresh;
	n.counts = !there || empty;
	n.over = d || (there && empty);
	g_changes.push_back(n);
	return named(fresh);
}

void opened(unsigned handle, const std::string &path, bool write, const Way &way)
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	Open &o = g_open[handle] = {};
	o.path = from_utf8(path);
	o.write = write;
	o.beside = !way.name.empty();
	Change *c = o.beside && write ? change_of(o.path) : nullptr;
	if (c) c->quiet = 0;
}

void failed(const std::string &path)
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	const fs::path p = from_utf8(path);
	const Change *c = change_of(p);
	if (c && !c->whole && !has_writer(p)) throw_away(c);
}

bool follows(unsigned handle, const std::string &path)
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	const auto it = g_open.find(handle);
	const fs::path p = from_utf8(path);
	if (it == g_open.end() || it->second.write || it->second.beside || !same(it->second.path, p) || !change_of(p)) return false;
	return it->second.beside = true;
}

void written(unsigned handle, bool whole, long long end)
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	const auto it = g_open.find(handle);
	if (it == g_open.end()) return;
	it->second.quiet = 0;
	Change *c = it->second.beside ? change_of(it->second.path) : nullptr;
	if (!c) return;
	c->quiet = 0;
	c->wrote = c->dirty = true;
	c->failed |= !whole;
	if (end >= 0) c->end = end;
}

void closed(unsigned handle)
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	const auto it = g_open.find(handle);
	if (it == g_open.end()) return;
	const Open o = it->second;
	g_open.erase(it);
	if (!o.write) return;
	g_closed = 0;
	Change *c = o.beside ? change_of(o.path) : nullptr;
	if (!c || c->whole) return;
	c->end = -1;                                            // (PPSSPP has cut it)
	if (!has_writer(o.path)) finish(c);
}

Done remove(const std::string &name)
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	fs::path path = from_utf8(name);
	std::error_code e;
	if (path.empty()) return Done::NotOurs;
	if (const Change *c = change_of(path))
	{
		if (!c->whole) return Done::No;                     // (as on Windows, which can't while it is open)
		path = c->path;
		const fs::path where = c->where;
		drop(c);
		remove_file(where);
		if (!fs::exists(path, e)) return Done::Yes;
	}
	if (deleted(path)) return Done::No;
	if (!fs::is_regular_file(fs::symlink_status(path, e))) return Done::NotOurs;
	Deleted d;
	d.path = path;
	d.which = which(path);
	if (d.which.empty()) return Done::NotOurs;
	g_deleted.push_back(d);
	return Done::Yes;
}

Done rename(const std::string &name, const std::string &new_name)
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	fs::path from = from_utf8(name), to = from_utf8(new_name);
	if (from.empty() || to.empty()) return Done::NotOurs;
	for (const Change &c : g_changes)
		if ((!c.whole && inside(c.path, from)) || same(c.path, to)) return Done::No;
	if (deleted(from)) return Done::No;
	std::error_code e;
	const Deleted *d = deleted(to);
	if (d) to = d->path;
	else if (fs::exists(to, e)) return Done::No;
	const Change *kept = change_of(from);
	if (!kept && !fs::is_regular_file(fs::symlink_status(from, e)))
	{
		// a folder: what was deleted in it goes for good, and so does a file that had its new name
		for (auto i = g_deleted.begin(); i != g_deleted.end();)
			if (inside(i->path, from) || same(i->path, to)) { gone_for_good(*i); i = g_deleted.erase(i); }
			else ++i;
		return Done::NotOurs;
	}
	const fs::path file = kept ? kept->where : from;
	SaveFile_Forget(to);                                    // (there is no such file for the program)
	if (FILE *f = SaveFile_Open(file, "r+b")) { SaveFile_Flush(f); fclose(f); }
	std::string why;
	if (!SaveFile_Rename(file, to, &why, patience()))                   // (always a file: folders are PPSSPP's, above)
	{
		say("A file couldn't get its new name (" + to_utf8(to.filename()) + "): " + why + ".", true);
		return Done::No;
	}
	if (kept)
	{
		remove_file(kept->path);           // (the older one under the old name)
		drop(kept);
	}
	not_deleted(to);
	return Done::Yes;
}

std::string real(const std::string &path)
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	if (g_changes.empty() && g_deleted.empty()) return path;
	const fs::path p = from_utf8(path);
	if (const Change *c = change_of(p)) return to_utf8(c->where);
	const Deleted *d = deleted(p);
	return d ? to_utf8(with(d->path, NEW)) : path;
}

void tick()
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	for (auto &[handle, o] : g_open)
		if (o.quiet < BUSY) o.quiet++;
	if (g_closed < MORE) g_closed++;
	for (Change &c : g_changes)
		if (c.quiet < BUSY) c.quiet++;
	if (g_hurry)
	{
		// At Stop the console runs as fast as it can: two seconds may be minutes for the program, and nothing is settled by them
		for (Deleted &d : g_deleted) d.age++;
		return;
	}
	const SaveWriting writing;                              // (all that is due now, not only each file)
	std::vector<fs::path> placed;
	for (Change &c : g_changes)
	{
		if (++c.age < (c.over && !c.kept && !c.whole ? LONG : EVERY)) continue;
		if (!c.whole)
		{
			if (c.dirty && !c.failed) put_so_far(c);
			continue;
		}
		c.age = 0;
		SaveFile_Recover(c.path, 0);
		std::error_code e;
		if (!fs::exists(c.where, e)) placed.push_back(c.path);
	}
	for (const fs::path &path : placed)
	{
		g_trouble.erase(path);
		drop(change_of(path));
	}
	for (auto d = g_deleted.begin(); d != g_deleted.end();)
		if (++d->age >= EVERY && !change_of(d->path)) { gone_for_good(*d); d = g_deleted.erase(d); }    // (while a new one is written it stays)
		else ++d;
}

bool writing()
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	return g_closed < MORE || std::any_of(g_open.begin(), g_open.end(), [](const auto &o) { return o.second.write && o.second.quiet < BUSY; }) ||
	       std::any_of(g_deleted.begin(), g_deleted.end(), [](const Deleted &d) { return d.age < BUSY; });
}

void stopping(bool ended)
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	g_state = ended ? ENDED : STOPPED;
}

void hurry(int ms)
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	g_until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
	g_hurry = true;
}

void stopped()
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	if (g_state == ENDED)
		for (const Deleted &d : g_deleted) gone_for_good(d);
	g_deleted.clear();
	g_changes.clear();                                      // (what is whole waits under its name for the next start)
	g_open.clear();
}

bool tell(std::string &text, bool &warning)
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	if (g_said.empty()) return false;
	text = g_said.front().text;
	warning = g_said.front().warning;
	g_said.pop_front();
	return true;
}

unsigned long long size_of(const std::string &folder, const std::string &name) { return size_now(from_utf8(folder) / from_utf8(name)); }

std::string place_of(const std::string &folder, const std::string &name, bool &hidden)
{
	std::lock_guard<std::recursive_mutex> guard(g_lock);
	const fs::path path = from_utf8(folder) / from_utf8(name);
	hidden = ours(path);
	if (hidden)
	{
		for (const Change &c : g_changes)
			if (same(c.where, path)) return to_utf8(c.path.filename());
		return {};
	}
	hidden = !g_deleted.empty() && !change_of(path) && deleted(path);
	return {};
}

}
