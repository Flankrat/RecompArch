// SPDX-License-Identifier: GPL-3.0-or-later
// For test_psp_saves.py: families/psp/save_files.cpp alone, with a switch that breaks it at a chosen step.
//   save_run STICK write VALUE [die|fail N]   a save of three files, all bytes VALUE; the Nth step ends the
//                                             program or fails. Prints "saved" or "refused", and the steps
//   save_run STICK make                       the stick's full name, or "no" when it can't be used
//   save_run STICK start                      what the next start does. Prints "ready" or "waiting"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

static int g_step, g_at = -1;
static bool g_die, g_on;
static bool step()
{
	if (!g_on || ++g_step != g_at) return true;
	if (g_die) _Exit(9);
	return false;
}
#define PSP_SAVES_STEP() step()
#include "save_files.cpp"

int main(int argc, char **argv)
{
	if (argc < 3) return 2;
	if (!strcmp(argv[2], "make"))
	{
		const std::string name = psp_saves::make_stick(argv[1]);
		puts(name.empty() ? "no" : name.c_str());
		return 0;
	}
	const bool ready = psp_saves::open_stick(argv[1]);
	if (!strcmp(argv[2], "start")) { puts(ready ? "ready" : "waiting"); return 0; }
	if (argc < 4) return 2;
	const std::string folder = "ms0:/PSP/SAVEDATA/TEST00001SLOT/", some(5000, (char)atoi(argv[3])), many(60001, (char)atoi(argv[3]));
	if (argc >= 6) { g_die = !strcmp(argv[4], "die"); g_at = atoi(argv[5]); }
	g_on = true;
	bool saved;
	{
		psp_saves::Files files;
		files.add(folder + "PARAM.SFO", some.data(), some.size());
		files.add(folder + "DATA.BIN", many.data(), many.size());
		files.add(folder + "ICON0.PNG", some.data(), some.size());
		saved = files.commit();
	}
	printf("%s %d\n", saved ? "saved" : "refused", g_step);
	return 0;
}
