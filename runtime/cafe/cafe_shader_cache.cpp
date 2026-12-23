// SPDX-License-Identifier: GPL-3.0-or-later
// The player's shader cache on the PC: what the game's graphics needed once is ready at the next start.
// A file of entries, one after the other, only ever added to. So a PC that is switched off in the middle of
// writing loses the last entry and no other. Written here instead of taking Cemu's: its compressed form
// needs tables made from games' own shaders, which may not be in RecompArch.
#include "Cafe/HW/Latte/Common/ShaderSerializer.h"
#include "Cemu/FileCache/FileCache.h"

namespace
{
struct FileHead
{
    char magic[8];
    uint32 version, reserved;
};
struct EntryHead
{
    uint32 magic, size;                  // kDeleted: the entry of that name is gone
    uint64 name1, name2;
    uint64 check1, check2;               // FileCache::NameOf(data)
};
constexpr char kMagic[8] = { 'R', 'A', 'W', 'U', 'S', 'H', 'C', '1' };
constexpr uint32 kEntry = 0x4E454152;    // "RAEN"
constexpr uint32 kDeleted = 0xFFFFFFFF;
constexpr uint32 kLargest = 64 << 20;    // of one entry

uint64 Mix(uint64 value)
{
    value ^= value >> 32;
    value *= 0xD6E8FEB86659FD93ull;
    value ^= value >> 32;
    value *= 0xD6E8FEB86659FD93ull;
    return value ^ (value >> 32);
}
}

FileCache::FileName FileCache::NameOf(std::span<const uint8> data)
{
    uint64 a = 0x243F6A8885A308D3ull ^ data.size(), b = 0x13198A2E03707344ull + data.size();     // (digits of pi)
    for (size_t at = 0; at < data.size(); at += 8)
    {
        uint64 word = 0;
        memcpy(&word, data.data() + at, std::min<size_t>(8, data.size() - at));
        a = Mix(a ^ word);
        b = Mix(b + word) + 0xA4093822299F31D0ull;
    }
    return { a, b };
}

FileCache* FileCache::Open(const fs::path& path, bool allowCreate, uint32 extraVersion)
{
    std::unique_ptr<FileCache> cache(new FileCache());
    const auto mode = std::ios::in | std::ios::out | std::ios::binary;
    cache->m_file.open(path, mode);
    if (cache->m_file.is_open() && cache->ReadEntries(extraVersion)) return cache.release();
    if (!allowCreate) return nullptr;
    cache->m_file.close();
    cache->m_file.clear();
    cache->m_file.open(path, mode | std::ios::trunc);
    FileHead head{ {}, extraVersion, 0 };
    memcpy(head.magic, kMagic, sizeof(kMagic));
    cache->m_file.write((const char*)&head, sizeof(head));
    cache->m_file.flush();
    if (!cache->m_file) return nullptr;
    cache->m_end = sizeof(head);
    return cache.release();
}

bool FileCache::ReadEntries(uint32 extraVersion)
{
    m_file.seekg(0, std::ios::end);
    const uint64 size = (uint64)m_file.tellg();
    m_file.seekg(0);
    FileHead head{};
    if (!m_file.read((char*)&head, sizeof(head)) || memcmp(head.magic, kMagic, sizeof(kMagic)) != 0 || head.version != extraVersion) return false;
    m_end = sizeof(head);
    EntryHead entry;
    while (m_end + sizeof(entry) <= size)
    {
        m_file.seekg((std::streamoff)m_end);
        if (!m_file.read((char*)&entry, sizeof(entry)) || entry.magic != kEntry) break;
        const FileName name(entry.name1, entry.name2);
        const uint32 bytes = entry.size == kDeleted ? 0 : entry.size;
        if (bytes > kLargest || m_end + sizeof(entry) + bytes > size) break;
        const auto old = m_places.find(name);
        if (old != m_places.end()) m_entries[old->second].there = false;
        if (entry.size == kDeleted) m_places.erase(name);
        else
        {
            m_places[name] = m_entries.size();
            m_entries.push_back({ name, m_end + sizeof(entry), bytes, true });
        }
        m_end += sizeof(entry) + bytes;
    }
    m_file.clear();                      // (what follows m_end is written over)
    return true;
}

