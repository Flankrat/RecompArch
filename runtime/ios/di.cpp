// Copyright 2008 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
//
// From Dolphin (https://github.com/dolphin-emu/dolphin) at commit 44f6a70, GPL-2.0-or-later:
// /dev/di, Source/Core/Core/IOS/DI/DI.h and DI.cpp (DIDevice: IOCtl, StartIOCtl, WriteIfFits,
// StartDMATransfer, StartImmediateTransfer, IOCtlV, ChangePartition, InitializeIfFirstTime,
// ResetDIRegisters), with the drive's answers they rely on from Source/Core/Core/HW/DVD/
// DVDInterface.cpp/.h (ExecuteCommand: Inquiry, Read DiscID, Seek, ReadBCA, RequestError, the
// commands a retail drive refuses; SetInterruptEnabled, ClearInterrupt; DriveError, DICommand).
// RecompArch changes:
// - the DI registers IOS writes through MMIO are a small drive model here (Drive): the command
//   buffer, DIMAR/DILENGTH, DIIMMBUF, DISR, DICVR, DICR and the drive's error code;
// - the disc is the installed game folder (disc.h): decrypting reads come from the data partition
//   as Disc_ReadPartition serves it, unencrypted reads from Disc_ReadRaw, the disc ID from
//   Disc_Header, the TMD of DVDLowOpenPartition from tmd.bin (as much as fits) with a zero error
//   word (no ES verification);
// - how reads are done and when every reply goes out is RecompArch's (di_backend.h): reads on a
//   background thread, due 6000 + 6 x length ticks after they were queued; every reply strictly
//   in command order. Commands are started as they arrive (Dolphin starts one only after the one
//   before has finished); with replies in order, what the game sees is the same. IOCtlVs go
//   through the same ordered replies;
// - the error-001 probe reads past a single- and a dual-layer disc's end always fail with "LBA
//   out of range" (Dolphin checks them against the disc's real size; ours have none);
// - the drive is always ready (the disc ID counts as read: the game was booted as the apploader
//   would have booted it);
// - the boot state of Source/Core/Core/Boot/Boot_BS2Emu.cpp (EmulatedBS2_Wii: InitializeIfFirstTime,
//   then ChangePartition to the data partition) is set by BootDIWithPartition, which IOS_Init calls
//   for a Wii disc; the ES side of that boot (DIVerify) is es.cpp's always-active title context;
// - DVDLowReset doesn't touch the GPIO and reset registers (no Starlet here);
// - an IOCtlV without vectors is refused (Dolphin reads the first one regardless);
// - log lines worded afresh, at info level only with RECOMP_IOS_TRACE; save states, analytics
//   and the Triforce media board are left out.
#include "device.h"
#include "di_backend.h"
#include "disc.h"

#include "../cpu/cpu.h"

#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <vector>

namespace IOS::HLE
{
namespace
{
bool Trace()
{
    static const bool on = std::getenv("RECOMP_IOS_TRACE") != nullptr;
    return on;
}
#define DI_LOG(...) do { if (Trace()) LOG_INFO(__VA_ARGS__); } while (0)

// ---- DVDInterface.h
enum class DICommand : u8
{
    Inquiry = 0x12,
    ReportKey = 0xa4,
    Read = 0xa8,
    Seek = 0xab,
    ReadDVDMetadata = 0xad,
    ReadDVD = 0xd0,
    ReadDVDConfig = 0xd1,
    StopLaser = 0xd2,
    Offset = 0xd9,
    ReadBCA = 0xda,
    RequestDiscStatus = 0xdb,
    RequestRetryNumber = 0xdc,
    SetMaximumRotation = 0xdd,
    SerMeasControl = 0xdf,
    RequestError = 0xe0,
    AudioStream = 0xe1,
    RequestAudioStatus = 0xe2,
    StopMotor = 0xe3,
    AudioBufferConfig = 0xe4,
};

// Actual drive error codes, which fill the remaining 3 bytes
enum class DriveError : u32
{
    None = 0x00000,           // No error.
    InvalidCommand = 0x52000, // Invalid command operation code.
    BlockOOB = 0x52100,       // Logical block address out of bounds.
};

enum class DIInterruptType : int
{
    DEINT = 0,
    TCINT = 1,
    BRKINT = 2,
    CVRINT = 3,
};

// (DVDInterface.cpp MINIMUM_COMMAND_LATENCY_US)
constexpr u64 MINIMUM_COMMAND_LATENCY_US = 300;

// ---- RecompArch: the drive's registers as IOS sees them
struct Drive
{
    std::array<u32, 3> cmd{};
    u32 dimar = 0, dilength = 0, diimmbuf = 0;
    // DISR bits: DEINTMASK 1, DEINT 2, TCINTMASK 3, TCINT 4, BRKINTMASK 5, BRKINT 6
    u32 disr = 0;
    // DICVR bits: CVR 0 (cover open), CVRINTMASK 1, CVRINT 2
    u32 dicvr = 0;
    u32 dicr = 0;
    DriveError error = DriveError::None;
};
}  // namespace

class DIDevice final : public EmulationDevice
{
public:
    DIDevice(EmulationKernel& ios, const std::string& device_name) : EmulationDevice(ios, device_name) {}

