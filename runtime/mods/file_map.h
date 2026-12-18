// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// A file mapped into memory, for whole disc images on PCs with little RAM
// (runtime/mods/image_patch.cpp): the image and the patched copy are read and written
// through the mapping, so the system keeps only the parts in use in memory and writes the
// rest back to the file instead of to the page file.
#include "patch_apply.h"

#include <cstdint>
#include <filesystem>
#include <string>

class FileMap : public PatchOutput
{
public:
    FileMap() = default;
    ~FileMap() override { Close(); }
    FileMap(const FileMap&) = delete;
    FileMap& operator=(const FileMap&) = delete;

    // The whole file, read-only.
    bool OpenRead(const std::filesystem::path& path, std::string& error);
    // A new file (replacing one there), read-write, size bytes of zeros.
    bool Create(const std::filesystem::path& path, uint64_t size, std::string& error);
    void Close();

    // PatchOutput: a file opened with Create gets longer or shorter (mapped again)
    uint8_t* Resize(uint64_t n) override;
    uint8_t* Data() override { return data_; }
    uint64_t Size() const override { return size_; }
    const uint8_t* data() const { return data_; }

private:
    bool Map(bool write, std::string& error);
    void Unmap();

    uint8_t* data_ = nullptr;
    uint64_t size_ = 0;
    bool writable_ = false;
#ifdef _WIN32
    void* file_ = nullptr;      // HANDLE
    void* mapping_ = nullptr;   // HANDLE
#else
    int fd_ = -1;
    int resizeError_ = 0;            // errno of the last Resize that failed
    std::filesystem::path namedPath_;  // a temporary file removed by Close (see Create)
#endif
};

// The PC's installed memory in bytes (0 if unknown).
uint64_t FileMap_TotalMemory();
