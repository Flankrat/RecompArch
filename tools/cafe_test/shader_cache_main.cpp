// SPDX-License-Identifier: GPL-3.0-or-later
// Checks the Wii U's shader cache (runtime/cafe/cafe_shader_cache.cpp): what is put in comes out again, also
// after a file was cut off, damaged, or belongs to something else. Compiled by tools/tests/test_cafe_shader_cache.py.
// Usage: <program> <an empty folder>
#include "Cafe/HW/Latte/Common/ShaderSerializer.h"
#include "Cemu/FileCache/FileCache.h"

namespace
{
int s_failures = 0;
void Check(bool right, const char* what)
{
    if (!right) { std::printf("FAILED: %s\n", what); s_failures++; }
}
std::vector<uint8> Data(size_t size, uint32 seed)
{
    std::vector<uint8> data(size);
    for (uint8& byte : data) byte = (uint8)((seed = seed * 1664525 + 1013904223) >> 24);
    return data;
}
std::unique_ptr<FileCache> Open(const fs::path& path, bool create = true, uint32 version = 7)
{
    return std::unique_ptr<FileCache>(FileCache::Open(path, create, version));
}
bool Has(FileCache& cache, uint64 name, const std::vector<uint8>& data)
{
    std::vector<uint8> got;
    return cache.GetFile({ name, ~name }, got) && got == data;
}
void Add(FileCache& cache, uint64 name, const std::vector<uint8>& data) { cache.AddFile({ name, ~name }, data.data(), (sint32)data.size()); }
}

int main(int, char** arguments)
{
    const fs::path path = fs::path(arguments[1]) / "cache.bin";
    const auto one = Data(1000, 1), two = Data(70001, 2), three = Data(5, 3), none = Data(0, 0);
    Check(!Open(path, false), "a file that isn't there isn't opened");
    {
        auto cache = Open(path);
        Check(cache && cache->GetFileCount() == 0, "a new file is empty");
        Add(*cache, 1, one);
        Add(*cache, 2, two);
        Add(*cache, 3, none);
        Check(Has(*cache, 1, one) && Has(*cache, 2, two) && Has(*cache, 3, none), "entries come back");
        Check(!cache->HasFile({ 1, 1 }), "both halves of a name count");
        Add(*cache, 1, three);
        Check(Has(*cache, 1, three) && cache->GetFileCount() == 3, "the newer entry of a name counts");
        Check(cache->DeleteFile({ 2, ~2ull }) && !cache->DeleteFile({ 2, ~2ull }) && !cache->HasFile({ 2, ~2ull }), "a deleted entry is gone");
    }
    const auto whole = fs::file_size(path);
    {
        auto cache = Open(path, false);
        Check(cache && Has(*cache, 1, three) && Has(*cache, 3, none) && !cache->HasFile({ 2, ~2ull }) && cache->GetFileCount() == 2, "the same after opening it again");
        std::vector<uint8> got;
        uint64 first = 0, second = 0;
        int found = 0;
        for (int i = -1; i <= cache->GetMaximumFileIndex(); i++) found += cache->GetFileByIndex(i, &first, &second, got);
        Check(found == 2 && second == ~first, "each entry has one place");
        Add(*cache, 4, two);
    }
    // the PC went off while the last entry was written
    fs::resize_file(path, fs::file_size(path) - 1);
    {
        auto cache = Open(path, false);
        Check(cache && !cache->HasFile({ 4, ~4ull }) && Has(*cache, 1, three), "a cut off entry is left out, the others stay");
        Add(*cache, 5, one);
        Check(Has(*cache, 5, one), "and is written over");
    }
    Check(fs::file_size(path) >= whole && Has(*Open(path, false), 5, one), "which holds after opening again");
    {
        std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
        file.seekp((std::streamoff)whole + 40 + 500);        // within entry 5's data
        file.put((char)(one[500] ^ 1));
    }
    {
        auto cache = Open(path, false);
        std::vector<uint8> got;
        Check(cache && !cache->GetFile({ 5, ~5ull }, got) && Has(*cache, 1, three), "a damaged entry is not given out");
    }
    Check(!Open(path, false, 8), "another version is not opened");
    Check(Open(path, true, 8)->GetFileCount() == 0, "but started afresh");
    std::ofstream(path, std::ios::binary | std::ios::trunc) << "something else entirely, but long enough";
    Check(!Open(path, false), "a foreign file is not opened");

    MemStreamWriter writer(16);
    Latte::SerializeShaderProgram((void*)two.data(), (uint32)two.size(), writer);
    const auto written = writer.getResult();
    std::vector<uint8> program;
    MemStreamReader reader(written.data(), (sint32)written.size());
    Check(Latte::DeserializeShaderProgram(program, reader) && program == two && reader.isEndOfStream(), "a shader program comes back");
    MemStreamReader cut(written.data(), (sint32)written.size() - 1);
    Check(!Latte::DeserializeShaderProgram(program, cut), "a cut off one is refused");
    if (!s_failures) std::puts("shader cache: all checks passed");
    return s_failures != 0;
}
