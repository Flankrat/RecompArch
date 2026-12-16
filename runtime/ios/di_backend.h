// SPDX-License-Identifier: GPL-2.0-or-later
// How /dev/di's commands are served and answered (di.cpp decides what each command does):
//  * disc reads run in order on one background thread that writes straight into guest memory,
//    so the game's thread never waits on the PC's disk (that made the audio stutter);
//  * a read is answered no sooner than the drive would have read it: 6000 + 6 x length timebase
//    ticks after it was queued (about 10 MB/s and a fixed latency), even if the PC was faster;
//  * every reply goes out in command order, each at least one tick after the one before (IOS's
//    DI runs one command at a time; LEGO Indiana Jones hangs if a later reply overtakes a read).
#pragma once

#include <cstdint>

// Sets up the reply event (IOS_Init)
void DIBackend_Init();

// A read of the data partition (byte offset, as Disc_ReadPartition) into guest memory at dest
// (physical); answered with `value` once read and due
void DIBackend_QueuePartitionRead(uint32_t request, uint64_t offset, uint32_t length, uint32_t dest, int32_t value);
// The same from the disc image itself (Disc_ReadRaw)
void DIBackend_QueueRawRead(uint32_t request, uint64_t offset, uint32_t length, uint32_t dest, int32_t value);
// A command already done: answered with `value` after `delay` ticks (and after every earlier
// command). If immAddr is not 0, the word immValue is written there right before the answer
// (a drive's immediate-buffer result).
void DIBackend_QueueReply(uint32_t request, int32_t value, uint64_t delay, uint32_t immAddr = 0, uint32_t immValue = 0);

// The timebase ticks a read of `length` bytes takes
uint64_t DIBackend_ReadTicks(uint32_t length);
