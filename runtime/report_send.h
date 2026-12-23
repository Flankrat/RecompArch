// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Sending reports to the developers, only when the player says so.
//
// A crash report (crash_report.h) stays in crash_reports/ on the player's PC. The next time
// the launcher opens, it shows the newest one not yet sent or declined, what is in it, and
// Send / Don't send. The launcher's "Report this game" makes a report of the game picked
// (its log, settings and, for an experimental game, its recipe) with what the player writes,
// and sends it the same way; so do a failed build of a game's code ("build": its log and,
// for another version of the disc, where that version's code is) and "Send the details of my
// version" for a disc that isn't supported ("version"). Sending goes to the project's Sentry
// (sentry-native, started only for that one send and closed again: nothing else is ever
// sent), with every file of the folder attached, and nothing that says who sends it: sentry-native
// would add an ID of this installation to every report, which is taken out. The player's folder,
// account and computer names are taken out of every file again before it goes, the player's own note
// excepted (minidump_private.h: a report from an older version can have them); a file that can't be
// cleaned stays here. A Windows crash's minidump.dmp goes as
// Sentry's minidump, which it turns into a stack trace with the program's debug files
// (uploaded for each release, tools/sentry_symbols.py); elsewhere stack.txt becomes one.
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

struct GameRelease;

// A report folder the player hasn't sent or declined yet
struct PendingReport
{
    std::filesystem::path dir;
    std::string kind;    // crash, fatal, hang, unclean, build, version, report (crash_report.h)
    std::string what;    // report.txt's "What happened"
    std::string game;    // report.txt's "Game"
    std::string when;    // report.txt's "When"
    std::vector<std::string> files;   // what sending attaches (folder-relative, '/')
};

// Whether this program can send reports (Windows, Linux and Android can); why not when it can't: a
// build made without a project to send them to
bool ReportSend_Available(std::string& why);
// The crash reports from the last two weeks not sent or declined yet, newest first; reports
// an older version of the program wrote (before an update) aren't among them (outdated.txt)
std::vector<PendingReport> ReportSend_Pending();
// Reads one report folder (its kind, what happened, game, the files sending attaches)
PendingReport ReportSend_Read(const std::filesystem::path& dir);
// Sends a report folder with the player's note (may be empty): blocking, call it from a
// worker thread. Marks the folder sent (sent.txt) when it worked. result: what to show.
bool ReportSend_Send(const std::filesystem::path& dir, const std::string& note, std::string& result);
// The player chose not to send it (declined.txt): it isn't offered again
void ReportSend_Decline(const std::filesystem::path& dir);
// "Report this game": a new report folder (kind "report") for this installed release, with
// the log, settings and an experimental game's recipe; empty if it couldn't be written
std::filesystem::path ReportSend_MakeGameReport(const GameRelease& release, const std::string& dataDir);
// Building this release's code failed (message: why, the build's status): a "build" report
// with the build's log, which version of the disc is installed and, when the build noted it,
// where that version's code is (tools/layout_report.py); empty if it couldn't be written
std::filesystem::path ReportSend_MakeBuildReport(const GameRelease& release, const std::string& dataDir,
                                                 const std::string& message);
// The installed disc is a version that isn't supported (problem: install/verify.h's words): a
// "version" report with which version it is and where its code is (GameBuild_StartLayout
// notes that first)
std::filesystem::path ReportSend_MakeVersionReport(const GameRelease& release, const std::string& dataDir,
                                                   const std::string& problem);
