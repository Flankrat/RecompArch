// SPDX-License-Identifier: GPL-3.0-or-later
// game_folder.cpp: see game_folder.h
#include "game_folder.h"

#include <algorithm>
#include <cstring>

#include "Common/File/FileUtil.h"
#include "Core/HLE/ErrorCodes.h"

static std::string low(std::string_view text)
{
	std::string out(text);
	for (char &c : out)
		if (c >= 'A' && c <= 'Z') c = char(c + 32);
	return out;
}

GameStick::GameStick(IHandleAllocator *handles, const Path &stick, FileSystemFlags flags, const std::string &name, const Path &program, bool whole, const std::string &also)
	: DirectoryFileSystem(handles, stick, flags), name_(name), folder_("psp/game/" + low(name)), also_(also.empty() ? "" : "psp/game/" + low(also)), program_(program.GetFilename()), whole_(whole),
	  installed_(handles, program.NavigateUp(), flags)
{
	// (it is always there, so that a program can write into it)
	DirectoryFileSystem::MkDir("/PSP/GAME/" + name);
}

static bool under(const std::string &folder, std::string_view path, std::string &rest)
{
	while (!path.empty() && path.front() == '/') path.remove_prefix(1);
	while (!path.empty() && path.back() == '/') path.remove_suffix(1);
	if (path.size() < folder.size() || low(path.substr(0, folder.size())) != folder) return false;
	if (path.size() > folder.size() && path[folder.size()] != '/') return false;
	rest = path.size() > folder.size() ? std::string(path.substr(folder.size() + 1)) : std::string();
	return true;
}

bool GameStick::inside(std::string_view path, std::string &rest) const
{
	return under(folder_, path, rest);
}

std::string GameStick::by_name(std::string_view path) const
{
	std::string rest;
	if (also_.empty() || !under(also_, path, rest)) return std::string(path);
	return "/PSP/GAME/" + name_ + (rest.empty() ? "" : "/" + rest);
}

bool GameStick::shipped(const std::string &path, std::string &there) const
{
	std::string rest;
	if (!inside(path, rest) || gone_.count(low(rest))) return false;
	if (!whole_)
	{
		if (low(rest) != "eboot.pbp") return false;
		rest = program_;
	}
	there = "/" + rest;
	return installed_.GetFileInfo(there).exists;
}

bool GameStick::copy_here(const std::string &path, const std::string &there)
{
	const size_t cut = path.find_last_of('/');
	if (cut != std::string::npos && cut > 0 && !on_stick(path.substr(0, cut))) DirectoryFileSystem::MkDir(path.substr(0, cut));
	if (there.empty()) return true;
	// (through the file systems, which know how the names are written on the PC)
	const int from = installed_.OpenFile(there, FILEACCESS_READ);
	if (from < 0) return false;
	const int to = DirectoryFileSystem::OpenFile(path, (FileAccess)(FILEACCESS_WRITE | FILEACCESS_CREATE | FILEACCESS_TRUNCATE));
	bool good = to >= 0;
	std::vector<u8> part(1 << 20);
	while (good)
	{
		const size_t n = installed_.ReadFile(from, part.data(), (s64)part.size());
		if (!n || n > part.size()) break;
		good = DirectoryFileSystem::WriteFile(to, part.data(), (s64)n) == n;
	}
	if (to >= 0) DirectoryFileSystem::CloseFile(to);
	installed_.CloseFile(from);
	return good;
}

int GameStick::OpenFile(std::string filename, FileAccess access, const char *devicename)
{
	std::string rest, there;
	filename = by_name(filename);
	if (!inside(filename, rest) || on_stick(filename)) return DirectoryFileSystem::OpenFile(filename, access, devicename);
	const bool have = shipped(filename, there);
	if (!(access & (FILEACCESS_WRITE | FILEACCESS_APPEND | FILEACCESS_CREATE | FILEACCESS_TRUNCATE)))
		return have ? installed_.OpenFile(there, access, devicename) : DirectoryFileSystem::OpenFile(filename, access, devicename);
	if (have && (access & FILEACCESS_CREATE) && (access & FILEACCESS_EXCL)) return (int)SCE_KERNEL_ERROR_ERRNO_FILE_ALREADY_EXISTS;
	// (a folder that only the install has is made on the stick, too)
	const size_t cut = filename.find_last_of('/');
	if (have ? !copy_here(filename, there) : cut != std::string::npos && GetFileInfo(filename.substr(0, cut)).exists && !copy_here(filename, ""))
		return (int)SCE_KERNEL_ERROR_ERRNO_NO_PERM;
	const int result = DirectoryFileSystem::OpenFile(filename, access, devicename);
	return result;
}

