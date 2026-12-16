// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstdint>
#include <filesystem>
#include <string>

// Launcher-window, desktop-integration and file-dialog functions, implemented per platform.

// ---- ImGui platform backend; window is an HWND or an SDL_Window* ----
void UiBackend_Init(void* window);
void UiBackend_NewFrame();
void UiBackend_Shutdown();

// ---- Launcher window ----
// Creates it hidden and centred on the desktop.
void* UiWindow_Create(const char* title, int width, int height);
void UiWindow_Show();
// Handles pending events; false once the user closed the window. resizeW/resizeH get the new
// client size if it changed, otherwise 0.
bool UiWindow_Pump(uint32_t& resizeW, uint32_t& resizeH);
// Drains window events while the hub thread is busy (e.g. installing) so the OS does not call
// the window hung and the hang watchdog stays quiet; a resize or close is kept for the next Pump.
void UiWindow_KeepResponding();
void UiWindow_Destroy();
// Borderless fullscreen on or off, and the current state.
void UiWindow_SetFullscreen(bool on);
bool UiWindow_Fullscreen();
// Keeps the window above others (a game inside it asked for keep-on-top).
void UiWindow_SetOnTop(bool on);

// ---- Desktop ----
void Shell_OpenUrl(const std::string& url);
void Shell_OpenFolder(const std::filesystem::path& dir);

// ---- File pickers (false: cancelled; out receives the choice) ----
bool Dialog_PickDiscImage(std::filesystem::path& out);
// A .zip (e.g. a mod download).
bool Dialog_PickZip(std::filesystem::path& out, const std::string& title);
// A key file (Wii common key, install/wii_key.h).
bool Dialog_PickKeyFile(std::filesystem::path& out, const std::string& title);
// A folder (hub game folders, ui/library.h).
bool Dialog_PickFolder(std::filesystem::path& out, const std::string& title);
// A GameCube save or memory card to import (save_import.h).
bool Dialog_PickSaveFile(std::filesystem::path& out, const std::string& title);
// A GBA ROM, or the BIOS when bios is true (hw/gba_core.h).
bool Dialog_PickGbaFile(std::filesystem::path& out, const std::string& title, bool bios);
// A Skylanders figure file (.sky/.bin/.dmp), or a Disney Infinity one (.bin) when infinity is true (ios/usb/figures.h).
bool Dialog_PickFigureFile(std::filesystem::path& out, const std::string& title, bool infinity);

// Modal-style progress window with two text lines.
class ProgressDialog
{
public:
    ProgressDialog(const std::string& title, const std::string& line1, const std::string& line2);
    ~ProgressDialog();
    // Shows done/total; returns true when the user asked to cancel.
    bool Update(uint64_t done, uint64_t total);

private:
    void* impl;   // platform state
};
