// SPDX-License-Identifier: GPL-2.0-or-later
// The hub's Tools > RetroAchievements window (achievements_ui.h): turning achievements on,
// logging in and out. As Dolphin's Tools > Achievements settings tab, without hardcore.
#include "achievements_ui.h"
#include "../achievements/achievements.h"
#include "../platform/platform.h"

#include <imgui.h>

#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

namespace
{
// a login on a worker thread (it waits for the server)
std::atomic<bool> s_loggingIn{ false };
std::mutex s_lock;
std::string s_result;   // its outcome, shown under the button
bool s_resultOk = false;
char s_user[128] = {};
char s_password[256] = {};
}   // namespace

void AchievementsUI_Draw(bool& open)
{
    if (!open) return;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowSize(ImVec2(vp->Size.x * 0.45f, 0), ImGuiCond_Appearing);
    ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowBgAlpha(1.0f);
    if (ImGui::Begin("RetroAchievements", &open, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse |
                                                     ImGuiWindowFlags_AlwaysAutoResize))
    {
        RaAccount a = Achievements_Account();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 34.0f);
        ImGui::TextUnformatted("Earn achievements from retroachievements.org in the games it has sets for, with your "
                               "RetroAchievements account. Unlocks show over the game and on your profile.");
        ImGui::Spacing();
        bool enabled = a.enabled;
        if (ImGui::Checkbox("Enable RetroAchievements", &enabled)) Achievements_SetEnabled(enabled);
        ImGui::Spacing();
        ImGui::BeginDisabled(!enabled);
        if (!a.token.empty())
        {
            ImGui::Text("Logged in as %s.", a.user.c_str());
            ImGui::SameLine();
            if (ImGui::Button("Log out"))
            {
                Achievements_Logout();
                std::lock_guard lk(s_lock);
                s_result.clear();
            }
        }
        else
        {
            ImGui::TextUnformatted("Log in with your RetroAchievements account (make one at retroachievements.org). "
                                   "Your password isn't kept: RetroAchievements gives back a token games log in with.");
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 16.0f);
            ImGui::InputText("Username", s_user, sizeof(s_user));
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 16.0f);
            bool enter = ImGui::InputText("Password", s_password, sizeof(s_password),
                                          ImGuiInputTextFlags_Password | ImGuiInputTextFlags_EnterReturnsTrue);
            bool busy = s_loggingIn.load();
            ImGui::BeginDisabled(busy || !s_user[0] || !s_password[0]);
            if ((ImGui::Button(busy ? "Logging in..." : "Log in") || enter) && !busy && s_user[0] && s_password[0])
            {
                s_loggingIn = true;
                std::string user = s_user, password = s_password;
                memset(s_password, 0, sizeof(s_password));   // (not kept in the window either)
                std::thread([user, password] {
                    std::string error;
                    bool ok = Achievements_Login(user, password, error);
                    std::lock_guard lk(s_lock);
                    s_resultOk = ok;
                    s_result = ok ? "Logged in." : "Couldn't log in: " + error;
                    s_loggingIn = false;
                }).detach();
            }
            ImGui::EndDisabled();
        }
        {
            std::lock_guard lk(s_lock);
            if (!s_result.empty())
                ImGui::TextColored(s_resultOk ? ImVec4(0.45f, 0.80f, 0.40f, 1) : ImVec4(0.90f, 0.40f, 0.30f, 1), "%s",
                                   s_result.c_str());
        }
        ImGui::EndDisabled();
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::TextDisabled("Softcore only");
        ImGui::TextUnformatted("RetroAchievements' hardcore mode is for emulators it has approved, so achievements earned "
                               "here count as softcore.");
        ImGui::Spacing();
        ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.30f, 1), "Not with mods or codes");
        ImGui::TextUnformatted("Achievements can't be earned while a game has mods (Project+ and other code mods "
                               "included), Gecko codes or game options turned on. The game says so when it starts.");
        ImGui::PopTextWrapPos();
    }
    ImGui::End();
}

void AchievementsUI_ModsNote()
{
    RaAccount a = Achievements_Account();
    if (!a.enabled || a.token.empty()) return;
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.30f, 1),
                       "RetroAchievements: achievements can't be earned while mods, Gecko codes or game options are on.");
    ImGui::PopTextWrapPos();
}
