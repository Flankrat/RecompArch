// SPDX-License-Identifier: GPL-3.0-or-later
// Disc images: the files on the PC, and finding the one a sheet names (disc_parts.h).
#include "disc_parts.h"

#include "install/file_names.h"
#include "platform/utf8_path.h"

#include <algorithm>
#include <cstring>
#include <system_error>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace
{
using discs::Error;

std::string Cant(const fs::path& path, int code)
{
    return "The file " + discs::NameOf(path) + " can't be opened: " + Utf8_FromForeign(std::system_category().message(code)) + ".";
}

#ifdef _WIN32
class File final : public discs::Bytes
{
public:
    explicit File(const fs::path& path)
    {
        // (others may go on using the file: a player's download program or backup has it open too)
        m_file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
        if (m_file == INVALID_HANDLE_VALUE) throw Error(Cant(path, (int)GetLastError()));
        LARGE_INTEGER size{};
        if (GetFileType(m_file) != FILE_TYPE_DISK || !GetFileSizeEx(m_file, &size))
        {
            CloseHandle(m_file);
            throw Error("The file " + discs::NameOf(path) + " is not an ordinary file.");
        }
        m_size = (uint64_t)size.QuadPart;
    }
    ~File() override { CloseHandle(m_file); }
    File(const File&) = delete;
    File& operator=(const File&) = delete;

private:
    size_t Part(uint64_t at, size_t n, uint8_t* out)
    {
        OVERLAPPED where{};
        where.Offset = (DWORD)at;
        where.OffsetHigh = (DWORD)(at >> 32);
        DWORD got = 0;
        return ReadFile(m_file, out, (DWORD)std::min<size_t>(n, 1u << 30), &got, &where) ? got : 0;
    }
    HANDLE m_file;
#else
class File final : public discs::Bytes
{
public:
    explicit File(const fs::path& path)
    {
        // (not to wait at a pipe that somebody gave a disc's name)
        m_file = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
        if (m_file < 0) throw Error(Cant(path, errno));
        struct stat s{};
        if (fstat(m_file, &s) != 0 || !S_ISREG(s.st_mode))
        {
            close(m_file);
            throw Error("The file " + discs::NameOf(path) + " is not an ordinary file.");
        }
        m_size = (uint64_t)s.st_size;
    }
    ~File() override { close(m_file); }
    File(const File&) = delete;
    File& operator=(const File&) = delete;

private:
    size_t Part(uint64_t at, size_t n, uint8_t* out)
    {
        for (;;)
        {
            const ssize_t got = pread(m_file, out, std::min<size_t>(n, 1u << 30), (off_t)at);
            if (got >= 0) return (size_t)got;
            if (errno != EINTR) return 0;
        }
    }
    int m_file;
#endif

public:
    uint64_t size() const override { return m_size; }
    bool read(uint64_t at, size_t n, uint8_t* out) override
    {
        if (at > m_size || n > m_size - at) return false;
        while (n)
        {
            const size_t got = Part(at, n, out);
            if (!got) return false;   // (an error, or the file has become shorter)
            at += got, out += got, n -= got;
        }
        return true;
    }

private:
    uint64_t m_size = 0;
};

// The two ways in which a byte can stand for a character: alone, or (Japanese, Chinese and Korean
// encodings) as the first of a pair whose second byte may look like a letter or a backslash
enum class Pairs { None, ShiftJis, AllHigh };
bool StartsPair(unsigned char c, Pairs pairs)
{
    if (pairs == Pairs::ShiftJis) return (c >= 0x81 && c <= 0x9F) || (c >= 0xE0 && c <= 0xFC);
    return pairs == Pairs::AllHigh && c >= 0x81 && c <= 0xFE;
}

// What is behind the last / or \ (sheets carry the paths of the computer they were made on)
std::string LastPart(const std::string& name, Pairs pairs = Pairs::None)
{
    size_t from = 0;
    for (size_t i = 0; i < name.size(); i++)
    {
        if (StartsPair((unsigned char)name[i], pairs)) i++;
        else if (name[i] == '/' || name[i] == '\\') from = i + 1;
    }
    return name.substr(from);
}

// The name with its English letters in lower case and every run of other characters as one mark:
// equal for the same name in two encodings
std::string Shape(const std::string& name, Pairs pairs = Pairs::None)
{
    std::string out;
    for (size_t i = 0; i < name.size(); i++)
    {
        const unsigned char c = (unsigned char)name[i];
        if (c < 0x80)
        {
            out += (char)(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
            continue;
        }
        if (StartsPair(c, pairs)) i++;
        if (out.empty() || out.back() != '\1') out += '\1';
    }
    return out;
}

bool Plain(const std::string& name)
{
#ifdef _WIN32
    return FileName_IsPlain(Utf8_FromForeign(name));
#else
    // (':' and '\' are ordinary characters here; a '/' can come in as the second byte of an old encoding's pair)
    return !name.empty() && name != "." && name != ".." && name.find('\0') == std::string::npos && name.find('/') == std::string::npos;
#endif
}

bool IsFile(const fs::path& path)
{
    std::error_code ec;
    return fs::is_regular_file(path, ec);
}
}   // namespace

namespace discs {

std::string NameOf(const fs::path& path) { return Utf8_FromForeign(PathShown(path.filename())); }

std::shared_ptr<Bytes> OpenFile(const fs::path& path) { return std::make_shared<File>(path); }

std::string ReadText(const fs::path& path, size_t most)
{
    File file(path);
    if (file.size() > most) throw Error(NameOf(path) + " is too long to be a disc's list of tracks.");
    std::string text((size_t)file.size(), '\0');
    if (!file.read(0, text.size(), (uint8_t*)text.data())) throw Error(NameOf(path) + " can't be read.");
    if (text.size() >= 3 && !memcmp(text.data(), "\xEF\xBB\xBF", 3)) return text.substr(3);
    const bool little = text.size() >= 2 && !memcmp(text.data(), "\xFF\xFE", 2);
    const bool big = text.size() >= 2 && !memcmp(text.data(), "\xFE\xFF", 2);
    if (!little && !big) return text;
    // UTF-16, what Windows' Notepad calls Unicode
    std::string out;
    auto unit = [&](size_t i) { return (uint32_t)(uint8_t)text[i + big] | (uint32_t)(uint8_t)text[i + little] << 8; };
    for (size_t i = 2; i + 1 < text.size(); i += 2)
    {
        uint32_t c = unit(i);
        if (c >= 0xD800 && c < 0xDC00 && i + 3 < text.size() && unit(i + 2) >= 0xDC00 && unit(i + 2) < 0xE000)
        {
            c = 0x10000 + ((c - 0xD800) << 10) + (unit(i + 2) - 0xDC00);
            i += 2;
        }
        else if (c >= 0xD800 && c < 0xE000) c = 0xFFFD;
        if (c < 0x80) out += (char)c;
        else if (c < 0x800) (out += (char)(0xC0 | c >> 6)) += (char)(0x80 | (c & 0x3F));
        else if (c < 0x10000) ((out += (char)(0xE0 | c >> 12)) += (char)(0x80 | (c >> 6 & 0x3F))) += (char)(0x80 | (c & 0x3F));
        else (((out += (char)(0xF0 | c >> 18)) += (char)(0x80 | (c >> 12 & 0x3F))) += (char)(0x80 | (c >> 6 & 0x3F))) += (char)(0x80 | (c & 0x3F));
    }
    return out;
}

fs::path Beside(const fs::path& sheet, const std::string& name)
{
    const fs::path folder = sheet.parent_path();
    const std::string own = LastPart(name);
    const bool foreign = !Utf8_IsValid(name);
    // In an old Japanese, Chinese or Korean encoding a character's second byte can be a backslash's: then the name ends
    // elsewhere than it seems. Where the encodings disagree, the short reading's file is no proof (it may be another one
    // that happens to be called like the name's tail): the search below asks all of them.
    bool sure = true;
    for (const Pairs pairs : { Pairs::ShiftJis, Pairs::AllHigh })
    {
        const std::string part = foreign ? LastPart(name, pairs) : own;
        if (part == own) continue;
        sure = false;
        if (Plain(part) && IsFile(folder / PathFromForeign(part))) return folder / PathFromForeign(part);
    }
    if (sure && Plain(own))
    {
        const fs::path path = folder / PathFromForeign(own);
        if (IsFile(path)) return path;
    }
    // Nobody has exactly that name: another case (Linux and Android tell them apart), or the sheet
    // was written in an old encoding and the file has its name in today's. Which encoding doesn't
    // matter: the one file that is the same in everything but the foreign letters is it.
    std::vector<std::string> shapes;
    for (const Pairs pairs : { Pairs::None, Pairs::ShiftJis, Pairs::AllHigh })
        if (foreign || pairs == Pairs::None) shapes.push_back(Shape(LastPart(name, pairs), pairs));
    fs::path found;
    int many = 0;
    std::error_code ec;
    for (fs::directory_iterator it(folder.empty() ? fs::path(".") : folder, ec), end; !ec && it != end; it.increment(ec))
    {
        const std::string other = PathShown(it->path().filename());
        const std::string shape = Shape(other);
        bool same = std::find(shapes.begin(), shapes.end(), shape) != shapes.end();
        if (same && !foreign)
        {
            // (the sheet's letters are known: they have to be the same ones)
            same = other.size() == own.size();
            for (size_t i = 0; same && i < own.size(); i++) same = (uint8_t)own[i] < 0x80 || own[i] == other[i];
        }
        if (!same || !IsFile(it->path())) continue;
        found = folder / it->path().filename();
        many++;
    }
    if (many == 1) return found;
    std::string shown = Utf8_FromForeign(own);
    if (shown.size() > 200) shown.resize(200);
    throw Error(many ? "The disc's list of tracks needs the file " + shown + ", and several files beside it could be that one."
                     : "The disc's list of tracks needs the file " + shown + ", which isn't next to it.");
}

}   // namespace discs
