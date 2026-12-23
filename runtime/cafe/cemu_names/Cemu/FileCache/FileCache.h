// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The shader cache under the name and with the functions Cemu's graphics files call it by; made in
// ../../../cafe_shader_cache.cpp, with a file format of our own. Entries are found by a name of 128 bits,
// or by their place for reading all of them. Any thread may call.
class FileCache
{
public:
    struct FileName
    {
        FileName(uint64 name1, uint64 name2) : name1(name1), name2(name2) {}
        bool operator==(const FileName&) const = default;
        uint64 name1, name2;
    };
    // Null if the file can't be used. One of another version or a damaged one is started afresh with
    // allowCreate; one that only ends too early keeps the entries before that place.
    static FileCache* Open(const fs::path& path, bool allowCreate, uint32 extraVersion = 0);

    void UseCompression(bool) {}
    void AddFile(const FileName& name, const uint8* data, sint32 size);
    void AddFileAsync(const FileName& name, const uint8* data, sint32 size) { AddFile(name, data, size); }
    bool DeleteFile(const FileName& name);
    bool GetFile(const FileName& name, std::vector<uint8>& data);
    bool GetFileByIndex(sint32 index, uint64* name1, uint64* name2, std::vector<uint8>& data);
    bool HasFile(const FileName& name);
    sint32 GetFileCount();
    sint32 GetMaximumFileIndex();        // one past the last place; places of deleted entries stay empty

    static FileName NameOf(std::span<const uint8> data);

private:
    struct Entry
    {
        FileName name;
        uint64 offset;                   // of the data
        uint32 size;
        bool there;
    };
    struct NameHash { size_t operator()(const FileName& name) const { return (size_t)(name.name1 ^ name.name2 * 31); } };

    FileCache() = default;
    bool ReadEntries(uint32 extraVersion);
    void Append(const FileName& name, const uint8* data, uint32 size);
    bool Read(const Entry& entry, std::vector<uint8>& data);

    std::mutex m_lock;
    std::fstream m_file;
    uint64 m_end = 0;
    std::vector<Entry> m_entries;
    std::unordered_map<FileName, size_t, NameHash> m_places;
};
