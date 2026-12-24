// SPDX-License-Identifier: GPL-3.0-or-later
// The installer shown on first run (or when the installed data is damaged): asks for the
// player's disc image, copies the game data out of it with a progress window, and tells the
// player what went wrong when it can't.
#include "install/install.h"
#include "app_info.h"
#include "game.h"
#include "game_folder.h"
#include "install/local_games.h"
#include "install/releases.h"
#include "install/wii_key.h"
#include "log.h"
#include "platform/platform.h"
#include "platform/ui.h"

#include <atomic>
#include <filesystem>
#include <string>
#include <thread>

namespace fs = std::filesystem;

namespace
{
// every box of the installer carries the program's name
const char* const kBoxTitle = AppInfo::kTitle;

// A path as UTF-8 text (for messages and the log; path::string() would use the ANSI code page
// on Windows)
std::string Utf8(const fs::path& p)
{
    std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

// Runs the install on a worker thread while a progress window shows how far it is. The
// window's own thread keeps taking its messages meanwhile, so it never looks frozen; the
// progress window's Cancel asks the install to stop. ownFolder: a known game goes to its own folder and not to dest;
// which game it is, is asked in there too, because a file of gigabytes is read through for that. installedTo: where it
// really went. asked: what the player can add, if that is why it failed.
InstallResult InstallWithProgress(const fs::path& image, const fs::path& dest, bool ownFolder, std::string& error, fs::path& installedTo,
                                  const InstallAnswers& answers, InstallQuestion& asked)
{
    InstallProgress progress;
    progress.answers = answers;
    std::atomic_bool finished(false);
    InstallResult result = InstallResult::OpenFailed;
    std::thread worker([&] {
        fs::path target = dest;
        if (ownFolder)
        {
            std::error_code ec;
            if (const uint64_t whole = fs::file_size(image, ec); !ec) progress.total = whole;
            if (const std::string id = Install_GameId(image, &progress.done, &progress.cancel); !id.empty())
                target = GameFolder_InstallDir(id, dest, Install_GameTitle(image));
            progress.done = 0;
        }
        installedTo = target;
        LOG_INFO("installer: installing {} into {}", Utf8(image), Utf8(target));
        result = progress.cancel ? InstallResult::Canceled : Install_Run(image, target, progress, error, GameFolder_PerGame(), &installedTo);
        if (installedTo.empty()) installedTo = target;
        finished = true;
    });
    {
        ProgressDialog dialog(kBoxTitle, "Copying the game's data out of the disc image...", Utf8(image));
        uint64_t lastShown = 0;
        while (!finished)
        {
            // answer the window every 10 ms, refresh the bar about ten times a second
            UiWindow_KeepResponding();
            Platform_SleepMs(10);
            uint64_t now = Platform_TickMs();
            if (now - lastShown < 100) continue;
            lastShown = now;
            uint64_t total = progress.total.load();
            if (dialog.Update(progress.done.load(), total ? total : 1)) progress.cancel = true;
        }
    }
    worker.join();
    asked = progress.question;
    if (result == InstallResult::Ok) error = progress.note;
    return result;
}

// Puts an install's question (install.h InstallQuestion) to the player; false: they gave no answer
bool Ask(const InstallQuestion& q, InstallAnswers& answers)
{
    if (q.what == InstallNeeds::Title)
    {
        for (const auto& [id, name] : q.titles)
        {
            const MsgResult r = Platform_MessageBox(kBoxTitle, q.text + "\n\nInstall this one?\n" + name + "\n\n(No: the next game on the disc.)",
                                                    MsgButtons::YesNoCancel, MsgIcon::Question);
            if (r == MsgResult::Cancel) return false;
            if (r != MsgResult::Yes) continue;
            answers.title = id;
            answers.titleName = name;
            return true;
        }
        return false;
    }
    if (Platform_MessageBox(kBoxTitle, q.text, MsgButtons::OkCancel, MsgIcon::Question) != MsgResult::Ok) return false;
    fs::path& file = q.what == InstallNeeds::Licence ? answers.licence : q.what == InstallNeeds::DiscKey ? answers.discKey : answers.seeds;
    return Dialog_PickKeyFile(file, q.what == InstallNeeds::Licence ? "Select the game's licence file" : q.what == InstallNeeds::DiscKey ? "Select the disc's key file" : "Select the seeddb.bin file");
}
}   // namespace

bool InstallUI_RunEx(const fs::path& dest, const std::string& discCandidate, const std::string& damage, fs::path& installedTo,
                     bool newInstall, fs::path* needsKey, const fs::path& useImage, PlayerKey* whichKey)
{
    // why the installer is up at all
    const std::string why = damage.empty() ? "The game data isn't installed yet."
                                           : std::string("The installed game files failed the check (") + damage +
                                                         "). Installing again from the disc image fixes this.";
    fs::path image;
    if (!useImage.empty())
        image = useImage;   // the caller already chose the image: no questions
    else if (!discCandidate.empty() && Release_Find(Install_GameId(discCandidate)))
    {
        // a known game's image found next to the program: offer it first
        MsgResult r = Platform_MessageBox(kBoxTitle,
                                          why + "\n\nA disc image of a supported game was found:\n" + discCandidate +
                                              "\n\nInstall from it? (No: choose another image.)",
                                          MsgButtons::YesNoCancel, MsgIcon::Question);
        if (r == MsgResult::Cancel) return false;
        if (MsgResult::Yes == r)
        {
            image = discCandidate;
        }
    }
    else if (!GameFolder_PerGame())
    {
        // a one-game program: say what is needed before the file dialog opens
        std::string formats = "CISO, GCZ, ISO, RVZ, WBFS or WIA";
        if (AppInfo::kHasXbox360 || AppInfo::kHasXbox)
        {
            std::string files = AppInfo::kHasXbox360 && AppInfo::kHasXbox ? "default.xex or default.xbe"
                                : AppInfo::kHasXbox360                    ? "default.xex"
                                                                          : "default.xbe";
            formats += "; for an Xbox game an ISO, or the " + files + " in the folder the disc was extracted to";
        }
        std::string text = why + "\n\nChoose your disc image of " + (damage.empty() ? Game_SupportedList() : std::string("the game")) +
                           ".\n\nImages it reads: " + formats +
                           ".\n\nInstalling takes about a minute and a few GB of space. The image isn't needed afterwards.";
        if (Platform_MessageBox(kBoxTitle, text, MsgButtons::OkCancel, MsgIcon::Info) != MsgResult::Ok) return false;
    }
    // (in the hub: straight to the file dialog)

    bool installed = false;
    InstallAnswers answers;   // what this image's install asked for (used once, never kept)
    for (;;)
    {
        if (image.empty())
        {
            answers = {};
            if (!Dialog_PickDiscImage(image)) break;   // the player closed the dialog
        }
        // a new install of a known game goes to that game's own folder
        std::string error;
        fs::path wentTo;
        InstallQuestion asked;
        InstallResult r = InstallWithProgress(image, dest, newInstall, error, wentTo, answers, asked);
        if (r == InstallResult::Ok)
        {
            LOG_INFO("installer: done, game data in {}", Utf8(wentTo));
            if (!error.empty())   // (InstallProgress::note)
            {
                LOG_WARN("installer: {}", error);
                Platform_MessageBox(kBoxTitle, "The game is installed.\n\n" + error, MsgButtons::Ok, MsgIcon::Info);
            }
            LocalGames_Rescan();
            installedTo = wentTo;
            installed = true;
            break;
        }
        if (r == InstallResult::Canceled) break;
        if (asked.what != InstallNeeds::Nothing)
        {
            LOG_INFO("installer: {} needs something from the player: {}", Utf8(image), asked.text);
            if (Ask(asked, answers)) continue;
            break;
        }
        LOG_ERROR("installer: install from {} failed: {}", Utf8(image), error);
        PlayerKey which{};
        const bool noKey = PlayerKey_IsMissingError(error, &which);
        if (noKey && needsKey)
        {
            // the launcher asks for the key (player_key.h), then calls again with this image
            *needsKey = image;
            if (whichKey) *whichKey = which;
            break;
        }
        const PlayerKeyInfo& key = PlayerKey_Info(which);
        std::string message = noKey ? std::string(key.console[0] == 'X' ? "This is an " : "This is a ") + key.console + " disc, and reading it needs the " + key.name + ".\n\n"
                                      "Start the program normally and install the game from its launcher, which asks for the key."
                                    : "The game couldn't be installed:\n\n" + error;
        if (r == InstallResult::WriteFailed)
        {
            // nothing another image would fix (no space, no write access)
            Platform_MessageBox(kBoxTitle, message, MsgButtons::Ok, MsgIcon::Error);
            break;
        }
        if (Platform_MessageBox(kBoxTitle, message + "\n\nChoose another disc image?", MsgButtons::OkCancel, MsgIcon::Error) !=
            MsgResult::Ok)
            break;
        image.clear();
    }
    return installed;
}

bool InstallUI_Run(const fs::path& dest, const std::string& discCandidate, const std::string& damage, fs::path& installedTo,
                   bool newInstall)
{
    return InstallUI_RunEx(dest, discCandidate, damage, installedTo, newInstall, nullptr, {}, nullptr);
}
