// SPDX-License-Identifier: GPL-3.0-or-later
// read_only_folder.h: the folder a PSP program lies in, when that isn't on the memory stick. The program may
// read what lies beside it, but it writes nothing there: that folder is the player's PC, not the PSP. What a
// program wants to keep goes to the memory stick (ms0:), and a package on the stick has its own folder there.
#pragma once
#include "Core/FileSystems/DirectoryFileSystem.h"
#include "Core/HLE/ErrorCodes.h"

class ReadOnlyFolder : public DirectoryFileSystem {
public:
	using DirectoryFileSystem::DirectoryFileSystem;
	int OpenFile(std::string filename, FileAccess access, const char *devicename = nullptr) override {
		if (access & (FILEACCESS_WRITE | FILEACCESS_APPEND | FILEACCESS_CREATE | FILEACCESS_TRUNCATE))
			return (int)SCE_KERNEL_ERROR_ERRNO_READ_ONLY;
		return DirectoryFileSystem::OpenFile(std::move(filename), access, devicename);
	}
	bool MkDir(const std::string &) override { return false; }
	bool RmDir(const std::string &) override { return false; }
	int RenameFile(const std::string &, const std::string &) override { return (int)SCE_KERNEL_ERROR_ERRNO_READ_ONLY; }
	bool RemoveFile(const std::string &) override { return false; }
};
