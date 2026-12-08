// SPDX-License-Identifier: GPL-2.0-only
// First-run installer: asks for the disc image and installs the game data from it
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
constexpr const char* kTitle = AppInfo::kTitle;

std::string Utf8(const fs::path& p)
{
    std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

InstallResult RunWithProgress(const fs::path& image, const fs::path& dest, std::string& error, fs::path& installedTo)
{
    InstallProgress progress;
    InstallResult result = InstallResult::Canceled;
    ProgressDialog dlg(kTitle, "Installing the game data from your disc image...", Utf8(image));
    std::atomic<bool> finished{ false };
    std::thread worker([&] {
        // the hub installs any GameCube or Wii disc: one without a recipe here becomes an
        // experimental game (install/local_games.h)
        // (another revision of a supported disc goes to a folder of its own: installedTo)
        result = Install_Run(image, dest, progress, error, GameFolder_PerGame(), &installedTo);
        finished = true;
    });
    for (;;)
    {
        // (the hub's window keeps taking its messages meanwhile: an install takes a minute,
        // and a window that doesn't answer for 5 s is "Not responding", which the hang
        // watchdog reported as a freeze)
        for (int i = 0; i < 10 && !finished; i++)
        {
            UiWindow_KeepResponding();
            Platform_SleepMs(10);
        }
        if (finished) break;
        if (dlg.Update(progress.done, progress.total ? progress.total.load() : 1)) progress.cancel = true;
    }
    worker.join();
    return result;
}
}   // namespace

// Returns true once the data is installed; installedTo is set to where. newInstall: dest is
// the game folder and the data goes to dest/<game ID of the chosen image>, one folder per
// release, so several games can be installed side by side; otherwise dest is an existing
// install to replace (damage says why if it is damaged). foundImage: a disc image found
// next to the game, offered first.
// needsKey: when given, a Wii disc that can't be read without the Wii common key isn't an
// error here: its path is put there and false returned, so the launcher can ask for the key
// and call again with useImage set to it (installed from that image with no questions).
bool InstallUI_RunEx(const fs::path& dest, const std::string& foundImage, const std::string& damage, fs::path& installedTo,
                     bool newInstall, fs::path* needsKey, const fs::path& useImage)
{
    std::string why = damage.empty() ? "The game data is not installed yet."
                                     : "The installed game data is damaged (" + damage + ") and needs reinstalling.";
    bool installed = false;
    fs::path image = useImage;
    if (!image.empty()) {}   // given: no questions
    else if (!foundImage.empty() && Release_Find(Install_GameId(foundImage)))
    {
        std::string msg = why + " Install it from\n\n" + foundImage + "?\n\nChoose No to select a different disc image.";
        MsgResult r = Platform_MessageBox(kTitle, msg, MsgButtons::YesNoCancel, MsgIcon::Question);
        if (r == MsgResult::Yes) image = foundImage;
        else if (r == MsgResult::Cancel) return false;
    }
    else if (GameFolder_PerGame())
    {
        // the hub: straight to the file dialog, as Dolphin's, for a new install and a reinstall
        // alike (any disc installs; the game list and the game's details already say what is
        // installed and what is damaged, so a box here would only repeat it or go out of date)
    }
    else
    {
        // a one-game program, or an install to repair: say which games and images it takes
        // (Xbox / Xbox 360 only in a build that has those cores)
        constexpr bool xbox = AppInfo::kHasXbox360 || AppInfo::kHasXbox;
        MsgResult r = Platform_MessageBox(kTitle,
                                          why + "\n\nSelect your own disc image of " +
                                              (damage.empty() ? std::string("one of these games to install it: ") + Game_SupportedList()
                                                              : std::string("the game to install it again")) +
                                              ". ISO, RVZ, WIA, WBFS, CISO and GCZ images work" +
                                              (xbox ? "; for an Xbox or Xbox 360 game, an ISO of the disc or the "
                                                      "default.xex / default.xbe of its extracted folder"
                                                    : "") +
                                              ". This takes a minute and a few GB of disk space; the image is not needed afterwards.",
                                          MsgButtons::OkCancel, MsgIcon::Info);
        if (r != MsgResult::Ok) return false;
    }
    for (;;)
    {
        if (image.empty() && !Dialog_PickDiscImage(image)) break;
        // a new install goes to its own folder, named by the disc's game ID (in the hub inside
        // its game's folder, games/<game>/game/<ID>, game_folder.h)
        std::string id = Install_GameId(image);
        fs::path to = newInstall && !id.empty() ? GameFolder_InstallDir(id, dest, Install_GameTitle(image)) : dest;
        LOG_INFO("installing game data from {} to {}", image.string(), to.string());
        std::string error;
        fs::path wentTo = to;
        InstallResult r = RunWithProgress(image, to, error, wentTo);
        to = wentTo;
        if (r == InstallResult::Ok)
        {
            LOG_INFO("game data installed to {}", to.string());
            LocalGames_Rescan();   // an experimental game is found from its install
            installed = true;
            installedTo = to;
            break;
        }
        if (r == InstallResult::Canceled) break;
        LOG_ERROR("install failed: {}", error);
        if (WiiKey_IsMissingError(error) && needsKey)
        {
            *needsKey = image;   // the launcher asks for the key, then installs it
            break;
        }
        std::string msg = "Could not install the game data:\n\n" + error;
        if (WiiKey_IsMissingError(error))
            msg = "This is a Wii disc: Wii games need the Wii common key to decrypt them. Start the program "
                  "normally and install it from the launcher, which asks for the key.";
        if (r == InstallResult::WriteFailed)
        {
            Platform_MessageBox(kTitle, msg, MsgButtons::Ok, MsgIcon::Error);
            break;
        }
        msg += "\n\nSelect a different disc image?";
        if (Platform_MessageBox(kTitle, msg, MsgButtons::OkCancel, MsgIcon::Error) != MsgResult::Ok) break;
        image.clear();
    }
    return installed;
}

bool InstallUI_Run(const fs::path& dest, const std::string& foundImage, const std::string& damage, fs::path& installedTo,
                   bool newInstall)
{
    return InstallUI_RunEx(dest, foundImage, damage, installedTo, newInstall, nullptr, {});
}
