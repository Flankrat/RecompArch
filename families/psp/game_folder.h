// SPDX-License-Identifier: GPL-3.0-or-later
// game_folder.h: a PSP program's own folder on the memory stick, ms0:/PSP/GAME/<name>/, as on a PSP, where a program finds its data and
// writes its settings and scores. The files of an installed game stay as they are: what the program changes or writes goes on the stick
// itself, into a folder of the same name, and is found there first. So the stick (which is backed up with the saves) holds only what
// the game wrote, and an install can be checked.
#pragma once
#include <memory>
#include <set>
#include <string>

#include "Core/FileSystems/DirectoryFileSystem.h"

class GameStick : public DirectoryFileSystem {
public:
	// name: the folder's; program: the PC's file. whole: everything beside it belongs to the game; else the folder has only the program,
	// which is called EBOOT.PBP there. also: another name of the same folder, for a program that has it written into it ("": none)
	GameStick(IHandleAllocator *handles, const Path &stick, FileSystemFlags flags, const std::string &name, const Path &program, bool whole, const std::string &also);

	std::vector<PSPFileInfo> GetDirListing(std::string_view path, bool *exists = nullptr) override;
	int OpenFile(std::string filename, FileAccess access, const char *devicename = nullptr) override;
	PSPFileInfo GetFileInfo(std::string filename) override;
	int RenameFile(const std::string &from, const std::string &to) override;
	bool RemoveFile(const std::string &filename) override;
	bool MkDir(const std::string &dirname) override { return DirectoryFileSystem::MkDir(by_name(dirname)); }
	bool RmDir(const std::string &dirname) override { return DirectoryFileSystem::RmDir(by_name(dirname)); }

	void CloseFile(u32 handle) override { of(handle).CloseFile(handle); }
	size_t ReadFile(u32 handle, u8 *pointer, s64 size) override { return of(handle).ReadFile(handle, pointer, size); }
	size_t ReadFile(u32 handle, u8 *pointer, s64 size, int &usec) override { return of(handle).ReadFile(handle, pointer, size, usec); }
	size_t SeekFile(u32 handle, s32 position, FileMove type) override { return of(handle).SeekFile(handle, position, type); }
	bool OwnsHandle(u32 handle) override { return DirectoryFileSystem::OwnsHandle(handle) || installed_.OwnsHandle(handle); }

private:
	// (calls of the base class by its name: `this` would come back here)
	struct Either {
		GameStick *stick;
		bool installed;
		void CloseFile(u32 h) { installed ? stick->installed_.CloseFile(h) : stick->DirectoryFileSystem::CloseFile(h); }
		size_t ReadFile(u32 h, u8 *p, s64 n) { return installed ? stick->installed_.ReadFile(h, p, n) : stick->DirectoryFileSystem::ReadFile(h, p, n); }
		size_t ReadFile(u32 h, u8 *p, s64 n, int &t) { return installed ? stick->installed_.ReadFile(h, p, n, t) : stick->DirectoryFileSystem::ReadFile(h, p, n, t); }
		size_t SeekFile(u32 h, s32 at, FileMove how) { return installed ? stick->installed_.SeekFile(h, at, how) : stick->DirectoryFileSystem::SeekFile(h, at, how); }
	};
	Either of(u32 handle) { return { this, installed_.OwnsHandle(handle) }; }
	bool inside(std::string_view path, std::string &rest) const;            // whether it is in the game's folder; rest: "" or "data/a.png"
	std::string by_name(std::string_view path) const;                       // the same path if it has the folder's other name in it: with its own
	bool shipped(const std::string &path, std::string &there) const;        // whether the install has it: under which name
	bool on_stick(const std::string &path) { return DirectoryFileSystem::GetFileInfo(path).exists; }
	bool copy_here(const std::string &path, const std::string &there);      // onto the stick, before it is changed

	std::string name_, folder_, also_, program_;
	bool whole_;
	mutable DirectoryFileSystem installed_;
	std::set<std::string> gone_;            // files of the install that the program deleted in this session
};

// What psp_base_start says about the game, for the two places in PPSSPP that ask (tools/psp/ppsspp_cuts.py)
void recomp_psp_set_folder(const std::string &name, const Path &program, bool whole, const std::string &also);      // name "": the program has no folder there
std::shared_ptr<IFileSystem> recomp_psp_stick(IHandleAllocator *handles, const Path &stick, FileSystemFlags flags);
std::string recomp_psp_program_on_stick();      // "ms0:/PSP/GAME/<name>/" and the program's name behind it, or ""