void FileCache::Append(const FileName& name, const uint8* data, uint32 size)
{
    const uint32 bytes = size == kDeleted ? 0 : size;
    const FileName check = NameOf({ data, bytes });
    const EntryHead entry{ kEntry, size, name.name1, name.name2, check.name1, check.name2 };
    m_file.clear();
    m_file.seekp((std::streamoff)m_end);
    m_file.write((const char*)&entry, sizeof(entry));
    if (bytes) m_file.write((const char*)data, bytes);
    m_file.flush();
    if (m_file) m_end += sizeof(entry) + bytes;      // (a full disk: the next one is written over it)
}

void FileCache::AddFile(const FileName& name, const uint8* data, sint32 size)
{
    if (size < 0 || (uint32)size > kLargest) return;
    std::lock_guard lock(m_lock);
    const uint64 before = m_end;
    Append(name, data, (uint32)size);
    if (m_end == before) return;
    const auto old = m_places.find(name);
    if (old != m_places.end()) m_entries[old->second].there = false;
    m_places[name] = m_entries.size();
    m_entries.push_back({ name, before + sizeof(EntryHead), (uint32)size, true });
}

bool FileCache::DeleteFile(const FileName& name)
{
    std::lock_guard lock(m_lock);
    const auto place = m_places.find(name);
    if (place == m_places.end()) return false;
    m_entries[place->second].there = false;
    m_places.erase(place);
    Append(name, nullptr, kDeleted);
    return true;
}

bool FileCache::Read(const Entry& entry, std::vector<uint8>& data)
{
    EntryHead head;
    data.resize(entry.size);
    m_file.clear();
    m_file.seekg((std::streamoff)(entry.offset - sizeof(head)));
    if (!m_file.read((char*)&head, sizeof(head)) || (entry.size && !m_file.read((char*)data.data(), entry.size))) return false;
    return NameOf(data) == FileName(head.check1, head.check2);       // else damaged: as if it weren't there
}

bool FileCache::GetFile(const FileName& name, std::vector<uint8>& data)
{
    std::lock_guard lock(m_lock);
    const auto place = m_places.find(name);
    return place != m_places.end() && Read(m_entries[place->second], data);
}

bool FileCache::GetFileByIndex(sint32 index, uint64* name1, uint64* name2, std::vector<uint8>& data)
{
    std::lock_guard lock(m_lock);
    if (index < 0 || (size_t)index >= m_entries.size() || !m_entries[index].there) return false;
    if (name1) *name1 = m_entries[index].name.name1;
    if (name2) *name2 = m_entries[index].name.name2;
    return Read(m_entries[index], data);
}

bool FileCache::HasFile(const FileName& name)
{
    std::lock_guard lock(m_lock);
    return m_places.contains(name);
}
sint32 FileCache::GetFileCount()
{
    std::lock_guard lock(m_lock);
    return (sint32)m_places.size();
}
sint32 FileCache::GetMaximumFileIndex()
{
    std::lock_guard lock(m_lock);
    return (sint32)m_entries.size();
}

// A shader program within an entry: its size, then its bytes.
namespace Latte
{
void SerializeShaderProgram(void* program, uint32 size, MemStreamWriter& out)
{
    out.writeBE<uint8>(2);               // the form; Cemu's own is 1
    out.writeBE<uint32>(size);
    out.writeData(program, size);
}
bool DeserializeShaderProgram(std::vector<uint8>& program, MemStreamReader& in)
{
    if (in.readBE<uint8>() != 2) return false;
    const uint32 size = in.readBE<uint32>();
    if (in.hasError() || size == 0 || size > kLargest) return false;
    const auto bytes = in.readDataNoCopy(size);
    if (in.hasError()) return false;
    program.assign(bytes.data(), bytes.data() + size);
    return true;
}
}