PSPFileInfo GameStick::GetFileInfo(std::string filename)
{
	const std::string path = by_name(filename);
	PSPFileInfo info = DirectoryFileSystem::GetFileInfo(path);
	std::string there;
	if (!info.exists && shipped(path, there)) info = installed_.GetFileInfo(there);
	info.name = filename;
	return info;
}

std::vector<PSPFileInfo> GameStick::GetDirListing(std::string_view asked, bool *exists)
{
	const std::string path = by_name(asked);
	bool here = false, beside = false;
	std::vector<PSPFileInfo> list = DirectoryFileSystem::GetDirListing(path, &here);
	std::string rest;
	if (inside(path, rest))
	{
		std::vector<PSPFileInfo> more;
		if (whole_) more = installed_.GetDirListing("/" + rest, &beside);
		else if (rest.empty())
		{
			more.push_back(installed_.GetFileInfo("/" + program_));
			more.back().name = "EBOOT.PBP";
		}
		for (const PSPFileInfo &info : more)
			if (info.exists && !gone_.count(low(rest.empty() ? info.name : rest + "/" + info.name)) &&
				std::none_of(list.begin(), list.end(), [&](const PSPFileInfo &i) { return low(i.name) == low(info.name); }))
				list.push_back(info);
		// (the order PPSSPP's own lists have)
		std::stable_sort(list.begin(), list.end(), [](const PSPFileInfo &a, const PSPFileInfo &b) {
			const bool x = a.type == FILETYPE_DIRECTORY, y = b.type == FILETYPE_DIRECTORY;
			return x != y ? x : low(a.name) < low(b.name);
		});
	}
	if (exists) *exists = here || beside;
	return list;
}

bool GameStick::RemoveFile(const std::string &asked)
{
	const std::string filename = by_name(asked);
	std::string there, rest;
	const bool have = shipped(filename, there), here = on_stick(filename);
	if (here && !DirectoryFileSystem::RemoveFile(filename)) return false;
	if (have && inside(filename, rest)) gone_.insert(low(rest));      // (the install keeps it: it is there again at the next start)
	return have || here;
}

int GameStick::RenameFile(const std::string &asked, const std::string &to)
{
	const std::string from = by_name(asked);
	std::string there, rest;
	// (PPSSPP: only the last part of the new name counts, the folder stays)
	const size_t cut = from.find_last_of('/'), name = to.find_last_of('/');
	const std::string target = (cut == std::string::npos ? "" : from.substr(0, cut + 1)) + (name == std::string::npos ? to : to.substr(name + 1));
	std::string taken;
	if (shipped(target, taken)) return (int)SCE_KERNEL_ERROR_ERRNO_FILE_ALREADY_EXISTS;
	const bool have = shipped(from, there);
	// (a folder of the install, and the game's own: only what the game wrote into it could take the new name, and the rest would stay behind)
	if (inside(from, rest) && (rest.empty() || (have && installed_.GetFileInfo(there).type == FILETYPE_DIRECTORY))) return (int)SCE_KERNEL_ERROR_ERRNO_NO_PERM;
	if (have && !on_stick(from) && !copy_here(from, there)) return (int)SCE_KERNEL_ERROR_ERRNO_NO_PERM;
	const int result = DirectoryFileSystem::RenameFile(from, to);
	if (result == 0 && have && inside(from, rest)) gone_.insert(low(rest));
	return result;
}

static std::string g_name, g_also;
static Path g_program;
static bool g_whole;

void recomp_psp_set_folder(const std::string &name, const Path &program, bool whole, const std::string &also)
{
	g_name = name;
	g_also = also;
	g_program = program;
	g_whole = whole;
}

std::shared_ptr<IFileSystem> recomp_psp_stick(IHandleAllocator *handles, const Path &stick, FileSystemFlags flags)
{
	if (g_name.empty()) return std::make_shared<DirectoryFileSystem>(handles, stick, flags);
	return std::make_shared<GameStick>(handles, stick, flags, g_name, g_program, g_whole, g_also);
}

std::string recomp_psp_program_on_stick()
{
	return g_name.empty() ? std::string() : "ms0:/PSP/GAME/" + g_name + "/" + (g_whole ? g_program.GetFilename() : "EBOOT.PBP");
}
