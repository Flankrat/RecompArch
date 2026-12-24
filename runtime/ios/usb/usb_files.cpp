// SPDX-License-Identifier: GPL-3.0-or-later
// usb_compat.h's files (Dolphin's File::IOFile), for the emulated figures' files.
#include "usb_compat.h"

#include <cstdio>

namespace File
{
IOFile::IOFile(const std::string& path, const char* mode)
{
#ifdef _WIN32
    // (UTF-8 path names)
    std::wstring w;
    for (size_t i = 0; i < path.size();)
    {
        unsigned c = (unsigned char)path[i++];
        int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
        if (extra) c &= 0x3F >> extra;
        while (extra-- > 0 && i < path.size()) c = (c << 6) | ((unsigned char)path[i++] & 0x3F);
        if (c >= 0x10000)
        {
            c -= 0x10000;
            w += (wchar_t)(0xD800 + (c >> 10));
            w += (wchar_t)(0xDC00 + (c & 0x3FF));
        }
        else
            w += (wchar_t)c;
    }
    std::wstring m(mode, mode + strlen(mode));
    m_file = _wfopen(w.c_str(), m.c_str());
#else
    m_file = fopen(path.c_str(), mode);
#endif
}

IOFile::~IOFile() { Close(); }

IOFile& IOFile::operator=(IOFile&& o) noexcept
{
    if (this != &o)
    {
        Close();
        m_file = o.m_file;
        o.m_file = nullptr;
    }
    return *this;
}

bool IOFile::Close()
{
    if (!m_file) return false;
    fclose((FILE*)m_file);
    m_file = nullptr;
    return true;
}

bool IOFile::ReadBytes(void* data, size_t n) { return m_file && fread(data, 1, n, (FILE*)m_file) == n; }
bool IOFile::WriteBytes(const void* data, size_t n) { return m_file && fwrite(data, 1, n, (FILE*)m_file) == n; }
bool IOFile::Flush() { return m_file && fflush((FILE*)m_file) == 0; }

bool IOFile::Seek(s64 off, SeekOrigin origin)
{
    if (!m_file) return false;
    const int whence = origin == SeekOrigin::Begin ? SEEK_SET : origin == SeekOrigin::Current ? SEEK_CUR : SEEK_END;
#ifdef _WIN32
    return _fseeki64((FILE*)m_file, off, whence) == 0;
#else
    return fseeko((FILE*)m_file, (off_t)off, whence) == 0;
#endif
}

u64 IOFile::GetSize() const
{
    if (!m_file) return 0;
    FILE* f = (FILE*)m_file;
#ifdef _WIN32
    const s64 pos = _ftelli64(f);
    _fseeki64(f, 0, SEEK_END);
    const s64 size = _ftelli64(f);
    _fseeki64(f, pos, SEEK_SET);
#else
    const off_t pos = ftello(f);
    fseeko(f, 0, SEEK_END);
    const off_t size = ftello(f);
    fseeko(f, pos, SEEK_SET);
#endif
    return size < 0 ? 0 : (u64)size;
}
}   // namespace File
