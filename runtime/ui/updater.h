// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Updates from the project's releases (the hub; Help > Check for updates), the way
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
//
// A build with update keys in it (runtime/update/update_keys.inc) believes only a file signed
// with one of them (runtime/update/, docs/signed-updates.md): it says which release is the
// newest, the SHA-256 of its files and the addresses to get them from, one after the other. A
// build without keys goes by GitHub's list of releases and the checksums GitHub gives.
#include <cstdint>
#include <string>
#include <vector>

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

// One place a release's files can be downloaded from
struct UpdateSource
{
    std::string filesUrl;    // its list of files
    std::string zipUrl;      // the zip for this platform (each file stored on its own)
};

struct UpdateInfo
{
    std::string version;     // its tag, "v0.2.0"
    std::string title;       // the release's name
    std::string notes;       // its notes (Markdown)
    std::string pageUrl;     // the release's page
    std::string published;   // "2026-12-05"
    std::vector<UpdateSource> sources;   // tried in order; empty: the release can't be installed from here
    std::string zipSha256;   // as the signed file or GitHub lists it (lower-case hex), or empty
    uint64_t zipSize = 0;
    std::string filesSha256;
    int changedFiles = 0;        // known once installing has compared the files
    uint64_t downloadBytes = 0;  // ... and what it downloads for them
    bool sameVersion = false;   // a rebuilt release of the version we are
};

// Starts a check on a worker thread (nothing if one runs). manual: also for a development
// build (by version number only).
void Updater_StartCheck(bool manual);
// Whether this build checks by itself (a release build)
bool Updater_IsReleaseBuild();
UpdateState Updater_State();
UpdateInfo Updater_Info();
std::string Updater_Error();
// Whether the last check failed for a reason the player should hear of without asking: answers
// that can't be trusted, or only old ones (being offline isn't one)
bool Updater_NeedsAttention();
// 0..1 while downloading (or -1 while the size is unknown)
float Updater_Progress();
// Downloads and checks the changed files of the available update on a worker thread (then Ready)
void Updater_StartInstall();
void Updater_Cancel();
// Ready: starts RecompArch-Updater, which installs the update once this program has ended, and
// ends this program; returns only if the updater couldn't be started (error says why)
bool Updater_FinishAndRestart(std::string& error);
// The very first thing the hub does (runtime/main.cpp), before it reads or shows anything: an update that was
// cut off is finished. This starts RecompArch-Updater and ends this program; when that isn't possible it
// returns, and Updater_Unfinished says why. False: the updater is at work, so this program should end (the
// updater starts it when it is done).
bool Updater_AtStart();
// Why an update that was cut off isn't finished, or empty. The player chooses: Updater_Finish tries again
// (install), or puts the old files back if Updater_CanPutBack. It ends this program, or gives the error.
std::string Updater_Unfinished();
bool Updater_CanPutBack();
bool Updater_Finish(bool install, std::string& error);
// Once the hub is there: what RecompArch-Updater did last time (a failed update: the message to show, and the
// state is Failed); then what it left is removed.
std::string Updater_CleanUp();
// The version RecompArch-Updater installed just before this start, or empty
std::string Updater_JustInstalled();
// ... and whether that update had been cut off and was finished later
bool Updater_WasCutOff();
