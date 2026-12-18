// SPDX-License-Identifier: GPL-2.0-or-later
// Force-included into every non-MSVC translation unit of the runtime (see CMakeLists.txt) so
// shared code can keep using a handful of Microsoft CRT names on every platform.
#pragma once

#ifdef _WIN32
// Windows: the real CRT already has everything; only make sure the intrinsics and share flags
// are visible and that YieldProcessor() exists even when <windows.h> is not included.
#include <intrin.h>
#include <share.h>
#ifndef YieldProcessor
// without windows.h the bare name stands for the SSE2 pause intrinsic
#define YieldProcessor _mm_pause
#endif
#else
#include <cstdint>
#include <cstddef>
#include <ctime>
#include <cstdio>
#include <cerrno>
#include <cstring>
#include <sys/types.h>  // off_t for the 64-bit file positions
#include <strings.h>    // strcasecmp, strncasecmp

#ifndef __forceinline
#define __forceinline inline __attribute__((always_inline))
#endif

// MSVC byte-order reversal, one width at a time
inline uint16_t _byteswap_ushort(uint16_t narrowWord)
{
    return static_cast<uint16_t>((narrowWord >> 8) | (narrowWord << 8));
}
inline uint32_t _byteswap_ulong(uint32_t fullWord)
{
    return __builtin_bswap32(fullWord);
}
inline uint64_t _byteswap_uint64(uint64_t wideWord)
{
    // reverse each half on its own, then trade the halves' places
    const uint64_t upperHalfReversed = _byteswap_ulong(static_cast<uint32_t>(wideWord >> 32));
    const uint64_t lowerHalfReversed = _byteswap_ulong(static_cast<uint32_t>(wideWord));
    return (lowerHalfReversed << 32) | upperHalfReversed;
}

// Left rotation of a 32-bit word; the count wraps every 32 steps.
inline uint32_t _rotl(uint32_t pattern, int amount)
{
    const unsigned reducedShift = static_cast<unsigned>(amount) & 31u;
    if (reducedShift == 0u) return pattern;   // a whole turn (or none) leaves the bits in place
    return (pattern >> (32u - reducedShift)) | (pattern << reducedShift);
}

// Busy-loop hint for the processor this is built for
#if defined(__x86_64__) || defined(__i386__)
#define YieldProcessor() __builtin_ia32_pause()
#elif defined(__aarch64__)
#define YieldProcessor() __asm__ __volatile__("yield")
#else
#define YieldProcessor() static_cast<void>(0)
#endif

namespace CompatibilityShims
{
// Puts a freshly opened stream into the caller's slot (null when opening failed) and gives the
// MSVC-style status: 0, or the errno the failed open left behind.
inline int HandOverOpenedFile(FILE* stream, FILE** destinationSlot)
{
    *destinationSlot = stream;
    if (stream != nullptr) return 0;
    return errno;
}

// Longest mode prefix kept when a wide mode is turned into a narrow one.
inline constexpr size_t modeCharacterLimit = 7;

// Narrows each wide mode character by a plain cast until the mode ends or the limit is reached,
// and closes the narrow copy with a terminator right after the last character written.
inline void NarrowWideMode(const wchar_t* wideMode, char (&narrowMode)[modeCharacterLimit + 1])
{
    size_t narrowedCount = 0;
    while (narrowedCount != modeCharacterLimit)
    {
        const wchar_t modeCharacter = wideMode[narrowedCount];
        if (modeCharacter == L'\0') break;
        narrowMode[narrowedCount++] = static_cast<char>(modeCharacter);
    }
    narrowMode[narrowedCount] = '\0';
}
}   // namespace CompatibilityShims

// Paths are narrow here already; only the access string arrives wide.
inline FILE* _wfopen(const char* fileName, const wchar_t* wideAccess)
{
    char narrowMode[CompatibilityShims::modeCharacterLimit + 1];
    CompatibilityShims::NarrowWideMode(wideAccess, narrowMode);
    return std::fopen(fileName, narrowMode);
}