    std::optional<IPCReply> Open(const OpenRequest& request) override;
    std::optional<IPCReply> IOCtl(const IOCtlRequest& request) override;
    std::optional<IPCReply> IOCtlV(const IOCtlVRequest& request) override;

    enum class DIIoctl : u32
    {
        DVDLowInquiry = 0x12,
        DVDLowReadDiskID = 0x70,
        DVDLowRead = 0x71,
        DVDLowWaitForCoverClose = 0x79,
        DVDLowGetCoverRegister = 0x7a,  // DVDLowPrepareCoverRegister
        DVDLowNotifyReset = 0x7e,
        DVDLowSetSpinupFlag = 0x7f,
        DVDLowReadDvdPhysical = 0x80,
        DVDLowReadDvdCopyright = 0x81,
        DVDLowReadDvdDiscKey = 0x82,
        DVDLowGetLength = 0x83,
        DVDLowGetImmBuf = 0x84,  // Unconfirmed name
        DVDLowMaskCoverInterrupt = 0x85,
        DVDLowClearCoverInterrupt = 0x86,
        DVDLowUnmaskStatusInterrupts = 0x87,  // Dummied out, ID is educated guess
        DVDLowGetCoverStatus = 0x88,
        DVDLowUnmaskCoverInterrupt = 0x89,
        DVDLowReset = 0x8a,
        DVDLowOpenPartition = 0x8b,  // ioctlv only
        DVDLowClosePartition = 0x8c,
        DVDLowUnencryptedRead = 0x8d,
        DVDLowEnableDvdVideo = 0x8e,
        DVDLowGetNoDiscOpenPartitionParams = 0x90,       // ioctlv, dummied out
        DVDLowNoDiscOpenPartition = 0x91,                // ioctlv, dummied out
        DVDLowGetNoDiscBufferSizes = 0x92,               // ioctlv, dummied out
        DVDLowOpenPartitionWithTmdAndTicket = 0x93,      // ioctlv
        DVDLowOpenPartitionWithTmdAndTicketView = 0x94,  // ioctlv
        DVDLowGetStatusRegister = 0x95,                  // DVDLowPrepareStatusRegsiter
        DVDLowGetControlRegister = 0x96,                 // DVDLowPrepareControlRegister
        DVDLowReportKey = 0xa4,
        // 0xa8 is unusable externally
        DVDLowSeek = 0xab,
        DVDLowReadDvd = 0xd0,
        DVDLowReadDvdConfig = 0xd1,
        DVDLowStopLaser = 0xd2,
        DVDLowOffset = 0xd9,
        DVDLowReadDiskBca = 0xda,
        DVDLowRequestDiscStatus = 0xdb,
        DVDLowRequestRetryNumber = 0xdc,
        DVDLowSetMaximumRotation = 0xdd,
        DVDLowSerMeasControl = 0xdf,
        DVDLowRequestError = 0xe0,
        DVDLowAudioStream = 0xe1,
        DVDLowRequestAudioStatus = 0xe2,
        DVDLowStopMotor = 0xe3,
        DVDLowAudioBufferConfig = 0xe4,
    };

    enum class DIResult : s32
    {
        Success = 1,
        DriveError = 2,
        CoverClosed = 4,
        ReadTimedOut = 16,
        SecurityError = 32,
        VerifyError = 64,
        BadArgument = 128,
    };

private:
    // (Dolphin: friend class ::CBoot, whose Wii boot opens the data partition)
    friend void BootDIWithPartition(u64 partition_offset);

    // (RecompArch: what StartIOCtl did with the command)
    enum class Started
    {
        Answered,  // a result to reply with (after the IPC overhead)
        Drive,     // handed to the drive: reply when it is done
        Queued,    // a read was queued: it replies itself
    };

    Started StartIOCtl(const IOCtlRequest& request, DIResult* result);
    DIResult WriteIfFits(const IOCtlRequest& request, u32 value);
    Started StartDMATransfer(u32 command_length, const IOCtlRequest& request, DIResult* result);
    Started StartImmediateTransfer(const IOCtlRequest& request, bool write_to_buf = true);

