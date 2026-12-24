// SPDX-License-Identifier: GPL-3.0-or-later
// For test_psp_open_files.py: families/psp/open_files.cpp alone, with a small stand-in for PPSSPP's file system.
//   open_run STICK STEP...      starts with that memory stick, then does each step and prints a word for some:
//     open:H:NAME:FLAGS   as number H; w write, c make it, t empty it, x only if it is new. Prints "H" or "no" or "full"
//     write:H:TEXT        at the end of what was written    short:H    a write that failed
//     close:H             the PC's file is closed, then open_files is told
//     tick:N              N pictures go by     stop / ended    the console is switched off, by the player or by the program
//     writing  busy:NAME  prints 1 or 0        list   the stick's files as the program sees them, with their sizes
//     read:NAME           what the program would find in it     die   the process ends here
#include "open_files.cpp"

#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>

struct File { FILE *f; long size; bool empty; };
struct Info { std::string name; unsigned long long size; bool operator<(const Info &o) const { return name < o.name; } };

int main(int argc, char **argv)
{
	if (argc < 2) return 2;
	const std::string stick = argv[1];
	std::map<unsigned, File> open;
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
			// (PPSSPP finds a name whose letters have another size)
			const std::string now = psp_files::real(path);
			const fs::path pc = psp_files::from_utf8(now != path ? now : path + way.ending);
			const bool there = fs::exists(pc);
			FILE *f = there && has('c') && has('x') ? nullptr : there ? fopen(pc.string().c_str(), has('w') ? "r+b" : "rb") : has('c') ? fopen(pc.string().c_str(), "w+b") : nullptr;
			if (!f) { psp_files::failed(path, way); puts("no"); continue; }
			psp_files::opened(h, path, has('w'), way);
			open[h] = { f, 0, has('t') };
			printf("%u\n", h);
		}
		else if (what == "write")
		{
			fwrite(p[2].data(), 1, p[2].size(), open[h].f);
			fflush(open[h].f);
			open[h].size += (long)p[2].size();
			psp_files::written(h, true);
		}
		else if (what == "short") psp_files::written(h, false);
		else if (what == "close")
		{
			// (PPSSPP: "the PSP truncates weirdly", at the end)
			const fs::path pc = psp_files::with(psp_files::g_open[h].path, psp_files::g_open[h].beside ? psp_files::NEW : "");
			fclose(open[h].f);
			if (open[h].empty) fs::resize_file(pc, (uintmax_t)open[h].size);
			open.erase(h);
			psp_files::closed(h);
		}
		else if (what == "tick") for (unsigned n = 0; n < h; n++) psp_files::tick();
		else if (what == "stop") psp_files::stopping(false);
		else if (what == "ended") psp_files::stopping(true);
		else if (what == "writing") puts(psp_files::writing() ? "1" : "0");
		else if (what == "busy") puts(psp_files::busy(stick + "/" + p[1]) ? "1" : "0");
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
		else if (what == "die") { fflush(stdout); std::_Exit(9); }
		else return 2;
	}
	return 0;
}
