// SPDX-License-Identifier: GPL-3.0-or-later
// The hub's side of webcam body tracking (camera_ui.h). RecompArch's own code.
#include "camera_ui.h"
#include "hub_game.h"
#include "ui_image.h"
#include "../log.h"
#include "../motion/camera_capture.h"
#include "../motion/camera_gate.h"
#include "../motion/camera_player.h"
#include "../platform/platform.h"
#ifdef RECOMP_HAS_POSE
#include "../motion/pose_onnx.h"
#endif

#ifndef RECOMP_UI_SDL
#include <d3d11.h>
#endif
#include <imgui.h>

#include <algorithm>
#include <memory>

namespace
{
std::vector<std::string> s_devices;
bool s_listed = false;
std::unique_ptr<motion::CameraPlayer> s_preview;
std::string s_previewFor;          // device|mirror the preview was opened for
bool s_previewWanted = false;      // the box is ticked
bool s_previewDrawn = false;       // its page was drawn this frame
#ifndef RECOMP_UI_SDL
ID3D11Texture2D* s_tex = nullptr;
#endif
UiTexture* s_view = nullptr;
uint32_t s_texW = 0, s_texH = 0;
motion::PoseImage s_picture;
motion::PoseLandmarks s_body{};
bool s_found = false;

void FreeTexture()
{
#ifdef RECOMP_UI_SDL
    if (s_view) UiTexture_Free(s_view), s_view = nullptr;
#else
    if (s_view) s_view->Release(), s_view = nullptr;
    if (s_tex) s_tex->Release(), s_tex = nullptr;
#endif
    s_texW = s_texH = 0;
}

void Upload()
{
    UiDevice* dev = UiImage_Device();
    if (!dev || !s_picture.width) return;
    if (s_texW != s_picture.width || s_texH != s_picture.height)
    {
        FreeTexture();
#ifdef RECOMP_UI_SDL
        s_view = UiGfx_MakeTexture(dev, s_picture.width, s_picture.height, nullptr, true);
        if (!s_view) return;
#else
        D3D11_TEXTURE2D_DESC td{};
        td.Width = s_picture.width, td.Height = s_picture.height;
        td.MipLevels = td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(dev->CreateTexture2D(&td, nullptr, &s_tex)) || FAILED(dev->CreateShaderResourceView(s_tex, nullptr, &s_view)))
        {
            FreeTexture();
            return;
        }
#endif
        s_texW = s_picture.width, s_texH = s_picture.height;
    }
#ifdef RECOMP_UI_SDL
    UiGfx_UpdateTexture(s_view, s_picture.bgra.data(), s_picture.width);
#else
    ID3D11DeviceContext* ctx = nullptr;
    dev->GetImmediateContext(&ctx);
    if (ctx)
    {
        ctx->UpdateSubresource(s_tex, 0, nullptr, s_picture.bgra.data(), s_picture.width * 4, 0);
        ctx->Release();
    }
#endif
}
}  // namespace

const std::vector<std::string>& CameraUI_Devices(bool refresh)
{
    // (only ever called once the player picked Webcam: motion/camera_gate.h counts it)
    if (!s_listed || refresh)
    {
        s_devices = motion::CameraCapture::Devices();
        s_listed = true;
    }
    return s_devices;
}

void CameraUI_StopPreview()
{
    if (!s_preview) return;
    s_preview.reset();   // (closes the camera before it returns)
    FreeTexture();
    s_picture = {};
    s_previewWanted = false;
    LOG_INFO("camera: the settings preview is closed");
}

bool CameraUI_PreviewOn() { return s_preview != nullptr; }

