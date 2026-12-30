// SPDX-License-Identifier: GPL-3.0-or-later
// For test_psp_open_files.py: families/psp/open_files.cpp alone, with a small stand-in for PPSSPP's file system.
//   open_run STICK STEP...      starts with that memory stick, then does each step and prints a word for some:
//     open:H:NAME:FLAGS   as number H; w write, c make it, t empty it, x only if it is new. Prints "H" or "no" or "full"
//     write:H:TEXT        at the end of what was written    short:H    a write that failed
//     close:H             the PC's file is closed, then open_files is told
//     tick:N              N pictures go by
//     hurry:MS            all waiting together takes no longer
//     off / ended         the console is switched off, by the player or by the program: what is open is closed
//     asked               as ended, but the program has been asked to end before the first file is closed (platform/save_gate.h)
//     remove:NAME  rename:NAME:NEW    print 1 or 0
//     writing  exists:NAME   print 1 or 0      list   the stick's files as the program sees them, with their sizes
//     read:NAME           what the program would find in it     more:H   the rest of the open file H
//     held:NAME           another program has this file open from now on ("": it lets go)      told   what the player was told
//     die                 the process ends here
#include "open_files.cpp"

#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>

struct File { FILE *f; std::string path; long size; bool empty, write; };
struct Info { std::string name; unsigned long long size; bool operator<(const Info &o) const { return name < o.name; } };
static std::string s_held;

int main(int argc, char **argv)
{
	if (argc < 2) return 2;
	const std::string stick = argv[1];
	std::map<unsigned, File> open;
	const auto close = [&](unsigned h) {
		// (PPSSPP: "the PSP truncates weirdly", at the end)
		File &file = open[h];
		const fs::path pc = psp_files::from_utf8(psp_files::real(file.path));
		if (file.empty) { fflush(file.f); fs::resize_file(pc, (uintmax_t)file.size); }
		fclose(file.f);
		open.erase(h);
		psp_files::closed(h);
	};
	const auto off = [&](bool ended) {
		psp_files::stopping(ended);
		while (!open.empty()) close(open.begin()->first);
		psp_files::stopped();
	};
	g_saveFileFailRename = [](const fs::path &, const fs::path &to) { return !s_held.empty() && to.filename() == s_held; };
	if (const char *held = getenv("HELD")) s_held = held;
	psp_files::start(stick);
	for (int i = 2; i < argc; i++)
	{
		std::vector<std::string> p;
		for (std::string s = argv[i];;)
		{
			const size_t at = s.find(':');
			p.push_back(s.substr(0, at));
			if (at == std::string::npos) break;
			s = s.substr(at + 1);
		}
		const std::string &what = p[0];
		const unsigned h = p.size() > 1 ? (unsigned)atoi(p[1].c_str()) : 0;
		if (what == "open")
		{
			const std::string path = stick + "/" + p[2];
			const auto has = [&](char c) { return p[3].find(c) != std::string::npos; };
			const psp_files::Way way = psp_files::way(path, has('w'), has('c'), has('t'), has('x'));
			if (way.refused) { puts("full"); continue; }
			const fs::path pc = psp_files::from_utf8(way.name.empty() ? path : path.substr(0, path.rfind('/') + 1) + way.name);
			const bool there = fs::exists(pc);
			FILE *f = way.missing || (there && has('c') && has('x')) ? nullptr : there ? SaveFile_Open(pc, has('w') ? "r+b" : "rb") : has('c') ? SaveFile_Open(pc, "w+b") : nullptr;
			if (!f) { psp_files::failed(path); puts("no"); continue; }
			psp_files::opened(h, path, has('w'), way);
			open[h] = { f, path, 0, has('t'), has('w') };
			for (auto &[other, file] : open)
				if (has('w') && psp_files::follows(other, path))
				{
					const long at = ftell(file.f);
					fclose(file.f);
					file.f = SaveFile_Open(psp_files::from_utf8(psp_files::real(path)), "rb");
					fseek(file.f, at, SEEK_SET);
				}
			printf("%u\n", h);
		}
		else if (what == "write")
		{
			fwrite(p[2].data(), 1, p[2].size(), open[h].f);
			fflush(open[h].f);
			open[h].size += (long)p[2].size();
			psp_files::written(h, true, open[h].empty ? open[h].size : -1);
		}
		else if (what == "short") psp_files::written(h, false, -1);
		else if (what == "close") close(h);
		else if (what == "more")
		{
			std::string all;
			fseek(open[h].f, 0, SEEK_CUR);
			for (int c; (c = fgetc(open[h].f)) != EOF;) all += (char)c;
			puts(all.c_str());
		}
		else if (what == "tick") for (unsigned n = 0; n < h; n++) psp_files::tick();
		else if (what == "hurry") psp_files::hurry((int)h);
		else if (what == "off" || what == "ended") off(what == "ended");
		else if (what == "asked")
		{
			const psp_files::Together together;
			SaveGate_Close(g_saveGate);
			off(true);
		}
		else if (what == "writing") puts(psp_files::writing() ? "1" : "0");
		else if (what == "remove")
		{
			const std::string path = stick + "/" + p[1];
			const psp_files::Done done = psp_files::remove(path);
			puts(done == psp_files::Done::Yes || (done == psp_files::Done::NotOurs && fs::remove(psp_files::from_utf8(path))) ? "1" : "0");
		}
		else if (what == "rename")
		{
			const std::string from = stick + "/" + p[1], to = stick + "/" + p[2];
			const psp_files::Done done = psp_files::rename(from, to);
			std::error_code e;
			if (done == psp_files::Done::NotOurs) fs::rename(psp_files::from_utf8(from), psp_files::from_utf8(to), e);
			puts(done == psp_files::Done::Yes || (done == psp_files::Done::NotOurs && !e) ? "1" : "0");
		}
		else if (what == "exists") puts(fs::exists(psp_files::from_utf8(psp_files::real(stick + "/" + p[1]))) ? "1" : "0");
		else if (what == "read")
		{
			std::ifstream f(psp_files::from_utf8(psp_files::real(stick + "/" + p[1])), std::ios::binary);
			puts(std::string(std::istreambuf_iterator<char>(f), {}).c_str());
		}
		else if (what == "list")
		{
			std::vector<Info> all;
			for (const auto &e : fs::directory_iterator(psp_files::from_utf8(stick)))
				all.push_back({ psp_files::to_utf8(e.path().filename()), e.is_regular_file() ? (unsigned long long)e.file_size() : 0 });
			std::sort(all.begin(), all.end());
			psp_files::listing(stick, all);
			for (const Info &f : all) printf("%s=%llu ", f.name.c_str(), f.size);
			puts("");
		}
		else if (what == "held") s_held = p[1];
		else if (what == "told")
		{
			std::string text;
			bool warning;
			while (psp_files::tell(text, warning)) printf("%s %s\n", warning ? "warning" : "info", text.c_str());
		}
		else if (what == "die") { fflush(stdout); std::_Exit(9); }
		else return 2;
	}
	return 0;
}
