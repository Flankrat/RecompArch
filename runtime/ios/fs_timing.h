// SPDX-License-Identifier: GPL-2.0-or-later
// How long /dev/fs takes to answer, in timebase ticks: every figure the FS proxy (fs_proxy.cpp)
// uses, in one place. These are Dolphin's (IOS/FS/FileSystemProxy.cpp at commit 44f6a70,
// measured on consoles: a superblock flush per change to the file table, a cluster read or
// write per 16 KiB, the FS module's memcpy for cached reads and writes, path lookups).
//
// RecompArch's IOS answered /dev/fs faster before: a file read 2000 + bytes/4 ticks, a file
// write 4000 + bytes/2 ticks, everything else 200 ticks. If the loading-time check finds
// Dolphin's figures too slow, this is the file to change.
#pragma once

#include <cstdint>

namespace IOS::HLE::FSTiming
{
// the IPC overhead of every FS command (device.h IPC_OVERHEAD_TICKS has the same value)
constexpr uint64_t kOverhead = 2700;

// a superblock write (any create, delete, rename, attribute change, or a file closed after
// writing): IOS28 and IOS80, older IOSes, the rest
constexpr uint64_t kSuperblockWriteIOS28or80 = 3350000;
constexpr uint64_t kSuperblockWriteOld = 4100000;
constexpr uint64_t kSuperblockWrite = 3170000;

// writing one 16 KiB cluster: older IOSes, the rest
constexpr uint64_t kClusterWriteOld = 370000;
constexpr uint64_t kClusterWrite = 300000;

// reading one 16 KiB cluster: IOS28 and IOS80, older IOSes, the rest
constexpr uint64_t kClusterReadIOS28or80 = 125000;
constexpr uint64_t kClusterReadOld = 165000;
constexpr uint64_t kClusterRead = 115000;

// a cached read or write (memcpy in the FS module): ticks = a * bytes + b
constexpr double kMemcpyPerByteOld = 1.0, kMemcpyBaseOld = 3.0;
constexpr double kMemcpyPerByte = 0.636, kMemcpyBase = 150.0;

// the free cluster check of a cached write
constexpr uint64_t kFreeClusterCheck = 1000;

// path lookups: per path component, and when FS looks the parent and the name up apart
constexpr uint64_t kLookupPerComponent = 680;
constexpr uint64_t kSplitLookupBase = 1000;
constexpr uint64_t kSplitLookupPerComponent = 340;
// a path ending in '/' (rejected early)
constexpr uint64_t kLookupTrailingSlash = 300;
}   // namespace IOS::HLE::FSTiming
