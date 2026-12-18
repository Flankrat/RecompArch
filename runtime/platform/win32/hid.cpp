// SPDX-License-Identifier: GPL-2.0-or-later
// Raw HID on Windows: SetupAPI finds the devices, overlapped ReadFile/WriteFile talk to
// them (as Dolphin's real Wii Remote code does). See platform/hid.h.
#include "../hid.h"
#include "../../log.h"

#include <windows.h>
#include <setupapi.h>
#include <hidsdi.h>

#include <algorithm>
#include <cstring>
#include <set>
#include <string>
#include <vector>

struct HidDevice
{
    HANDLE h = INVALID_HANDLE_VALUE;
    OVERLAPPED readOv{}, writeOv{};
    bool readPending = false;
    uint8_t readBuf[64] = {};
    size_t outLen = 0;   // output report size the driver expects (report ID included)
    size_t inLen = 0;
};

static HANDLE OpenPath(const std::string& path)
{
    return CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                       OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
}

std::vector<HidDeviceInfo> Hid_Enumerate(uint16_t vendor, uint16_t product)
{
    std::vector<HidDeviceInfo> out;
    GUID guid;
    HidD_GetHidGuid(&guid);
    HDEVINFO set = SetupDiGetClassDevsA(&guid, nullptr, nullptr, DIGCF_DEVICEINTERFACE | DIGCF_PRESENT);
    if (set == INVALID_HANDLE_VALUE) return out;
    SP_DEVICE_INTERFACE_DATA ifd{ sizeof(ifd) };
    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(set, nullptr, &guid, i, &ifd); i++)
    {
        DWORD need = 0;
        SetupDiGetDeviceInterfaceDetailA(set, &ifd, nullptr, 0, &need, nullptr);
        if (!need) continue;
        std::vector<uint8_t> buf(need);
        auto* detail = (SP_DEVICE_INTERFACE_DETAIL_DATA_A*)buf.data();
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A);
        if (!SetupDiGetDeviceInterfaceDetailA(set, &ifd, detail, need, nullptr, nullptr)) continue;
        // attributes can be read without access rights to the device
        HANDLE h = CreateFileA(detail->DevicePath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        HIDD_ATTRIBUTES attr{ sizeof(attr) };
        if (HidD_GetAttributes(h, &attr) && attr.VendorID == vendor && (product == 0 || attr.ProductID == product))
        {
            HidDeviceInfo info;
            info.path = detail->DevicePath;
            info.vendor = attr.VendorID;
            info.product = attr.ProductID;
            wchar_t name[128] = {};
            if (HidD_GetProductString(h, name, sizeof(name)))
                for (const wchar_t* c = name; *c; c++) info.name += (char)(*c < 128 ? *c : '?');
            out.push_back(info);
        }
        CloseHandle(h);
    }
    SetupDiDestroyDeviceInfoList(set);
    return out;
}

HidDevice* Hid_Open(const std::string& path)
{
    HANDLE h = OpenPath(path);
    if (h == INVALID_HANDLE_VALUE)
    {
        // (why, once per device: another program holding it, e.g. one that opened it for itself)
        DWORD e = GetLastError();
        static std::set<std::string> logged;
        if (logged.insert(path).second) LOG_WARN("HID: can't open {} (error {})", path, e);
        return nullptr;
    }
    auto* d = new HidDevice;
    d->h = h;
    d->readOv.hEvent = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    d->writeOv.hEvent = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    // report sizes from the device's capabilities (Wii Remotes: 22 bytes each way)
    PHIDP_PREPARSED_DATA pp = nullptr;
    HIDP_CAPS caps{};
    if (HidD_GetPreparsedData(h, &pp))
    {
        if (HidP_GetCaps(pp, &caps) == HIDP_STATUS_SUCCESS)
        {
            d->outLen = caps.OutputReportByteLength;
            d->inLen = caps.InputReportByteLength;
        }
        HidD_FreePreparsedData(pp);
    }
    if (!d->outLen) d->outLen = 22;
    if (!d->inLen) d->inLen = 22;
    return d;
}

void Hid_Close(HidDevice* d)
{
    if (!d) return;
    CancelIo(d->h);
    CloseHandle(d->readOv.hEvent);
    CloseHandle(d->writeOv.hEvent);
    CloseHandle(d->h);
    delete d;
}

bool Hid_Write(HidDevice* d, const uint8_t* data, size_t len)
{
    if (!d) return false;
    // the driver wants whole reports: pad to the output report size
    std::vector<uint8_t> buf((std::max)(len, d->outLen), 0);
    memcpy(buf.data(), data, len);
    ResetEvent(d->writeOv.hEvent);
    DWORD written = 0;
    BOOL ok = WriteFile(d->h, buf.data(), (DWORD)buf.size(), nullptr, &d->writeOv);
    if (!ok && GetLastError() == ERROR_IO_PENDING)
    {
        if (WaitForSingleObject(d->writeOv.hEvent, 200) != WAIT_OBJECT_0)
        {
            CancelIo(d->h);
            ok = FALSE;
        }
        else
            ok = GetOverlappedResult(d->h, &d->writeOv, &written, FALSE);
    }
    if (ok) return true;
    // some Bluetooth stacks only take reports through the control channel
    return HidD_SetOutputReport(d->h, buf.data(), (ULONG)buf.size()) != FALSE;
}

int Hid_Read(HidDevice* d, uint8_t* data, size_t size, int timeoutMs)
{
    if (!d) return -1;
    if (!d->readPending)
    {
        ResetEvent(d->readOv.hEvent);
        DWORD n = 0;
        if (ReadFile(d->h, d->readBuf, (DWORD)(std::min)(sizeof(d->readBuf), d->inLen), &n, &d->readOv))
        {
            size_t c = (std::min<size_t>)(n, size);
            memcpy(data, d->readBuf, c);
            return (int)c;
        }
        if (GetLastError() != ERROR_IO_PENDING) return -1;
        d->readPending = true;
    }
    // a read that times out stays pending and is picked up by the next call
    if (WaitForSingleObject(d->readOv.hEvent, (DWORD)timeoutMs) != WAIT_OBJECT_0) return 0;
    d->readPending = false;
    DWORD n = 0;
    if (!GetOverlappedResult(d->h, &d->readOv, &n, FALSE)) return -1;
    size_t c = (std::min<size_t>)(n, size);
    memcpy(data, d->readBuf, c);
    return (int)c;
}
