// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Updates from the project's GitHub releases (the hub; Help > Check for updates), the way
// Dolphin's updater works: the release lists every program file with its SHA-256; the hub
// compares that list with the program's own (update_files.json), downloads only the files that
// changed (their parts of the release's zip, or the whole zip when most changed), checks each
// one and writes a plan (update/plan.txt). At "Restart now" the hub starts
// RecompArch-Updater (tools/recomparch_updater) and quits; the updater replaces the files
// while nothing uses them, removes the ones the release no longer has, undoes everything if a
// step fails, and starts the hub again. The player's games, settings and saves aren't program
// files, so they stay.
//
// A newer release is a higher version number, or the same version built from another commit
// (a release redone under its version: a fix for players who already have it). Builds that
// aren't a release (a development build: its version isn't a plain vX.Y.Z) don't check by
// themselves.
#include <cstdint>
#include <string>

enum class UpdateState
{
    Idle,          // not checked
    Checking,
    UpToDate,
    Available,     // Updater_Info() says what
    Failed,        // Updater_Error() says why
    Preparing,     // comparing the files, or checking the downloaded ones
    Downloading,   // the changed files: Updater_Progress()
    Ready,         // downloaded: Updater_FinishAndRestart() installs them
};

struct UpdateInfo
{
    std::string version;     // its tag, "v0.2.0"
    std::string title;       // the release's name
    std::string notes;       // its notes (Markdown)
    std::string pageUrl;     // the release's page
    std::string published;   // "2026-12-05"
    std::string zipName;     // the release's zip for this platform (each file stored on its own)
    std::string zipUrl;
    std::string zipSha256;   // as GitHub lists it (lower-case hex), or empty
    uint64_t zipSize = 0;
    std::string filesUrl;    // its list of files; empty: the release can't be installed from here
    std::string filesSha256;
    int changedFiles = 0;        // known once installing has compared the files
    uint64_t downloadBytes = 0;  // ... and what it downloads for them
    bool sameVersion = false;   // a rebuilt release of the version we are
};

// Whether this build updates itself at all (not in a Flatpak: Flatpak installs its updates)
bool Updater_Enabled();
// Starts a check on a worker thread (nothing if one runs). manual: also for a development
// build (by version number only).
void Updater_StartCheck(bool manual);
// Whether this build checks by itself (a release build)
bool Updater_IsReleaseBuild();
UpdateState Updater_State();
UpdateInfo Updater_Info();
std::string Updater_Error();
// 0..1 while downloading (or -1 while the size is unknown)
float Updater_Progress();
// Downloads and checks the changed files of the available update on a worker thread (then Ready)
void Updater_StartInstall();
void Updater_Cancel();
// Ready: starts RecompArch-Updater, which installs the update once this program has ended, and
// ends this program; returns only if the updater couldn't be started (error says why)
bool Updater_FinishAndRestart(std::string& error);
// At the hub's start: what RecompArch-Updater did last time (a failed update: the message to
// show, and the state is Failed), then the update folder is removed
std::string Updater_CleanUp();
// The version RecompArch-Updater installed just before this start, or empty
std::string Updater_JustInstalled();
