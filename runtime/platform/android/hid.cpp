// SPDX-License-Identifier: GPL-3.0-or-later
// Raw HID on Android (platform/hid.h): USB devices through the app's USB host access
// (UsbHid.kt, called through NativeLibrary.usb*), as Dolphin's Android app reaches them
// (WiimoteAdapter.java): a DolphinBar's Wii Remotes (each of its four interfaces is one remote)
// and the GameCube Controller Adapter for Wii U. Android lets an app use a USB device once the
// player allows it in the system's dialog, which the app asks for when it first sees one.
// Reports are the interrupt pipe's bytes, report ID first, in both directions; a device with no
// output pipe gets its reports as HID SET_REPORT control requests. Bluetooth Wii Remotes can't
// be reached this way (Android keeps their HID connection to itself): a DolphinBar is the way.
#include "android.h"
#include "../bluetooth.h"
#include "../hid.h"

#include <jni.h>

#include <mutex>

struct HidDevice
{
    int handle = -1;   // the app's open interface (UsbHid.kt)
};

namespace
{
// NativeLibrary's static usb* methods, found once
struct Methods
{
    jmethodID list = nullptr, open = nullptr, close = nullptr, read = nullptr, write = nullptr;
};

const Methods* M(JNIEnv* env)
{
    static Methods m;
    static std::once_flag once;
    jclass cls = Android_NativeClass();
    if (!env || !cls) return nullptr;
    std::call_once(once, [&] {
        m.list = env->GetStaticMethodID(cls, "usbList", "(II)[Ljava/lang/String;");
        m.open = env->GetStaticMethodID(cls, "usbOpen", "(Ljava/lang/String;)I");
        m.close = env->GetStaticMethodID(cls, "usbClose", "(I)V");
        m.read = env->GetStaticMethodID(cls, "usbRead", "(I[BI)I");
        m.write = env->GetStaticMethodID(cls, "usbWrite", "(I[BI)Z");
        if (env->ExceptionCheck()) env->ExceptionClear();
    });
    return m.list && m.open && m.close && m.read && m.write ? &m : nullptr;
}

bool Failed(JNIEnv* env)
{
    if (!env->ExceptionCheck()) return false;
    env->ExceptionClear();
    return true;
}

std::string Str(JNIEnv* env, jstring s)
{
    if (!s) return {};
    const char* c = env->GetStringUTFChars(s, nullptr);
    std::string out = c ? c : "";
    if (c) env->ReleaseStringUTFChars(s, c);
    return out;
}
}   // namespace

// "usb:<device>#<interface>\t<vendor>\t<product>\t<name>" for each HID interface the app may use
std::vector<HidDeviceInfo> Hid_Enumerate(uint16_t vendor, uint16_t product)
{
    std::vector<HidDeviceInfo> out;
    JNIEnv* env = Android_Env();
    const Methods* m = M(env);
    if (!m) return out;
    auto rows = (jobjectArray)env->CallStaticObjectMethod(Android_NativeClass(), m->list, (jint)vendor, (jint)product);
    if (Failed(env) || !rows) return out;
    for (jsize i = 0; i < env->GetArrayLength(rows); i++)
    {
        auto s = (jstring)env->GetObjectArrayElement(rows, i);
        std::string row = Str(env, s);
        env->DeleteLocalRef(s);
        HidDeviceInfo d;
        size_t a = row.find('\t'), b = row.find('\t', a + 1), c = row.find('\t', b + 1);
        if (a == std::string::npos || b == std::string::npos || c == std::string::npos) continue;
        d.path = row.substr(0, a);
        d.vendor = (uint16_t)std::stoi(row.substr(a + 1, b - a - 1));
        d.product = (uint16_t)std::stoi(row.substr(b + 1, c - b - 1));
        d.name = row.substr(c + 1);
        out.push_back(d);
    }
    env->DeleteLocalRef(rows);
    return out;
}

HidDevice* Hid_Open(const std::string& path)
{
    JNIEnv* env = Android_Env();
    const Methods* m = M(env);
    if (!m) return nullptr;
    jstring p = Android_NewString(env, path.c_str());
    jint h = env->CallStaticIntMethod(Android_NativeClass(), m->open, p);
    env->DeleteLocalRef(p);
    if (Failed(env) || h < 0) return nullptr;
    auto* d = new HidDevice;
    d->handle = h;
    return d;
}

void Hid_Close(HidDevice* dev)
{
    if (!dev) return;
    JNIEnv* env = Android_Env();
    if (const Methods* m = M(env))
    {
        env->CallStaticVoidMethod(Android_NativeClass(), m->close, (jint)dev->handle);
        Failed(env);
    }
    delete dev;
}

bool Hid_Write(HidDevice* dev, const uint8_t* data, size_t len)
{
    JNIEnv* env = Android_Env();
    const Methods* m = M(env);
    if (!dev || !m) return false;
    jbyteArray a = env->NewByteArray((jsize)len);
    env->SetByteArrayRegion(a, 0, (jsize)len, (const jbyte*)data);
    jboolean ok = env->CallStaticBooleanMethod(Android_NativeClass(), m->write, (jint)dev->handle, a, (jint)len);
    env->DeleteLocalRef(a);
    return !Failed(env) && ok;
}

int Hid_Read(HidDevice* dev, uint8_t* data, size_t size, int timeoutMs)
{
    JNIEnv* env = Android_Env();
    const Methods* m = M(env);
    if (!dev || !m) return -1;
    jbyteArray a = env->NewByteArray((jsize)size);
    jint n = env->CallStaticIntMethod(Android_NativeClass(), m->read, (jint)dev->handle, a, (jint)timeoutMs);
    if (Failed(env)) n = -1;
    if (n > 0) env->GetByteArrayRegion(a, 0, std::min<jint>(n, (jint)size), (jbyte*)data);
    env->DeleteLocalRef(a);
    return n;
}

// ---- Bluetooth: Android keeps a Wii Remote's Bluetooth HID connection to itself, so a
// DolphinBar (USB) is how real remotes reach the app, as in Dolphin's Android app
bool Bt_CanPairForGood() { return false; }
BtScanResult Bt_ScanWiimotes(bool)
{
    BtScanResult r;
    r.error = "On Android, real Wii Remotes connect through a Mayflash DolphinBar (USB, mode 4)";
    return r;
}