void CameraUI_Preview(const std::string& device, bool mirrored, bool busy)
{
    s_previewDrawn = true;
    if (busy)
    {
        if (s_preview) CameraUI_StopPreview();
        ImGui::TextDisabled("The game has the camera now: its preview is here when the game isn't using it.");
        return;
    }
    if (ImGui::Checkbox("Show the camera preview", &s_previewWanted) && !s_previewWanted) CameraUI_StopPreview();
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Opens the camera while this page shows, to see what it sees and whether your whole body is found.\n"
                          "Nothing is saved or sent anywhere.");
    if (!s_previewWanted) return;
    const std::string key = device + "|" + (mirrored ? "1" : "0");
    if (!s_preview || key != s_previewFor)
    {
        CameraUI_StopPreview();
        s_previewWanted = true;
#ifdef RECOMP_HAS_POSE
        motion::SetPoseFolder(Platform_ExeDir() / "pose");
#endif
        motion::CameraGate::SetLogSink([](const char* line) { LOG_INFO("{}", line); });
        motion::CameraPlayer::Options o;
        o.device = device;
        o.mirrored = mirrored;
        s_preview = std::make_unique<motion::CameraPlayer>(o);
        s_preview->SharePreview(true);
        s_previewFor = key;
        LOG_INFO("camera: the settings preview is open ({})", device.empty() ? "the first camera" : "the chosen one");
    }
    using State = motion::CameraPlayer::State;
    if (s_preview->GetState() == State::failed)
    {
        ImGui::TextColored(ImVec4(0.95f, 0.7f, 0.25f, 1), "No picture: %s", s_preview->Why().c_str());
        return;
    }
    if (s_preview->Preview(s_picture, s_body, s_found)) Upload();
    if (!s_view)
    {
        ImGui::TextDisabled("Opening the camera and the pose model...");
        return;
    }
    const float w = ImGui::GetFontSize() * 20, h = w * s_texH / std::max(1u, s_texW);
    const ImVec2 at = ImGui::GetCursorScreenPos();
    // a mirrored camera's picture is shown turned back, as the game sees the player
    ImGui::Image((ImTextureID)(intptr_t)s_view, ImVec2(w, h), ImVec2(mirrored ? 1.0f : 0.0f, 0), ImVec2(mirrored ? 0.0f : 1.0f, 1));
    if (s_found)
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        for (const auto& p : s_body)
        {
            const float u = p.x / s_texW, v = p.y / s_texH;
            const float x = at.x + (mirrored ? 1 - u : u) * w, y = at.y + v * h;
            dl->AddCircleFilled(ImVec2(x, y), 3.0f, p.score > 0.5f ? IM_COL32(80, 230, 80, 255) : IM_COL32(230, 180, 60, 255));
        }
    }
    ImGui::TextDisabled(s_found ? "Body found: stand so your whole body, feet included, is in the picture."
                                : "No body found yet: step back until the whole body is in the picture.");
}

void CameraUI_Frame()
{
    // the preview is open only while its page shows
    if (!s_previewDrawn && s_preview) CameraUI_StopPreview();
    s_previewDrawn = false;
}

bool CameraUI_AnyOn() { return s_preview || (HubGame_Running() && HubGame_CameraOn()); }

void CameraUI_TurnOff()
{
    if (HubGame_Running() && HubGame_CameraOn()) HubGame_Send("camera-off");
    CameraUI_StopPreview();
}

void CameraUI_StatusBar()
{
    if (!CameraUI_AnyOn()) return;
    ImGui::SameLine();
    // the icon: a small camera body and lens, drawn (no icon font)
    const float s = ImGui::GetFontSize();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 red = IM_COL32(235, 70, 60, 255);
    dl->AddRectFilled(ImVec2(p.x, p.y + s * 0.25f), ImVec2(p.x + s * 0.8f, p.y + s * 0.9f), red, 2);
    dl->AddTriangleFilled(ImVec2(p.x + s * 0.8f, p.y + s * 0.57f), ImVec2(p.x + s * 1.15f, p.y + s * 0.3f), ImVec2(p.x + s * 1.15f, p.y + s * 0.85f), red);
    ImGui::Dummy(ImVec2(s * 1.25f, s));
    ImGui::SameLine();
    const std::string who = HubGame_Running() && HubGame_CameraOn() ? "the game" : "the settings preview";
    ImGui::TextColored(ImVec4(0.95f, 0.35f, 0.3f, 1), "Camera on");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Used by %s%s%s. Nothing is saved or sent.", who.c_str(),
                          HubGame_CameraName().empty() ? "" : ": ", HubGame_CameraName().c_str());
    ImGui::SameLine();
    if (ImGui::SmallButton("Turn off##camera")) CameraUI_TurnOff();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("The camera closes at once; the controls play on (Ctrl+Shift+C does this too).");
}
