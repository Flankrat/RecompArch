// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_n3ds_unpack GAME FOLDER: writes the pieces of a 3DS program that the recompiler needs
// (tools/n3ds/recompile.py): text.bin, readonly.bin, data.bin, the code modules, and program.json, which
// says what they are. Reads readable (decrypted) files only, as the loader does.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include "n3ds/loader/n3ds_program.h"

using namespace n3ds;
namespace fs = std::filesystem;

namespace
{
std::string Quoted(const std::string& text)
{
    std::string out = "\"";
    for (const char c : text)
    {
        if (c == '"' || c == '\\') out += '\\';
        if ((unsigned char)c < 0x20) out += ' ';
        else out += c;
    }
    return out + "\"";
}
bool Write(const fs::path& path, const void* data, size_t size)
{
    std::ofstream file(path, std::ios::binary);
    file.write((const char*)data, (std::streamsize)size);
    return file.good();
}
int Fail(const std::string& message)
{
    std::fprintf(stderr, "%s\n", message.c_str());
    return 1;
}

int Unpack(const fs::path& game, const fs::path& folder)
{
    FileSource file(game);
    if (!file.IsOpen()) return Fail("The file can't be opened.");
    Program program;
    const LoadResult result = Load(file, program);
    if (!result) return Fail(result.message);
    for (const std::string& warning : result.warnings) std::printf("note: %s\n", warning.c_str());
    std::error_code error;
    fs::create_directories(folder, error);

    char id[24];
    std::snprintf(id, sizeof id, "%016llX", (unsigned long long)program.titleId);
    std::string json = "{\n \"titleId\": \"" + std::string(id) + "\",\n \"productCode\": " + Quoted(program.productCode) +
                       ",\n \"version\": " + std::to_string(program.version) + ",\n \"name\": " + Quoted(program.name) +
                       ",\n \"entry\": " + std::to_string(program.entry) + ",\n";
    const struct { const char* key; const char* name; const Segment& segment; } parts[] = {
        { "text", "text.bin", program.text }, { "readOnly", "readonly.bin", program.readOnly }, { "data", "data.bin", program.data } };
    for (const auto& part : parts)
    {
        if (!Write(folder / part.name, part.segment.bytes.data(), part.segment.bytes.size())) return Fail("The folder can't be written to.");
        json += " \"" + std::string(part.key) + "\": {\"address\": " + std::to_string(part.segment.address) +
                ", \"memorySize\": " + std::to_string(part.segment.memorySize) + ", \"file\": \"" + part.name + "\"},\n";
    }
    json += " \"modules\": [";
    int count = 0;
    uint64_t room = program.romFs.size;   // (many names for the same bytes would grow without end, as in tools/n3ds/unpack.py)
    for (const Module& module : program.modules)
    {
        if (module.data.size > room) return Fail("The file is damaged: its files overlap.");
        room -= module.data.size;
        // (numbered, because a name inside a game is not to be trusted as a file name)
        const std::string name = "module_" + std::to_string(count) + ".bin";
        std::vector<uint8_t> bytes((size_t)module.data.size);
        if (!file.Read(module.data.offset, bytes.data(), bytes.size())) return Fail("A code module can't be read.");
        if (!Write(folder / name, bytes.data(), bytes.size())) return Fail("The folder can't be written to.");
        json += std::string(count++ ? "," : "") + "\n  {\"name\": " + Quoted(module.name) + ", \"file\": \"" + name + "\"}";
    }
    json += "]\n}\n";
    if (!Write(folder / "program.json", json.data(), json.size())) return Fail("The folder can't be written to.");
    std::printf("%s: %zu bytes of code, %d modules\n", program.name.c_str(), program.text.bytes.size(), count);
    return 0;
}
}   // namespace

#ifdef _WIN32
int wmain(int count, wchar_t** values)
#else
int main(int count, char** values)
#endif
{
    if (count != 3)
    {
        std::printf("recomparch_n3ds_unpack GAME FOLDER\nTakes a decrypted Nintendo 3DS game file apart for tools/n3ds/recompile.py.\n");
        return 2;
    }
    return Unpack(values[1], values[2]);
}