    // (DVDInterface::ExecuteCommand, for the commands IOS sends: what the drive answers; nothing
    // when the command became a queued read, which answers itself)
    std::optional<DIInterruptType> ExecuteDriveCommand(const IOCtlRequest& request);

    void ChangePartition(std::optional<u64> partition);
    void InitializeIfFirstTime();
    void ResetDIRegisters();
    void SetInterruptEnabled(DIInterruptType interrupt, bool enabled);
    void ClearInterrupt(DIInterruptType interrupt);

    Drive m_drive;
    bool m_copy_diimmbuf = false;
    std::optional<u64> m_current_partition;   // (DiscIO::Partition: its offset, or none)
    bool m_has_initialized = false;
    u32 m_last_length = 0;
};

std::optional<IPCReply> DIDevice::Open(const OpenRequest& request)
{
    InitializeIfFirstTime();
    return Device::Open(request);
}

std::optional<IPCReply> DIDevice::IOCtl(const IOCtlRequest& request)
{
    InitializeIfFirstTime();

    auto& system = GetSystem();
    auto& memory = system.GetMemory();
    const u8 command = memory.Read_U8(request.buffer_in);
    if (request.request != command)
    {
        DI_LOG("/dev/di: ioctl {:#04x} with command {:#04x} in its buffer; going by the ioctl", request.request,
               command);
    }

    // (RecompArch: every command is answered through the backend, in order)
    m_copy_diimmbuf = false;
    DIResult result = DIResult::Success;
    switch (StartIOCtl(request, &result))
    {
    case Started::Answered:
        DIBackend_QueueReply(request.address, static_cast<s32>(result), IPC_OVERHEAD_TICKS);
        break;
    case Started::Drive:
    {
        const std::optional<DIInterruptType> type = ExecuteDriveCommand(request);
        if (!type)
            break;
        const DIResult r = *type == DIInterruptType::TCINT ? DIResult::Success : DIResult::DriveError;
        const u64 latency = MINIMUM_COMMAND_LATENCY_US * TB_FREQ / 1000000;
        DIBackend_QueueReply(request.address, static_cast<s32>(r), latency, m_copy_diimmbuf ? request.buffer_out : 0,
                             m_drive.diimmbuf);
        break;
    }
    case Started::Queued:
        break;
    }

    // the reply goes out when the command has been executed
    return std::nullopt;
}

DIDevice::DIResult DIDevice::WriteIfFits(const IOCtlRequest& request, u32 value)
{
    if (request.buffer_out_size < 4)
    {
        WARN_LOG_FMT(IOS_DI, "/dev/di: no room for the 4-byte answer; security error");
        return DIResult::SecurityError;
    }
    auto& system = GetSystem();
    auto& memory = system.GetMemory();
    memory.Write_U32(value, request.buffer_out);
    return DIResult::Success;
}

namespace
{
struct DiscRange
{
    u32 start;
    u32 end;
    bool is_error_001_range;
};
}  // namespace

DIDevice::Started DIDevice::StartIOCtl(const IOCtlRequest& request, DIResult* result)
{
    auto answer = [&](DIResult r) {
        *result = r;
        return Started::Answered;
    };
    if (request.buffer_in_size != 0x20)
    {
        WARN_LOG_FMT(IOS_DI, "/dev/di: ioctl input of {:#x} bytes (it must be 0x20)", request.buffer_in_size);
        return answer(DIResult::SecurityError);
    }

    auto& system = GetSystem();
    auto& memory = system.GetMemory();
    auto& cmd = m_drive.cmd;

    switch (static_cast<DIIoctl>(request.request))
    {
    case DIIoctl::DVDLowInquiry:
        DI_LOG("/dev/di: inquiry");
        cmd = {0x12000000, 0, cmd[2]};
        return StartDMATransfer(0x20, request, result);
    case DIIoctl::DVDLowReadDiskID:
        DI_LOG("/dev/di: read disc ID");
        cmd = {0xA8000040, 0, 0x20};
        return StartDMATransfer(0x20, request, result);
    case DIIoctl::DVDLowRead:
    {
        const u32 length = memory.Read_U32(request.buffer_in + 4);
        const u32 position = memory.Read_U32(request.buffer_in + 8);
        if (!m_current_partition)
        {
            WARN_LOG_FMT(IOS_DI, "/dev/di: decrypting read with no partition open");
            return answer(DIResult::SecurityError);
        }
        if (request.buffer_out_size < length)
        {
            WARN_LOG_FMT(IOS_DI, "/dev/di: read of {:#x} bytes into a buffer of {:#x}; security error", length,
                         request.buffer_out_size);
            return answer(DIResult::SecurityError);
        }
        m_last_length = position;  // An actual mistake in IOS
        DIBackend_QueuePartitionRead(request.address, static_cast<u64>(position) << 2, length, request.buffer_out,
                                     static_cast<s32>(DIResult::Success));
        return Started::Queued;
    }
    case DIIoctl::DVDLowWaitForCoverClose:
        // This is a bit awkward to implement, as it doesn't return for a long time, so just act as if
        // the cover was immediately closed
        return answer(DIResult::CoverClosed);
    case DIIoctl::DVDLowGetCoverRegister:
        return answer(WriteIfFits(request, m_drive.dicvr));
    case DIIoctl::DVDLowNotifyReset:
        ResetDIRegisters();
        return answer(DIResult::Success);
    case DIIoctl::DVDLowSetSpinupFlag:
        WARN_LOG_FMT(IOS_DI, "/dev/di: set-spinup-flag is not a command IOS takes; refused");
        return answer(DIResult::BadArgument);
    case DIIoctl::DVDLowReadDvdPhysical:
    {
        const u8 position = memory.Read_U8(request.buffer_in + 7);
        cmd = {0xAD000000u | (position << 8), 0, 0};
        return StartDMATransfer(0x800, request, result);
    }
    case DIIoctl::DVDLowReadDvdCopyright:
    {
        const u8 position = memory.Read_U8(request.buffer_in + 7);
        cmd = {0xAD010000u | (position << 8), 0, 0};
        return StartImmediateTransfer(request);
    }
    case DIIoctl::DVDLowReadDvdDiscKey:
    {
        const u8 position = memory.Read_U8(request.buffer_in + 7);
        cmd = {0xAD020000u | (position << 8), 0, 0};
        return StartDMATransfer(0x800, request, result);
    }
    case DIIoctl::DVDLowGetLength:
        return answer(WriteIfFits(request, m_last_length));
    case DIIoctl::DVDLowGetImmBuf:
        return answer(WriteIfFits(request, m_drive.diimmbuf));
    case DIIoctl::DVDLowMaskCoverInterrupt:
        SetInterruptEnabled(DIInterruptType::CVRINT, false);
        return answer(DIResult::Success);
    case DIIoctl::DVDLowClearCoverInterrupt:
        ClearInterrupt(DIInterruptType::CVRINT);
        return answer(DIResult::Success);
    case DIIoctl::DVDLowUnmaskStatusInterrupts:
        // Dummied out
        return answer(DIResult::Success);
    case DIIoctl::DVDLowGetCoverStatus:
        // (the disc is always in)
        return answer(WriteIfFits(request, 2));
    case DIIoctl::DVDLowUnmaskCoverInterrupt:
        SetInterruptEnabled(DIInterruptType::CVRINT, true);
        return answer(DIResult::Success);
    case DIIoctl::DVDLowReset:
        ResetDIRegisters();
        return answer(DIResult::Success);
    case DIIoctl::DVDLowOpenPartition:
        WARN_LOG_FMT(IOS_DI, "/dev/di: open-partition sent as an ioctl; refused");
        return answer(DIResult::SecurityError);
    case DIIoctl::DVDLowClosePartition:
        ChangePartition(std::nullopt);
        return answer(DIResult::Success);
    case DIIoctl::DVDLowUnencryptedRead:
    {
        const u32 length = memory.Read_U32(request.buffer_in + 4);
        const u32 position = memory.Read_U32(request.buffer_in + 8);
        const u32 end = position + (length >> 2);  // a 32-bit offset
        // (start, end) as 32-bit offsets
        // Older IOS versions only accept the first range.  Later versions added the extra ranges to
        // check how the drive responds to out of bounds reads (an error 001 check).
        constexpr std::array<DiscRange, 3> valid_ranges = {
            DiscRange{0, 0x14000, false},  // "System area"
            DiscRange{0x460A0000, 0x460A0008, true},
            DiscRange{0x7ED40000, 0x7ED40008, true},
        };
        for (auto range : valid_ranges)
        {
            if (range.start <= position && position <= range.end && range.start <= end && end <= range.end)
            {
                cmd = {0xA8000000, position, length};
                if (range.is_error_001_range)
                {
                    // (RecompArch: past the end of the disc, as a retail disc answers)
                    m_last_length = length;
                    m_drive.error = DriveError::BlockOOB;
                    DI_LOG("/dev/di: probe read past the disc's end at {:#x}: out of range", position);
                    return answer(DIResult::DriveError);
                }
                return StartDMATransfer(length, request, result);
            }
        }
        WARN_LOG_FMT(IOS_DI, "/dev/di: unencrypted read outside the areas IOS allows ({:#x}); refused", position);
        return answer(DIResult::SecurityError);
    }
    case DIIoctl::DVDLowEnableDvdVideo:
        WARN_LOG_FMT(IOS_DI, "/dev/di: enable-DVD-video refused");
        return answer(DIResult::SecurityError);
    // There are a bunch of ioctlvs that are also (unintentionally) usable as ioctls; reject these in
    // Dolphin as games are unlikely to use them.
    case DIIoctl::DVDLowGetNoDiscOpenPartitionParams:
    case DIIoctl::DVDLowNoDiscOpenPartition:
    case DIIoctl::DVDLowGetNoDiscBufferSizes:
    case DIIoctl::DVDLowOpenPartitionWithTmdAndTicket:
    case DIIoctl::DVDLowOpenPartitionWithTmdAndTicketView:
        WARN_LOG_FMT(IOS_DI, "/dev/di: partition command {:#04x} sent as an ioctl; refused", request.request);
        return answer(DIResult::SecurityError);
    case DIIoctl::DVDLowGetStatusRegister:
        return answer(WriteIfFits(request, m_drive.disr));
    case DIIoctl::DVDLowGetControlRegister:
        return answer(WriteIfFits(request, m_drive.dicr));
    case DIIoctl::DVDLowReportKey:
    {
        const u8 param1 = memory.Read_U8(request.buffer_in + 7);
        const u32 param2 = memory.Read_U32(request.buffer_in + 8);
        cmd = {0xA4000000u | (param1 << 16), param2 & 0xFFFFFF, 0};
        return StartDMATransfer(0x20, request, result);
    }
    case DIIoctl::DVDLowSeek:
    {
        const u32 position = memory.Read_U32(request.buffer_in + 4);  // 32-bit offset
        cmd = {0xAB000000, position, cmd[2]};
        return StartImmediateTransfer(request, false);
    }
    case DIIoctl::DVDLowReadDvd:
    {
        const u8 flag1 = memory.Read_U8(request.buffer_in + 7);
        const u8 flag2 = memory.Read_U8(request.buffer_in + 11);
        const u32 length = memory.Read_U32(request.buffer_in + 12);
        const u32 position = memory.Read_U32(request.buffer_in + 16);
        cmd = {0xD0000000u | ((flag1 & 1) << 7) | ((flag2 & 1) << 6), position & 0xFFFFFF, length & 0xFFFFFF};
        return StartDMATransfer(0x800 * length, request, result);
    }
    case DIIoctl::DVDLowReadDvdConfig:
    {
        const u8 flag1 = memory.Read_U8(request.buffer_in + 7);
        const u8 param2 = memory.Read_U8(request.buffer_in + 11);
        const u32 position = memory.Read_U32(request.buffer_in + 12);
        cmd = {0xD1000000u | ((flag1 & 1) << 16) | param2, position & 0xFFFFFF, 0};
        return StartImmediateTransfer(request);
    }
    case DIIoctl::DVDLowStopLaser:
        cmd = {0xD2000000, cmd[1], cmd[2]};
        return StartImmediateTransfer(request);
    case DIIoctl::DVDLowOffset:
    {
        const u8 flag = memory.Read_U8(request.buffer_in + 7);
        const u32 offset = memory.Read_U32(request.buffer_in + 8);
        cmd = {0xD9000000u | ((flag & 1) << 16), offset, cmd[2]};
        return StartImmediateTransfer(request);
    }
    case DIIoctl::DVDLowReadDiskBca:
        cmd = {0xDA000000, cmd[1], cmd[2]};
        return StartDMATransfer(0x40, request, result);
    case DIIoctl::DVDLowRequestDiscStatus:
        cmd = {0xDB000000, cmd[1], cmd[2]};
        return StartImmediateTransfer(request);
    case DIIoctl::DVDLowRequestRetryNumber:
        cmd = {0xDC000000, cmd[1], cmd[2]};
        return StartImmediateTransfer(request);
    case DIIoctl::DVDLowSetMaximumRotation:
    {
        const u8 speed = memory.Read_U8(request.buffer_in + 7);
        cmd = {0xDD000000u | ((speed & 3) << 16), cmd[1], cmd[2]};
        return StartImmediateTransfer(request, false);
    }
    case DIIoctl::DVDLowSerMeasControl:
    {
        const u8 flag1 = memory.Read_U8(request.buffer_in + 7);
        const u8 flag2 = memory.Read_U8(request.buffer_in + 11);
        cmd = {0xDF000000u | ((flag1 & 1) << 17) | ((flag2 & 1) << 16), cmd[1], cmd[2]};
        return StartDMATransfer(0x20, request, result);
    }
    case DIIoctl::DVDLowRequestError:
        cmd = {0xE0000000, cmd[1], cmd[2]};
        return StartImmediateTransfer(request);
    case DIIoctl::DVDLowAudioStream:
    {
        const u8 mode = memory.Read_U8(request.buffer_in + 7);
        const u32 length = memory.Read_U32(request.buffer_in + 8);
        const u32 position = memory.Read_U32(request.buffer_in + 12);
        cmd = {0xE1000000u | ((mode & 3) << 16), position, length};
        return StartImmediateTransfer(request, false);
    }
    case DIIoctl::DVDLowRequestAudioStatus:
    {
        const u8 mode = memory.Read_U8(request.buffer_in + 7);
        cmd = {0xE2000000u | ((mode & 3) << 16), 0, cmd[2]};
        // Note that this command does not copy the value written to DIIMMBUF, which makes it rather
        // useless (to actually use it, DVDLowGetImmBuf would need to be used afterwards)
        return StartImmediateTransfer(request, false);
    }
    case DIIoctl::DVDLowStopMotor:
    {
        const u8 eject = memory.Read_U8(request.buffer_in + 7);
        const u8 kill = memory.Read_U8(request.buffer_in + 11);
        cmd = {0xE3000000u | ((eject & 1) << 17) | ((kill & 1) << 20), 0, cmd[2]};
        return StartImmediateTransfer(request);
    }
    case DIIoctl::DVDLowAudioBufferConfig:
    {
        const u8 enable = memory.Read_U8(request.buffer_in + 7);
        const u8 buffer_size = memory.Read_U8(request.buffer_in + 11);
        cmd = {0xE4000000u | ((enable & 1) << 16) | (buffer_size & 0xf), 0, cmd[2]};
        // On the other hand, this command *does* copy DIIMMBUF, but the actual code in the drive never
        // writes anything to it, so it just copies over a stale value (e.g. from DVDLowRequestError).
        return StartImmediateTransfer(request);
    }
    default:
        WARN_LOG_FMT(IOS_DI, "/dev/di: unknown ioctl {:#04x}; security error", request.request);
        return answer(DIResult::SecurityError);
    }
}

DIDevice::Started DIDevice::StartDMATransfer(u32 command_length, const IOCtlRequest& request, DIResult* result)
{
    if (request.buffer_out_size < command_length)
    {
        // Actual /dev/di will still send a command, but won't write the length or output address,
        // causing it to eventually time out after 15 seconds.  Just immediately time out here,
        // instead.
        WARN_LOG_FMT(IOS_DI, "/dev/di: buffer of {:#x} bytes for a {:#x}-byte answer; timed out", request.buffer_out_size,
                     command_length);
        *result = DIResult::ReadTimedOut;
        return Started::Answered;
    }

    if ((command_length & 0x1f) != 0 || (request.buffer_out & 0x1f) != 0)
    {
        // In most cases, the actual DI driver just hangs for unaligned data, but let's be a bit more
        // gentle.
        WARN_LOG_FMT(IOS_DI, "/dev/di: buffer {:08x} or length {:#x} not 32-byte aligned; bad argument",
                     request.buffer_out, command_length);
        *result = DIResult::BadArgument;
        return Started::Answered;
    }

    m_drive.dimar = request.buffer_out;
    m_last_length = command_length;
    m_drive.dilength = command_length;
    return Started::Drive;
}

DIDevice::Started DIDevice::StartImmediateTransfer(const IOCtlRequest& request, bool write_to_buf)
{
    if (write_to_buf && request.buffer_out_size < 4)
    {
        WARN_LOG_FMT(IOS_DI, "/dev/di: answer buffer of {} bytes (needs 4); going ahead", request.buffer_out_size);
    }

    m_copy_diimmbuf = write_to_buf;
    return Started::Drive;
}

// (DVDInterface::ExecuteCommand, the commands IOS sends)
std::optional<DIInterruptType> DIDevice::ExecuteDriveCommand(const IOCtlRequest& request)
{
    auto& memory = GetSystem().GetMemory();
    DIInterruptType interrupt_type = DIInterruptType::TCINT;
    const u32 command0 = m_drive.cmd[0];

    // DVDLowRequestError needs access to the error code set by the previous command
    if (static_cast<DICommand>(command0 >> 24) != DICommand::RequestError)
        m_drive.error = DriveError::None;

    auto refuse = [&](const char* what) {
        DI_LOG("/dev/di: the drive refuses {} (invalid command)", what);
        m_drive.error = DriveError::InvalidCommand;
        interrupt_type = DIInterruptType::DEINT;
    };

    switch (static_cast<DICommand>(command0 >> 24))
    {
    case DICommand::Inquiry:
        // (a Wii's drive)
        memory.Write_U32(0x00000002, m_drive.dimar);      // Revision level, device code
        memory.Write_U32(0x20060526, m_drive.dimar + 4);  // Release date
        memory.Write_U32(0x41000000, m_drive.dimar + 8);  // Version
        break;
    case DICommand::ReportKey:
        // Retail games send this command to see if they are running on real retail hw
        refuse("report key");
        break;
    case DICommand::Read:
        switch (command0 & 0xFF)
        {
        case 0x00:  // Read Sector (an unencrypted read inside the system area)
            DIBackend_QueueRawRead(request.address, static_cast<u64>(m_drive.cmd[1]) << 2,
                                   std::min(m_drive.cmd[2], m_drive.dilength), m_drive.dimar,
                                   static_cast<s32>(DIResult::Success));
            return std::nullopt;
        case 0x40:  // Read DiscID
            memory.CopyToEmu(m_drive.dimar, Disc_Header(), 0x20);
            break;
        default:
            DI_LOG("/dev/di: unknown read subcommand {:08x}", command0);
            break;
        }
        break;
    case DICommand::Seek:
        // Currently unimplemented
        break;
    case DICommand::ReadDVDMetadata:
        refuse("a DVD metadata read");
        break;
    case DICommand::ReadDVD:
        refuse("read DVD");
        break;
    case DICommand::ReadDVDConfig:
        refuse("read DVD config");
        break;
    case DICommand::StopLaser:
        refuse("stop laser");
        break;
    case DICommand::Offset:
        refuse("offset");
        break;
    case DICommand::ReadBCA:
        // NSMBW checks that the first 0x33 bytes of the BCA are 0, then it expects a 1.
        // Most (all?) other games have 0x34 0's at the start of the BCA, but don't actually
        // read it.  NSMBW doesn't care about the other 12 bytes (which contain manufacturing data?)
        memory.Memset(m_drive.dimar, 0, 0x40);
        memory.Write_U8(1, m_drive.dimar + 0x33);
        break;
    case DICommand::RequestDiscStatus:
        refuse("request disc status");
        break;
    case DICommand::RequestRetryNumber:
        refuse("request retry number");
        break;
    case DICommand::SetMaximumRotation:
        refuse("set maximum rotation");
        break;
    case DICommand::SerMeasControl:
        refuse("ser meas control");
        break;
    case DICommand::RequestError:
    {
        // (the drive is always ready: state 0)
        const u32 drive_state = 0;
        m_drive.diimmbuf = (drive_state << 24) | static_cast<u32>(m_drive.error);
        m_drive.error = DriveError::None;
        break;
    }
    case DICommand::AudioStream:
    case DICommand::RequestAudioStatus:
    case DICommand::StopMotor:
    case DICommand::AudioBufferConfig:
        // (no streamed audio on Wii discs: accepted and nothing happens)
        break;
    default:
        refuse("an unknown command");
        break;
    }
    return interrupt_type;
}

std::optional<IPCReply> DIDevice::IOCtlV(const IOCtlVRequest& request)
{
    InitializeIfFirstTime();

    auto reply = [&](DIResult r) {
        DIBackend_QueueReply(request.address, static_cast<s32>(r), IPC_OVERHEAD_TICKS);
        return std::nullopt;
    };

    if (request.in_vectors.empty() || request.in_vectors[0].size != 0x20)
    {
        WARN_LOG_FMT(IOS_DI, "/dev/di: ioctlv input of the wrong size (it must be 0x20)");
        return reply(DIResult::BadArgument);
    }

    auto& system = GetSystem();
    auto& memory = system.GetMemory();

    const u8 command = memory.Read_U8(request.in_vectors[0].address);
    if (request.request != command)
    {
        DI_LOG("/dev/di: ioctlv {:#04x} with command {:#04x} in its buffer; going by the ioctlv", request.request,
               command);
    }

    DIResult return_value = DIResult::BadArgument;
    switch (static_cast<DIIoctl>(request.request))
    {
    case DIIoctl::DVDLowOpenPartition:
    {
        if (request.in_vectors.size() != 3 || request.io_vectors.size() != 2)
        {
            WARN_LOG_FMT(IOS_DI, "/dev/di: open partition with {} in and {} io vectors (needs 3 and 2)",
                         request.in_vectors.size(), request.io_vectors.size());
            break;
        }

        const u64 partition_offset = static_cast<u64>(memory.Read_U32(request.in_vectors[0].address + 4)) << 2;
        ChangePartition(partition_offset);
        DI_LOG("/dev/di: partition at {:#x} opened", partition_offset);

        // Read TMD to the buffer (RecompArch: the installed disc's tmd.bin, as much as fits)
        const std::string& dataDir = Disc_DataDir();
        std::ifstream f(std::filesystem::path(std::u8string(dataDir.begin(), dataDir.end())) / "tmd.bin",
                        std::ios::binary);
        std::vector<u8> raw_tmd((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        memory.CopyToEmu(request.io_vectors[0].address, raw_tmd.data(),
                         std::min<size_t>(raw_tmd.size(), request.io_vectors[0].size));

        // (the ES verification's result: no error)
        memory.Write_U32(IPC_SUCCESS, request.io_vectors[1].address);

        return_value = DIResult::Success;
        break;
    }
    case DIIoctl::DVDLowGetNoDiscOpenPartitionParams:
    case DIIoctl::DVDLowNoDiscOpenPartition:
    case DIIoctl::DVDLowGetNoDiscBufferSizes:
    case DIIoctl::DVDLowOpenPartitionWithTmdAndTicket:
    case DIIoctl::DVDLowOpenPartitionWithTmdAndTicketView:
        WARN_LOG_FMT(IOS_DI, "/dev/di: partition command {:#04x} is not supported", request.request);
        break;
    default:
        WARN_LOG_FMT(IOS_DI, "/dev/di: unknown ioctlv {:#04x}", request.request);
    }
    return reply(return_value);
}

void DIDevice::ChangePartition(std::optional<u64> partition)
{
    m_current_partition = partition;
}

void DIDevice::InitializeIfFirstTime()
{
    // Match the behavior of Nintendo's initDvdDriverStage2, which is called the first time
    // an open/ioctl/ioctlv occurs.  This behavior is observable by directly reading the DI registers,
    // so it shouldn't be handled in the constructor.
    if (!m_has_initialized)
    {
        ResetDIRegisters();
        m_has_initialized = true;
    }
}

void DIDevice::ResetDIRegisters()
{
    // Clear transfer complete and error interrupts (normally r/z, but here we just directly write
    // zero)
    ClearInterrupt(DIInterruptType::TCINT);
    ClearInterrupt(DIInterruptType::DEINT);
    // Enable transfer complete and error interrupts, and disable cover interrupt
    SetInterruptEnabled(DIInterruptType::TCINT, true);
    SetInterruptEnabled(DIInterruptType::DEINT, true);
    SetInterruptEnabled(DIInterruptType::CVRINT, false);
    // Close the current partition, if there is one
    ChangePartition(std::nullopt);
}

// (DVDInterface.cpp)
void DIDevice::SetInterruptEnabled(DIInterruptType interrupt, bool enabled)
{
    auto set = [&](u32& reg, int bit) { reg = enabled ? (reg | (1u << bit)) : (reg & ~(1u << bit)); };
    switch (interrupt)
    {
    case DIInterruptType::DEINT: set(m_drive.disr, 1); break;
    case DIInterruptType::TCINT: set(m_drive.disr, 3); break;
    case DIInterruptType::BRKINT: set(m_drive.disr, 5); break;
    case DIInterruptType::CVRINT: set(m_drive.dicvr, 1); break;
    }
}

void DIDevice::ClearInterrupt(DIInterruptType interrupt)
{
    switch (interrupt)
    {
    case DIInterruptType::DEINT: m_drive.disr &= ~(1u << 2); break;
    case DIInterruptType::TCINT: m_drive.disr &= ~(1u << 4); break;
    case DIInterruptType::BRKINT: m_drive.disr &= ~(1u << 6); break;
    case DIInterruptType::CVRINT: m_drive.dicvr &= ~(1u << 2); break;
    }
}

namespace
{
std::shared_ptr<DIDevice> s_di;
}  // namespace

// (RecompArch) an IOS reload starts /dev/di afresh, as Dolphin's new kernel makes a new device
void ResetDIDevice()
{
    s_di.reset();
}

// (Boot_BS2Emu.cpp CBoot::EmulatedBS2_Wii, after BootIOS) the game starts with the disc's data
// partition open, as the system menu leaves it on a console: DI's first-use reset is done now, so
// the game's first open doesn't close the partition again
void BootDIWithPartition(u64 partition_offset)
{
    if (!s_di)
        s_di = std::make_shared<DIDevice>(EmulationKernel::Get(), "/dev/di");
    s_di->InitializeIfFirstTime();
    s_di->ChangePartition(partition_offset);
    DI_LOG("/dev/di: the game starts with the partition at {:#x} open", partition_offset);
}
}  // namespace IOS::HLE

std::shared_ptr<IOSDevice> MakeDIDevice()
{
    using namespace IOS::HLE;
    if (!s_di)
        s_di = std::make_shared<DIDevice>(EmulationKernel::Get(), "/dev/di");
    return std::make_shared<HleDeviceFile>(s_di, "/dev/di");
}
