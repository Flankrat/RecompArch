// SPDX-License-Identifier: GPL-3.0-or-later
// For test_psp_saves.py: families/psp/save_files.cpp alone, with a switch that breaks it at a chosen step.
//   save_run STICK write VALUE [die|fail|lose|again N]
//                                             a save of three files, all bytes VALUE; at the Nth step the program
//                                             ends, the step fails, or somebody takes the waiting files away (lose).
//                                             again: it fails, then another save is written into another folder.
//                                             Prints "saved" or "refused", and the steps
//   save_run STICK name FILE...               a save of these files, a byte each. "saved" or "refused"
//   save_run STICK many N                     a save of N files, the same
//   save_run STICK hold                       opens the stick, prints what start prints, waits for its input to end
//   save_run STICK reopen                     opens it, closes it, opens it again: prints both
//   save_run STICK padded HAVE                what copy_padded makes of HAVE bytes for 100
//   save_run STICK make                       the stick's full name, or "no" when it can't be used
//   save_run STICK writes LETTERS             a game's own files: o and O open one, w and W write, c and C close it, . is one
//                                             picture's time. Prints for each letter whether one is being written (1 or 0)
//   save_run STICK start                      what the next start does. Prints "ready", "in use", "waiting" or "aside"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

static int g_step, g_at = -1;
static bool g_die, g_on, g_lose;
static void lose_files();
static bool step()
{
	if (!g_on || ++g_step != g_at) return true;
	if (g_die) _Exit(9);
	if (g_lose) { lose_files(); return true; }
	return false;
}
#define PSP_SAVES_STEP() step()
#include "save_files.cpp"

static void lose_files()
{
	std::error_code e;
	std::filesystem::remove_all(psp_saves::waiting_folder(), e);
}
static const char *opened(const char *stick)
{
	const psp_saves::Stick how = psp_saves::open_stick(stick);
	return how == psp_saves::Stick::Ready ? "ready" : how == psp_saves::Stick::InUse ? "in use" : how == psp_saves::Stick::PutAside ? "aside" : "waiting";
}
static bool save(const std::string &folder, int value)
{
	const std::string some(5000, (char)value), many(60001, (char)value);
	psp_saves::Files files;
	files.add(folder + "PARAM.SFO", some.data(), some.size());
	files.add(folder + "DATA.BIN", many.data(), many.size());
	files.add(folder + "ICON0.PNG", some.data(), some.size());
	return files.commit();
}

int main(int argc, char **argv)
{
	if (argc < 3) return 2;
	if (!strcmp(argv[2], "make"))
	{
		const std::string name = psp_saves::make_stick(argv[1]);
		puts(name.empty() ? "no" : name.c_str());
		return 0;
	}
	if (!strcmp(argv[2], "padded"))
	{
		unsigned char from[300], to[104];
		const size_t have = (size_t)atoi(argv[3]);
		memset(from, 1, sizeof from);
		memset(to, 7, sizeof to);
		psp_saves::copy_padded(to, 100, have ? from : nullptr, have);
		for (const unsigned char c : to) putchar('0' + c);
		puts("");
		return 0;
	}
	const char *how = opened(argv[1]);
	if (!strcmp(argv[2], "start")) { puts(how); return 0; }
	if (!strcmp(argv[2], "hold")) { puts(how); fflush(stdout); while (getchar() != EOF) {} return 0; }
	if (!strcmp(argv[2], "reopen")) { psp_saves::close_stick(); printf("%s %s\n", how, opened(argv[1])); return 0; }
	if (argc < 4) return 2;
	if (!strcmp(argv[2], "writes"))
	{
		for (const char *p = argv[3]; *p; p++)
		{
			const unsigned file = *p < 'a' ? 2 : 1;
			if (*p == '.') psp_saves::tick();
			else if ((*p | 32) == 'o') psp_saves::file_opened(file);
			else if ((*p | 32) == 'w') psp_saves::file_written(file);
			else psp_saves::file_closed(file);
			putchar(psp_saves::writing() ? '1' : '0');
		}
		puts("");
		return 0;
	}
	if (!strcmp(argv[2], "name") || !strcmp(argv[2], "many"))
	{
		const bool many = argv[2][0] == 'm';
		psp_saves::Files files;
		for (int i = 0; i < (many ? atoi(argv[3]) : argc - 3); i++)
		{
			std::string name;       // (%xx: a byte)
			for (const char *p = many ? "F" : argv[3 + i]; *p; p++)
				if (*p == '%') { const char two[3] = { p[1], p[2], 0 }; name += (char)strtol(two, nullptr, 16); p += 2; }
				else name += *p;
			files.add("ms0:/PSP/SAVEDATA/TEST00001SLOT/" + name + (many ? std::to_string(i) : ""), "x", 1);
		}
		puts(files.commit() ? "saved" : "refused");
		return 0;
	}
	const std::string folder = "ms0:/PSP/SAVEDATA/TEST00001SLOT/";
	if (argc >= 6) { g_die = !strcmp(argv[4], "die"); g_lose = !strcmp(argv[4], "lose"); g_at = atoi(argv[5]); }
	g_on = true;
	const bool saved = save(folder, atoi(argv[3]));
	if (argc >= 6 && !strcmp(argv[4], "again") && !save("ms0:/PSP/SAVEDATA/TEST00001MORE/", 9)) return 3;
	printf("%s %d\n", saved ? "saved" : "refused", g_step);
	return 0;
}
