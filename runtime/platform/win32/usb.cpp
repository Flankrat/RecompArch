// SPDX-License-Identifier: GPL-3.0-or-later
// WinUSB devices on Windows (platform/usb.h): SetupAPI finds the device and its driver, the
// device's registry key gives the interface GUID its driver package registered (Zadig writes
// DeviceInterfaceGUIDs; without one, the generic USB device interface, as libusb), and
// Windows' WinUSB API reads and writes its interrupt endpoints.
#include "../usb.h"

#include <windows.h>
#include <objbase.h>   // (IIDFromString)
#include <setupapi.h>
#include <winusb.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

struct UsbDevice
{
    HANDLE file = INVALID_HANDLE_VALUE;
    WINUSB_INTERFACE_HANDLE usb = nullptr;
    UCHAR in = 0, out = 0;     // the interrupt endpoints' addresses (0x81, 0x02 on the adapter)
    ULONG readTimeout = 0;     // the IN pipe's timeout policy as last set (Usb_Open sets one)
};

namespace
{
std::string Upper(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)toupper(c); });
    return s;
}

// A device's registry property as text (REG_SZ, or REG_MULTI_SZ with the strings joined by \n)
std::string Property(HDEVINFO set, SP_DEVINFO_DATA& dev, DWORD prop)
{
    char buf[2048] = {};
    DWORD type = 0;
    if (!SetupDiGetDeviceRegistryPropertyA(set, &dev, prop, &type, (BYTE*)buf, sizeof(buf) - 2, nullptr)) return {};
    std::string s;
    for (const char* p = buf; *p; p += strlen(p) + 1)
    {
        if (!s.empty()) s += '\n';
        s += p;
        if (type != REG_MULTI_SZ) break;
    }
    return s;
}

// The interface GUID a WinUSB device's driver package registered ("{...}"), from the device's
// own registry key: DeviceInterfaceGUIDs (REG_MULTI_SZ, what Zadig/libwdi writes) or
// DeviceInterfaceGUID (REG_SZ, some other packages)
bool InterfaceGuid(HDEVINFO set, SP_DEVINFO_DATA& dev, GUID& guid)
{
    HKEY key = SetupDiOpenDevRegKey(set, &dev, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
    if (key == INVALID_HANDLE_VALUE) return false;
    wchar_t buf[512] = {};
    DWORD size = sizeof(buf) - sizeof(wchar_t), type = 0;
    bool ok = RegQueryValueExW(key, L"DeviceInterfaceGUIDs", nullptr, &type, (BYTE*)buf, &size) == ERROR_SUCCESS;
    if (!ok)
    {
        size = sizeof(buf) - sizeof(wchar_t);
        ok = RegQueryValueExW(key, L"DeviceInterfaceGUID", nullptr, &type, (BYTE*)buf, &size) == ERROR_SUCCESS;
    }
    RegCloseKey(key);
    // (the first GUID of a list: the strings are separated by zeros)
    return ok && IIDFromString(buf, &guid) == S_OK;
}

// GUID_DEVINTERFACE_USB_DEVICE (usbiodef.h), the interface every USB device has
constexpr GUID kUsbDeviceInterface = { 0xA5DCBF10, 0x6530, 0x11D2, { 0x90, 0x1F, 0x00, 0xC0, 0x4F, 0xB9, 0x51, 0xED } };

// The path of the device's interface with that GUID (the one CreateFile opens)
std::string InterfacePath(const GUID& guid, DWORD devInst)
{
    HDEVINFO set = SetupDiGetClassDevsA(&guid, nullptr, nullptr, DIGCF_DEVICEINTERFACE | DIGCF_PRESENT);
    if (set == INVALID_HANDLE_VALUE) return {};
    std::string path;
    SP_DEVICE_INTERFACE_DATA ifd{ sizeof(ifd) };
    for (DWORD i = 0; path.empty() && SetupDiEnumDeviceInterfaces(set, nullptr, &guid, i, &ifd); i++)
    {
        DWORD need = 0;
        SetupDiGetDeviceInterfaceDetailA(set, &ifd, nullptr, 0, &need, nullptr);
        if (!need) continue;
        std::vector<uint8_t> buf(need);
        auto* detail = (SP_DEVICE_INTERFACE_DETAIL_DATA_A*)buf.data();
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A);
        SP_DEVINFO_DATA dev{ sizeof(dev) };
        if (SetupDiGetDeviceInterfaceDetailA(set, &ifd, detail, need, nullptr, &dev) && dev.DevInst == devInst)
            path = detail->DevicePath;
    }
    SetupDiDestroyDeviceInfoList(set);
    return path;
}
}   // namespace

