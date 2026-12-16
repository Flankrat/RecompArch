// SPDX-License-Identifier: GPL-2.0-only
// Force-included into every non-MSVC translation unit of the runtime (see CMakeLists.txt) so
// shared code can keep using a handful of Microsoft CRT names on every platform.
#pragma once

#ifdef _WIN32
// Windows: the real CRT already has everything; only make sure the intrinsics and share flags
// are visible and that YieldProcessor() exists even when <windows.h> is not included.
#include <intrin.h>
#include <share.h>
#ifndef YieldProcessor
#define YieldProcessor _mm_pause
#endif
#else
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <strings.h>

// Always-inline function marker.
#ifndef __forceinline
#define __forceinline inline __attribute__((always_inline))
#endif

// Byte swaps with fixed widths (MSVC's unsigned long is 32 bits, so use uint32_t).
inline uint16_t _byteswap_ushort(uint16_t v) { return __builtin_bswap16(v); }
inline uint32_t _byteswap_ulong(uint32_t v) { return __builtin_bswap32(v); }
inline uint64_t _byteswap_uint64(uint64_t v) { return __builtin_bswap64(v); }

// Rotate left; the shift is reduced mod 32 and a zero shift avoids a 32-bit shift by 32.
inline uint32_t _rotl(uint32_t value, int shift)
{
    shift &= 31;
    return shift == 0 ? value : (value << shift) | (value >> (32 - shift));
}

// CPU spin-wait hint.
#if defined(__x86_64__) || defined(__i386__)
#define YieldProcessor() __builtin_ia32_pause()
#elif defined(__aarch64__)
#define YieldProcessor() __asm__ __volatile__("yield")
#else
#define YieldProcessor() ((void)0)
#endif

// fopen_s: returns 0 or errno; *file is always written (null on failure).
inline int fopen_s(FILE** file, const char* path, const char* mode)
{
    *file = std::fopen(path, mode);
    return *file ? 0 : errno;
}

// Wide-mode fopen: paths are already narrow on POSIX, only the mode string is wide.
// The mode is squeezed to ASCII (at most 7 characters).
inline FILE* _wfopen(const char* path, const wchar_t* mode)
{
    char narrow[8] = {};
    for (size_t i = 0; i < 7 && mode[i]; i++)
        narrow[i] = (char)mode[i];
    return std::fopen(path, narrow);
}

// Share-mode flag has no POSIX meaning; keep the name and ignore it.
#define _SH_DENYWR 0
inline FILE* _fsopen(const char* path, const char* mode, int /*shflag*/) { return std::fopen(path, mode); }

inline int _wfopen_s(FILE** file, const char* path, const wchar_t* mode)
{
    *file = _wfopen(path, mode);
    return *file ? 0 : errno;
}

// Time conversions with MSVC's argument order (destination first).
inline int localtime_s(struct tm* out, const time_t* t) { return localtime_r(t, out) ? 0 : errno; }
inline int gmtime_s(struct tm* out, const time_t* t) { return gmtime_r(t, out) ? 0 : errno; }

// Case-insensitive compares.
#define _stricmp strcasecmp
#define _strnicmp strncasecmp

// Bounded copy; truncates to size-1 characters and always terminates.
// A null destination or zero size gives EINVAL without touching memory; a null source gives
// EINVAL and leaves an empty string in the destination.
inline int strcpy_s(char* dst, size_t size, const char* src)
{
    if (!dst || size == 0)
        return EINVAL;
    if (!src)
    {
        dst[0] = '\0';
        return EINVAL;
    }
    std::strncpy(dst, src, size - 1);
    dst[size - 1] = '\0';
    return 0;
}

// Array form: the size comes from the array type.
template <size_t N>
inline int strcpy_s(char (&dst)[N], const char* src) { return strcpy_s(dst, N, src); }

// Copy at most min(count, size-1) characters, stopping at the source's end; truncation is not an error.
inline int strncpy_s(char* dst, size_t size, const char* src, size_t count)
{
    if (!dst || size == 0)
        return EINVAL;
    if (!src)
    {
        dst[0] = '\0';
        return EINVAL;
    }
    size_t n = 0;
    while (n < count && n < size - 1 && src[n])
    {
        dst[n] = src[n];
        n++;
    }
    dst[n] = '\0';
    return 0;
}

// 64-bit file positions and UTC mktime map straight to their POSIX/glibc equivalents.
#define _fseeki64 fseeko
#define _ftelli64 ftello
#define _mkgmtime timegm

// Number of elements in a C array.
template <typename T, size_t N>
constexpr size_t _countof(const T (&)[N]) { return N; }
#endif
