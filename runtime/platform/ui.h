// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// Launcher-window, desktop-integration and file-dialog functions, implemented per platform.

// ---- Handing things to the desktop ----
void Shell_OpenFolder(const std::filesystem::path& folder);
void Shell_OpenUrl(const std::string& link);

// ---- The launcher window ----
// Makes the window, still invisible and centred on the screen, with this caption and client size.
void* UiWindow_Create(const char* caption, int pixelsWide, int pixelsHigh);
void UiWindow_Destroy();
// The window (an HWND on Windows, the SDL window elsewhere), or nullptr
void* UiWindow_Handle();
void UiWindow_Show();
// Holds the window above all others or lets it go (used while a game is shown inside it).
void UiWindow_SetOnTop(bool pinned);
// Borderless fullscreen: whether it is on, and switching it.
bool UiWindow_Fullscreen();
void UiWindow_SetFullscreen(bool enabled);
// Handles the queued events. Gives false once the user has asked for the window to close. Each of
// the two outputs gets the client area's new width or height when it changed since the last call,
// and 0 otherwise.
bool UiWindow_Pump(uint32_t& newWidth, uint32_t& newHeight);
// Empties the event queue while the hub thread is busy (e.g. installing), so the system does not flag
// the window as unresponsive and the hang watchdog says nothing; a resize or close seen here waits for
// the next Pump.
void UiWindow_KeepResponding();
// Whether the user has asked for the window to close, seen while the hub thread is busy (after UiWindow_KeepResponding or a progress window's
// Update); the next Pump says it too
bool UiWindow_CloseAsked();
// The files and folders dropped on the window since the last call, all of one drop at once; empty: none
std::vector<std::filesystem::path> UiWindow_TakeDropped();

// ---- ImGui's platform side ----
// nativeWindow: the HWND on Windows, the SDL window elsewhere.
void UiBackend_Init(void* nativeWindow);
void UiBackend_Shutdown();
void UiBackend_NewFrame();

// ---- File pickers ----
// Every picker gives false when the user backs out; otherwise the picked path is written to its
// first argument and the result is true.
// A disc image of a game.
bool Dialog_PickDiscImage(std::filesystem::path& picked);
// A .zip (e.g. a mod download).
bool Dialog_PickZip(std::filesystem::path& out, const std::string& title);
// A key file (install/player_key.h).
bool Dialog_PickKeyFile(std::filesystem::path& out, const std::string& title);
// A folder (hub game folders, ui/library.h).
bool Dialog_PickFolder(std::filesystem::path& out, const std::string& title);
// A GameCube save or memory card to import (save_import.h).
bool Dialog_PickSaveFile(std::filesystem::path& out, const std::string& title);
// A GBA ROM, or the BIOS when bios is true (hw/gba_core.h).
bool Dialog_PickGbaFile(std::filesystem::path& out, const std::string& title, bool bios);
// A Skylanders figure file (.sky/.bin/.dmp), or a Disney Infinity one (.bin) when disneyInfinity is
// true (ios/usb/figures.h).
bool Dialog_PickFigureFile(std::filesystem::path& picked, const std::string& caption, bool disneyInfinity);

// Shows how far a lengthy task has got, with a bar and a pair of message lines, and lets the user ask to stop.
class ProgressDialog
{
    void* impl;   // what the platform keeps for the window

public:
    // Moves the bar to completed out of overall; true once the user has asked to cancel.
    bool Update(uint64_t completed, uint64_t overall);
    ~ProgressDialog();
    ProgressDialog(const std::string& caption, const std::string& upperLine, const std::string& lowerLine);
};