std::vector<UsbDeviceInfo> Usb_Enumerate(uint16_t vendor, uint16_t product)
{
    std::vector<UsbDeviceInfo> out;
    char want[32];
    snprintf(want, sizeof(want), "VID_%04X&PID_%04X", vendor, product);
    // every present USB device, whatever its class (a WinUSB device is in its driver package's)
    HDEVINFO set = SetupDiGetClassDevsA(nullptr, "USB", nullptr, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (set == INVALID_HANDLE_VALUE) return out;
    SP_DEVINFO_DATA dev{ sizeof(dev) };
    for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &dev); i++)
    {
        if (Upper(Property(set, dev, SPDRP_HARDWAREID)).find(want) == std::string::npos) continue;
        UsbDeviceInfo info;
        info.service = Property(set, dev, SPDRP_SERVICE);
        if (Upper(info.service) == "WINUSB")
        {
            // the interface its driver package registered, else the generic USB device
            // interface the USB hub driver registers for every device. That second one is the
            // one libusb opens for a WinUSB device (and so Dolphin, which reads the adapter
            // through libusb): an adapter Zadig set up without DeviceInterfaceGUIDs worked in
            // Dolphin while RecompArch said "isn't set up completely"
            GUID guid;
            if (InterfaceGuid(set, dev, guid)) info.path = InterfacePath(guid, dev.DevInst);
            if (info.path.empty()) info.path = InterfacePath(kUsbDeviceInterface, dev.DevInst);
        }
        out.push_back(info);
    }
    SetupDiDestroyDeviceInfoList(set);
    return out;
}

bool Usb_HasUsbDk()
{
    // (the library its installer puts into the system's folder, which libusb loads from there)
    wchar_t path[MAX_PATH];
    const UINT n = GetSystemDirectoryW(path, MAX_PATH);
    return n && n < MAX_PATH && GetFileAttributesW((std::wstring(path) + L"\\UsbDkHelper.dll").c_str()) != INVALID_FILE_ATTRIBUTES;
}

UsbDevice* Usb_Open(const std::string& path)
{
    if (path.empty()) return nullptr;
    // (WinUSB wants an overlapped handle; its calls below still work synchronously)
    HANDLE file = CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr);
    if (file == INVALID_HANDLE_VALUE) return nullptr;
    WINUSB_INTERFACE_HANDLE usb = nullptr;
    if (!WinUsb_Initialize(file, &usb))   // (fails while another program, Dolphin, has it)
    {
        CloseHandle(file);
        return nullptr;
    }
    auto* d = new UsbDevice;
    d->file = file;
    d->usb = usb;
    // its interrupt endpoints, from the first interface's descriptor
    USB_INTERFACE_DESCRIPTOR desc{};
    if (WinUsb_QueryInterfaceSettings(usb, 0, &desc))
        for (UCHAR e = 0; e < desc.bNumEndpoints; e++)
        {
            WINUSB_PIPE_INFORMATION pipe{};
            if (!WinUsb_QueryPipe(usb, 0, e, &pipe) || pipe.PipeType != UsbdPipeTypeInterrupt) continue;
            if (USB_ENDPOINT_DIRECTION_IN(pipe.PipeId)) { if (!d->in) d->in = pipe.PipeId; }
            else if (!d->out) d->out = pipe.PipeId;
        }
    if (!d->in || !d->out)
    {
        Usb_Close(d);
        return nullptr;
    }
    // a stalled IN pipe clears itself; reads and writes time out (WinUSB's default, 0, waits
    // for ever: a silent adapter would then block its thread for good, so a device whose
    // timeouts can't be set isn't used)
    UCHAR on = TRUE;
    WinUsb_SetPipePolicy(usb, d->in, AUTO_CLEAR_STALL, sizeof(on), &on);
    ULONG writeTimeout = 1000;
    d->readTimeout = 100;
    if (!WinUsb_SetPipePolicy(usb, d->out, PIPE_TRANSFER_TIMEOUT, sizeof(writeTimeout), &writeTimeout) ||
        !WinUsb_SetPipePolicy(usb, d->in, PIPE_TRANSFER_TIMEOUT, sizeof(d->readTimeout), &d->readTimeout))
    {
        Usb_Close(d);
        return nullptr;
    }
    return d;
}

void Usb_Close(UsbDevice* dev)
{
    if (!dev) return;
    if (dev->usb) WinUsb_Free(dev->usb);
    if (dev->file != INVALID_HANDLE_VALUE) CloseHandle(dev->file);
    delete dev;
}

bool Usb_Write(UsbDevice* dev, const uint8_t* data, size_t len)
{
    ULONG sent = 0;
    return WinUsb_WritePipe(dev->usb, dev->out, (PUCHAR)data, (ULONG)len, &sent, nullptr) && sent == len;
}

int Usb_Read(UsbDevice* dev, uint8_t* data, size_t size, int timeoutMs)
{
    ULONG t = (ULONG)(std::max)(1, timeoutMs);   // (parentheses: windows.h may define a max macro)
    if (t != dev->readTimeout && WinUsb_SetPipePolicy(dev->usb, dev->in, PIPE_TRANSFER_TIMEOUT, sizeof(t), &t))
        dev->readTimeout = t;
    ULONG got = 0;
    if (WinUsb_ReadPipe(dev->usb, dev->in, data, (ULONG)size, &got, nullptr)) return (int)got;
    return GetLastError() == ERROR_SEM_TIMEOUT ? 0 : -1;   // (anything else: unplugged)
}
