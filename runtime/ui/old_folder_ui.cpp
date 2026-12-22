// SPDX-License-Identifier: GPL-3.0-or-later
// The window that brings an older RecompArch folder over (old_folder.h): explain, pick the folder,
// copy on a thread with a progress bar, then close the program so the next start reads what came.
#include "old_folder_ui.h"
#include "hub_game.h"
#include "old_folder.h"
#include "../log.h"
#include "../platform/platform.h"
#include "../platform/ui.h"

#include <imgui.h>
#include <cfloat>
#include <cstdlib>
#include <thread>

namespace fs = std::filesystem;

namespace
{
enum class Step { Closed, Explain, Copying, Done };
Step s_step = Step::Closed;
bool s_open = false;                 // the popup is to be opened this frame
bool s_test = false;                 // RECOMP_UI_IMPORT: no clicks, quits when done
std::thread s_thread;
OldFolderProgress s_progress;
OldFolderResult s_result;
std::atomic<bool> s_finished{ false };

void Start(const fs::path& from)
{
    s_progress.done = 0;
    s_progress.total = 0;
    s_progress.cancel = false;
    s_finished = false;
    s_step = Step::Copying;
    const bool gameRunning = HubGame_Running();   // (asked here: the hub's thread starts and ends games)
    s_thread = std::thread([from, gameRunning] {
        // (anything unexpected ends the copy with a message, not the program)
        try { s_result = OldFolder_Import(from, Platform_UserDir(), s_progress, gameRunning); }
        catch (const std::exception& e) { s_result = {}; s_result.error = e.what(); }
        s_finished = true;
    });
}
}

void OldFolderUI_Open()
{
    if (s_step != Step::Closed) return;
    s_step = Step::Explain;
    s_open = true;
}

bool OldFolderUI_Busy() { return s_step != Step::Closed; }

void OldFolderUI_Stop()
{
    s_progress.cancel = true;
    if (s_thread.joinable()) s_thread.join();
}

bool OldFolderUI_Draw()
{
    static bool askedForTest = false;
    if (!askedForTest)
    {
        askedForTest = true;
        if (const char* from = getenv("RECOMP_UI_IMPORT"))
        {
            s_test = true;
            s_open = true;
            Start(from);
        }
    }
    if (s_step == Step::Closed) return false;
    const char* kId = "Bring in an older RecompArch folder";
    if (s_open)
    {
        ImGui::OpenPopup(kId);
        s_open = false;
    }
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowSizeConstraints(ImVec2(620, 0), ImVec2(620, FLT_MAX));
    ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal(kId, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings))
        return false;
    bool close = false;
    ImGui::PushTextWrapPos(0);
    switch (s_step)
    {
    case Step::Explain:
        ImGui::TextWrapped("If you used RecompArch before as a folder or an AppImage, pick that folder here to copy its "
                           "installed games, settings, controllers and saves. The old folder isn't changed. Its "
                           "settings replace the ones here, the first time. A save that is already here stays, and "
                           "the old folder's one of the same game is then left out whole.");
        ImGui::Spacing();
        ImGui::TextWrapped("Close other RecompArch windows and every game first, also ones started from the old folder.");
        ImGui::Spacing();
        ImGui::TextWrapped("Pick the RecompArch folder itself (the one with config.ini and games in it). For an "
                           "AppImage that is .local/share/RecompArch in your home folder (hidden: Ctrl+H shows it "
                           "in most file dialogs).");
        ImGui::Spacing();
        ImGui::BeginDisabled(HubGame_Running());
        if (ImGui::Button("Choose the old folder..."))
        {
            fs::path dir;
            if (Dialog_PickFolder(dir, "Pick your old RecompArch folder")) Start(dir);
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) { s_step = Step::Closed; ImGui::CloseCurrentPopup(); }
        break;
    case Step::Copying:
    {
        const uint64_t total = s_progress.total, done = s_progress.done;
        ImGui::TextUnformatted(total ? "Copying..." : "Looking at what is in it...");
        ImGui::ProgressBar(total ? (float)((double)done / (double)total) : 0.0f, ImVec2(-1, 0));
        ImGui::Text("%llu of %llu MB", (unsigned long long)(done >> 20), (unsigned long long)(total >> 20));
        if (ImGui::Button("Stop")) s_progress.cancel = true;
        if (s_finished)
        {
            s_thread.join();
            s_step = Step::Done;
        }
        break;
    }
    case Step::Done:
        ImGui::Text("%d files copied, %d already there.", s_result.copied, s_result.kept);
        if (!s_result.error.empty()) ImGui::TextWrapped("%s", s_result.error.c_str());
        if (s_result.savesLeft)
            ImGui::TextWrapped("%d saves were left out, because this program has its own of the same game. They are still "
                               "in the old folder.", s_result.savesLeft);
        if (!s_result.notes.empty() && ImGui::BeginChild("notes", ImVec2(0, 160), ImGuiChildFlags_Borders))
        {
            constexpr size_t kShown = 200;
            for (size_t i = 0; i < s_result.notes.size() && i < kShown; i++) ImGui::TextWrapped("%s", s_result.notes[i].c_str());
            if (s_result.notes.size() > kShown)
                ImGui::Text("... and %zu more (all of them are in the log)", s_result.notes.size() - kShown);
        }
        if (!s_result.notes.empty()) ImGui::EndChild();
        ImGui::Spacing();
        if (s_result.copied)
        {
            ImGui::TextWrapped("Close RecompArch now and start it again to see them. Folders of disc images outside "
                               "the old folder have to be picked again (Game folders...).");
            if (ImGui::Button("Close RecompArch") || s_test) close = true;
        }
        else if (ImGui::Button("OK") || s_test)
        {
            s_step = Step::Closed;
            ImGui::CloseCurrentPopup();
            close = s_test;
        }
        if (s_test && close) LOG_INFO("launcher: old folder test ended: {} copied, {}", s_result.copied,
                                      s_result.error.empty() ? "no error" : s_result.error);
        break;
    default: break;
    }
    ImGui::PopTextWrapPos();
    ImGui::EndPopup();
    return close;
}
