// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// fsync that keeps its word on a Mac as well. There fsync only hands the data to the drive, which may keep it in a memory of its own that
// a power cut empties; F_FULLFSYNC waits until the drive has written it (Apple's manual page of fsync says so).
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>

// As fsync: 0, or -1 with errno
inline int FullSync(int fd)
{
#ifdef F_FULLFSYNC
    if (fcntl(fd, F_FULLFSYNC) != -1) return 0;
    if (errno == EINTR || errno == EIO || errno == ENOSPC) return -1;
    // (many network and foreign drives don't know it: fsync is all there is)
#endif
    return fsync(fd);
}