inline int _wfopen_s(FILE** handleOut, const char* fileName, const wchar_t* wideAccess)
{
    return CompatibilityShims::HandOverOpenedFile(_wfopen(fileName, wideAccess), handleOut);
}

inline int fopen_s(FILE** handleOut, const char* fileName, const char* access)
{
    return CompatibilityShims::HandOverOpenedFile(std::fopen(fileName, access), handleOut);
}

// Sharing restrictions do not exist on these systems: the flag is accepted and dropped.
#define _SH_DENYWR 0
inline FILE* _fsopen(const char* fileName, const char* access, int /*sharing, ignored*/)
{
    return std::fopen(fileName, access);
}

// Calendar conversions with the destination first, as MSVC orders them
inline int localtime_s(tm* broken, const time_t* moment)
{
    return localtime_r(moment, broken) != nullptr ? 0 : errno;
}
inline int gmtime_s(tm* broken, const time_t* moment)
{
    return gmtime_r(moment, broken) != nullptr ? 0 : errno;
}

// Case-blind comparisons under their MSVC names
inline int _stricmp(const char* left, const char* right)
{
    return strcasecmp(left, right);
}
inline int _strnicmp(const char* left, const char* right, size_t compareLimit)
{
    return strncasecmp(left, right, compareLimit);
}

namespace CompatibilityShims
{
// Status for the bounded copies' bad arguments: EINVAL (after emptying the buffer when only the
// text is missing), or 0 when the copy may go ahead.
inline int RejectInvalidCopy(char* buffer, size_t bufferBytes, const char* text)
{
    if (buffer == nullptr || bufferBytes == 0) return EINVAL;
    if (text == nullptr)
    {
        *buffer = '\0';
        return EINVAL;
    }
    return 0;
}

// Moves characters across until the text runs out or characterLimit of them are done; returns how many.
inline size_t CopyCharactersUpToLimit(char* buffer, const char* text, size_t characterLimit)
{
    size_t copiedCount = 0;
    while (copiedCount < characterLimit && text[copiedCount] != '\0')
    {
        buffer[copiedCount] = text[copiedCount];
        ++copiedCount;
    }
    return copiedCount;
}
}   // namespace CompatibilityShims

// Fits as much of the text as leaves room for a terminator, then zeroes the whole rest of the buffer.
inline int strcpy_s(char* buffer, size_t bufferBytes, const char* text)
{
    if (const int status = CompatibilityShims::RejectInvalidCopy(buffer, bufferBytes, text)) return status;
    const size_t copiedCount = CompatibilityShims::CopyCharactersUpToLimit(buffer, text, bufferBytes - 1);
    std::memset(buffer + copiedCount, 0, bufferBytes - copiedCount);
    return 0;
}
template <size_t ArrayLength>
inline int strcpy_s(char (&buffer)[ArrayLength], const char* text)
{
    return strcpy_s(buffer, ArrayLength, text);
}

// Like strcpy_s with an extra cap on characters; only one terminator is written after them.
inline int strncpy_s(char* buffer, size_t bufferBytes, const char* text, size_t mostCharacters)
{
    if (const int status = CompatibilityShims::RejectInvalidCopy(buffer, bufferBytes, text)) return status;
    const size_t characterLimit = mostCharacters < bufferBytes - 1 ? mostCharacters : bufferBytes - 1;
    buffer[CompatibilityShims::CopyCharactersUpToLimit(buffer, text, characterLimit)] = '\0';
    return 0;
}

// 64-bit file positions and the UTC inverse of gmtime
inline int _fseeki64(FILE* stream, int64_t distance, int whence)
{
    return fseeko(stream, static_cast<off_t>(distance), whence);
}
inline int64_t _ftelli64(FILE* stream)
{
    return static_cast<int64_t>(ftello(stream));
}
inline time_t _mkgmtime(tm* broken)
{
    return timegm(broken);
}

// Number of elements in a built-in array, usable at compile time
template <typename ElementType, size_t ElementCount>
inline constexpr size_t _countof(const ElementType (&)[ElementCount]) noexcept
{
    return ElementCount;
}
#endif
