// SPDX-License-Identifier: GPL-3.0-or-later
// In-game notices (overlay.h).
#include "overlay.h"
#include "settings_ui.h"
#include "../cpu/discovered.h"
#include "../family/compositor.h"
#include "../notices.h"
#include "../gx/video.h"
#include "../gx/gx_stats.h"
#include "../platform/platform.h"
#include "../platform/ui.h"
#include "../tas/tas.h"

#include <imgui.h>
#include <imgui_internal.h>   // (ImGui::RegisterUserTexture: the pictures, ImGui-managed textures)

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace
{
// set once the game backend's ImGui renderer is up (Overlay_SetReady); read by the render thread
std::atomic_bool s_ready = false;
// the notices on screen (render thread only): notices.h's, and the interpreter notice
constexpr uint64_t kNoticeMs = 8000;
struct Shown
{
    Notice notice;
    uint64_t until;
    ImTextureData* picture = nullptr;   // the notice's picture, made on its first draw
};
std::vector<Shown> s_shown;
// pictures of notices gone: the renderer lets go of each in a later frame (ImGui's texture
// requests), then they are freed
std::vector<ImTextureData*> s_dying;

// (a shown notice going: its picture's texture with it)
void Forget(Shown& x)
{
    if (x.picture)
    {
        // (a planned destroy: ImGui asks the renderer to let go of it at the next frame)
        x.picture->WantDestroyNextFrame = true;
        s_dying.push_back(x.picture);
    }
    x.picture = nullptr;
}

// Pictures the renderer has let go of (or never made), unregistered and freed
void FreeDying()
{
    std::erase_if(s_dying, [](ImTextureData* t) {
        if (t->Status != ImTextureStatus_Destroyed) return false;
        ImGui::UnregisterUserTexture(t);
        IM_DELETE(t);
        return true;
    });
}

// The notice's picture as a texture ImGui can draw (RGBA8), once; null without one. ImGui's
// own texture, made and uploaded by whichever renderer draws (its texture requests)
ImTextureData* Picture(Shown& x)
{
    const Notice& n = x.notice;
    if (x.picture || n.image.empty()) return x.picture;
    ImTextureData* t = IM_NEW(ImTextureData)();
    t->Create(ImTextureFormat_RGBA32, (int)n.imageW, (int)n.imageH);
    memcpy(t->Pixels, n.image.data(), (size_t)n.imageW * n.imageH * 4);
    ImGui::RegisterUserTexture(t);
    x.picture = t;
    return t;
}
}   // namespace

bool Overlay_Begin(void* window)
{
    // TAS runs record clean frames: no notices drawn over them
    if (Tas_Active()) return false;
    IMGUI_CHECKVERSION();   // (debug builds: the ImGui headers match the compiled library)
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;   // ImGui writes no imgui.ini, so no layout is kept for the next start
    // the system's UI font when there is one, then the CJK fallbacks and the shared look
    if (std::string font = Platform_UiFont(); !font.empty())
        ImGui::GetIO().Fonts->AddFontFromFileTTF(font.c_str(), 18.0f);
    SettingsUI_AddFallbackFonts();
    SettingsUI_ApplyStyle();
    UiBackend_Init(window);
    return true;
}

void Overlay_SetReady() { s_ready = true; }
bool Overlay_Ready() { return s_ready; }

