// SPDX-License-Identifier: GPL-3.0-or-later
// nds_platform.cpp: see nds_platform.h. Written for RecompArch to the declarations of melonDS's Platform.h.
#include "nds_platform.h"
#include "Platform.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <thread>

static std::atomic<NdsLogFn> s_log{ nullptr };
void NdsPlatform_SetLog(NdsLogFn log) { s_log = log; }

namespace melonDS::Platform
{
static NdsPlatformEvents* Owner(void* userdata) { return static_cast<NdsPlatformEvents*>(userdata); }

void Log(LogLevel level, const char* fmt, ...)
{
    const NdsLogFn log = s_log;
    if (!log || level < LogLevel::Info) return;   // (Debug: one line per odd register read, far too many)
    char text[512];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(text, sizeof(text), fmt, args);
    va_end(args);
    size_t n = std::char_traits<char>::length(text);
    while (n && (text[n - 1] == '\n' || text[n - 1] == '\r')) text[--n] = 0;
    log((int)level, text);
}

void SignalStop(StopReason reason, void* userdata)
{
    const char* why = reason == StopReason::PowerOff ? "the game switched the console off"
                    : reason == StopReason::GBAModeNotSupported ? "the game asked for the Game Boy Advance mode"
                    : reason == StopReason::BadExceptionRegion ? "the game crashed"
                    : reason == StopReason::External ? "" : "the console stopped";
    if (*why && userdata) Owner(userdata)->SwitchedOff(why);
}

// ---- threads
struct Thread { std::thread thread; };
struct Semaphore
{
    std::mutex lock;
    std::condition_variable wake;
    int count = 0;
};
struct Mutex { std::mutex lock; };

Thread* Thread_Create(std::function<void()> func) { return new Thread{ std::thread(std::move(func)) }; }
void Thread_Wait(Thread* thread)
{
    if (thread->thread.joinable()) thread->thread.join();
}
void Thread_Free(Thread* thread)
{
    if (thread && thread->thread.joinable()) thread->thread.detach();
    delete thread;
}
Semaphore* Semaphore_Create() { return new Semaphore; }
void Semaphore_Free(Semaphore* s) { delete s; }
void Semaphore_Reset(Semaphore* s)
{
    std::lock_guard g(s->lock);
    s->count = 0;
}
void Semaphore_Wait(Semaphore* s)
{
    std::unique_lock g(s->lock);
    s->wake.wait(g, [s] { return s->count > 0; });
    s->count--;
}
bool Semaphore_TryWait(Semaphore* s, int timeoutMs)
{
    std::unique_lock g(s->lock);
    if (!s->wake.wait_for(g, std::chrono::milliseconds(timeoutMs), [s] { return s->count > 0; })) return false;
    s->count--;
    return true;
}
void Semaphore_Post(Semaphore* s, int count)
{
    std::lock_guard g(s->lock);   // (held while waking: the waiter may delete it right after)
    s->count += count;
    s->wake.notify_all();
}
Mutex* Mutex_Create() { return new Mutex; }
void Mutex_Free(Mutex* m) { delete m; }
void Mutex_Lock(Mutex* m) { m->lock.lock(); }
void Mutex_Unlock(Mutex* m) { m->lock.unlock(); }
bool Mutex_TryLock(Mutex* m) { return m->lock.try_lock(); }

void Sleep(u64 usecs) { std::this_thread::sleep_for(std::chrono::microseconds(usecs)); }
u64 GetUSCount()
{
    return (u64)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
u64 GetMSCount() { return GetUSCount() / 1000; }

// ---- what the console keeps
void WriteNDSSave(const u8*, u32, u32, u32, void* userdata)
{
    if (userdata) Owner(userdata)->SaveChanged();
}
void WriteGBASave(const u8*, u32, u32, u32, void*) {}
void WriteFirmware(const Firmware&, u32, u32, void*) {}   // (the console's own settings: made anew at each start)
void WriteDateTime(int, int, int, int, int, int, void*) {}

// ---- files: none
struct FileHandle {};
std::string GetLocalFilePath(const std::string& name) { return name; }
FileHandle* OpenFile(const std::string&, FileMode) { return nullptr; }
FileHandle* OpenLocalFile(const std::string&, FileMode) { return nullptr; }
bool FileExists(const std::string&) { return false; }
bool LocalFileExists(const std::string&) { return false; }
bool CheckFileWritable(const std::string&) { return false; }
bool CheckLocalFileWritable(const std::string&) { return false; }
bool CloseFile(FileHandle*) { return false; }
bool IsEndOfFile(FileHandle*) { return true; }
bool FileReadLine(char*, int, FileHandle*) { return false; }
u64 FilePosition(FileHandle*) { return 0; }
bool FileSeek(FileHandle*, s64, FileSeekOrigin) { return false; }
void FileRewind(FileHandle*) {}
u64 FileRead(void*, u64, u64, FileHandle*) { return 0; }
bool FileFlush(FileHandle*) { return false; }
u64 FileWrite(const void*, u64, u64, FileHandle*) { return 0; }
u64 FileWriteFormatted(FileHandle*, const char*, ...) { return 0; }
u64 FileLength(FileHandle*) { return 0; }

// ---- wireless, network, camera, microphone, add-ons: none yet
void MP_Begin(void*) {}
void MP_End(void*) {}
int MP_SendPacket(u8*, int, u64, void*) { return 0; }
int MP_RecvPacket(u8*, u64*, void*) { return 0; }
int MP_SendCmd(u8*, int, u64, void*) { return 0; }
int MP_SendReply(u8*, int, u64, u16, void*) { return 0; }
int MP_SendAck(u8*, int, u64, void*) { return 0; }
int MP_RecvHostPacket(u8*, u64*, void*) { return 0; }
u16 MP_RecvReplies(u8*, u64, u16, void*) { return 0; }
int Net_SendPacket(u8*, int, void*) { return 0; }
int Net_RecvPacket(u8*, void*) { return 0; }
void Camera_Start(int, void*) {}
void Camera_Stop(int, void*) {}
void Camera_CaptureFrame(int, u32*, int, int, bool, void*) {}
void Mic_Start(void*) {}
void Mic_Stop(void*) {}
int Mic_ReadInput(s16*, int, void*) { return 0; }
AACDecoder* AAC_Init() { return nullptr; }
void AAC_DeInit(AACDecoder*) {}
bool AAC_Configure(AACDecoder*, int, int) { return false; }
bool AAC_DecodeFrame(AACDecoder*, const void*, int, void*, int) { return false; }
bool Addon_KeyDown(KeyType, void*) { return false; }
void Addon_RumbleStart(u32, void*) {}
void Addon_RumbleStop(void*) {}
float Addon_MotionQuery(MotionQueryType, void*) { return 0.0f; }
DynamicLibrary* DynamicLibrary_Load(const char*) { return nullptr; }
void DynamicLibrary_Unload(DynamicLibrary*) {}
void* DynamicLibrary_LoadFunction(DynamicLibrary*, const char*) { return nullptr; }
}   // namespace melonDS::Platform