ImDrawData* Overlay_Frame(float w, float h, void (*rendererNewFrame)())
{
    if (!s_ready) return nullptr;
    FreeDying();
    // new notices (notices.h) and the interpreter notice (cpu/discovered.h): each shown for a
    // while, then fades; the oldest go when more than four are up
    uint64_t now = Platform_TickMs();
    std::string interp;
    // one interpreter notice at most: a newer fallback refreshes the one shown (its text, its
    // time) instead of stacking another. A game that keeps falling back filled all four places
    // with them (the user)
    if (Discovered_TakeNotice(interp))
    {
        auto it = std::find_if(s_shown.begin(), s_shown.end(), [](const Shown& x) { return x.notice.title == "Interpreter fallback"; });
        if (it != s_shown.end())
        {
            it->notice.text = interp;
            it->until = now + kNoticeMs;
        }
        else
            s_shown.push_back({ { NoticeKind::Warning, "Interpreter fallback", interp }, now + kNoticeMs });
    }
    for (Notice n; Notice_Take(n);) s_shown.push_back({ std::move(n), now + kNoticeMs });
    // test aid RECOMP_TEST_NOTICE=1: one notice with a made-up 32x32 picture (a colour ramp), up
    // for a minute, to check each renderer draws the notices and their pictures
    static bool tested = false;
    if (!tested)
    {
        tested = true;
        if (const char* t = getenv("RECOMP_TEST_NOTICE"); t && *t == '1')
        {
            Notice n{ NoticeKind::Achievement, "Test notice", "A notice with a picture, drawn by this renderer." };
            n.imageW = n.imageH = 32;
            for (uint32_t y = 0; y < 32; y++)
                for (uint32_t x = 0; x < 32; x++)
                    n.image.insert(n.image.end(), { (uint8_t)(x * 8), (uint8_t)(y * 8), 160, 255 });
            s_shown.push_back({ std::move(n), now + 60000 });
        }
    }
    std::erase_if(s_shown, [&](Shown& x) {
        if (x.until > now) return false;
        Forget(x);
        return true;
    });
    while (s_shown.size() > 4)
    {
        Forget(s_shown.front());
        s_shown.erase(s_shown.begin());
    }
    // Display > Show frame rate (Dolphin's "Show FPS"): the frames the player saw over the last
    // second (gx/renderer.cpp g_framesShown: one per VI field at most, what the screen shows;
    // a console family's frames: family/compositor.cpp)
    extern uint32_t g_framesShown;
    const uint32_t framesShown = Compositor_Started() ? (uint32_t)Compositor_FramesShown() : g_framesShown;
    static uint64_t fpsSince = now;
    static uint32_t fpsFrames = framesShown;
    static float fps = 0;
    if (now - fpsSince >= 1000)
    {
        fps = (framesShown - fpsFrames) * 1000.0f / (float)(now - fpsSince);
        fpsSince = now;
        fpsFrames = framesShown;
    }
    bool showFps = g_videoConfig.showFps;
    bool showNotice = !s_shown.empty();
    // Show graphics statistics: its lines under the frame rate (gx/gx_stats.h)
    // (the GameCube/Wii renderer's numbers: none for a console family that draws by itself)
    std::string stats = g_videoConfig.showGxStats && !Compositor_Started() ? gxstats::Summary() : std::string();
    // (a frame is still made while pictures wait to be let go: their requests go to the renderer)
    if (!showFps && !showNotice && stats.empty() && s_dying.empty()) return nullptr;

    // a new ImGui frame the size of the game's target; everything is laid out for 720 lines
    // and scaled up (or a little down) from there
    rendererNewFrame();
    UiBackend_NewFrame();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(w, h);
    const float scale = std::max(0.75f, h / 720.0f);
    ImGui::GetStyle().FontScaleMain = scale;
    ImGui::NewFrame();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    // windows that only show something: no title, no input, no focus, sized to what they hold
    const ImGuiWindowFlags quiet = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing |
                                   ImGuiWindowFlags_NoNav | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings;
    // The frame rate, statistics and notices sit on the game's picture, in its top left
    // corner, as Dolphin's: not in the black bars beside it (the picture's place from the last
    // frame shown, gx/video.h Video_LastPicture; the window's corner before the first)
    VideoRect pic = Video_LastPicture();
    const bool onPicture = pic.w >= 64 && pic.h >= 64 && pic.x + pic.w <= w + 1 && pic.y + pic.h <= h + 1;
    const float left = vp->Pos.x + (onPicture ? pic.x : 0) + 12 * scale;
    float top = vp->Pos.y + (onPicture ? pic.y : 0) + 12 * scale;
    if (showFps)
    {
        // green text with a dark outline and no box, as Dolphin's "Show FPS": it stands out on
        // any scene and hides little of it (the notice goes below it)
        ImGui::SetNextWindowPos(ImVec2(left, top), ImGuiCond_Always);
        ImGui::SetNextWindowBgAlpha(0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        if (ImGui::Begin("###fps", nullptr, quiet))
        {
            char text[32];
            snprintf(text, sizeof(text), "FPS: %.0f", fps);
            ImVec2 at = ImGui::GetCursorScreenPos();
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const float o = std::max(1.0f, scale);
            for (int dy = -1; dy <= 1; dy++)
                for (int dx = -1; dx <= 1; dx++)
                    if (dx || dy) dl->AddText(ImVec2(at.x + dx * o, at.y + dy * o), IM_COL32(0, 0, 0, 220), text);
            ImGui::TextColored(ImVec4(0.0f, 1.0f, 0.0f, 1.0f), "%s", text);
        }
        top += ImGui::GetWindowHeight() + 6 * scale;
        ImGui::End();
        ImGui::PopStyleVar();
    }
    if (!stats.empty())
    {
        ImGui::SetNextWindowPos(ImVec2(left, top), ImGuiCond_Always);
        ImGui::SetNextWindowBgAlpha(0.5f);
        if (ImGui::Begin("###gxstats", nullptr, quiet)) ImGui::TextUnformatted(stats.c_str());
        top += ImGui::GetWindowHeight() + 6 * scale;
        ImGui::End();
    }
    if (!showNotice)
    {
        ImGui::Render();
        return ImGui::GetDrawData();
    }
    // top left, below each other, take no input or focus; the last second of each fades out
    int id = 0;
    for (Shown& x : s_shown)
    {
        float alpha = std::min(1.0f, (x.until - now) / 1000.0f);
        ImVec4 border = x.notice.kind == NoticeKind::Achievement ? ImVec4(1.0f, 0.82f, 0.2f, 0.95f)   // gold
                        : x.notice.kind == NoticeKind::Warning   ? ImVec4(1.0f, 0.7f, 0.2f, 0.9f)    // amber
                                                                 : ImVec4(0.35f, 0.6f, 1.0f, 0.9f);  // blue
        ImGui::SetNextWindowPos(ImVec2(left, top), ImGuiCond_Always);
        ImGui::SetNextWindowBgAlpha(0.8f * alpha);
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
        ImGui::PushStyleColor(ImGuiCol_Border, border);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 2.0f);
        std::string name = "###notice" + std::to_string(id++);
        if (ImGui::Begin(name.c_str(), nullptr, quiet))
        {
            // the picture (an achievement's badge, the game's icon) on the left, the text beside it
            if (ImTextureData* pic = Picture(x))
            {
                float side = 64 * scale;
                ImGui::Image(pic->GetTexRef(), ImVec2(side, side * x.notice.imageH / std::max(1u, x.notice.imageW)));
                ImGui::SameLine();
            }
            ImGui::BeginGroup();
            ImGui::TextColored(ImVec4(border.x, border.y, border.z, 1.0f), "%s", x.notice.title.c_str());
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetFontSize() * 30.0f);
            ImGui::TextUnformatted(x.notice.text.c_str());
            ImGui::PopTextWrapPos();
            ImGui::EndGroup();
            top += ImGui::GetWindowHeight() + 6 * scale;
        }
        ImGui::End();
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor();
    }
    ImGui::Render();
    return ImGui::GetDrawData();
}
