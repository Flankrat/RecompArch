// SPDX-License-Identifier: GPL-2.0-or-later
// HTTPS for the Android core (platform/http.h): the app does the requests
// (NativeLibrary.httpRequest, Java's HttpsURLConnection: Android's own TLS and certificates),
// as the core has no libcurl there. Used to send the reports a player chooses to send
// (report_send.cpp); blocking, on the caller's thread.
#include "android.h"
#include "../http.h"
#include "app_info.h"
#include "../../version.h"

#include <jni.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <vector>
#include <format>
#include <strings.h>

namespace
{
// One request through the app: [status (0: none), the body (GET), why it failed ("" when it
// didn't)]. Range "first-last" or "". body: a POST's, else none.
bool Request(const std::string& method, const std::string& url, const std::vector<std::string>& headers, const void* body,
             size_t size, uint64_t maxBytes, const std::string& range, long& status, std::string& answer, std::string& error)
{
    status = 0;
    JNIEnv* env = Android_Env();
    jclass cls = Android_NativeClass();
    static jmethodID m = nullptr;
    if (env && cls && !m)
        m = env->GetStaticMethodID(cls, "httpRequest",
                                   "(Ljava/lang/String;Ljava/lang/String;[Ljava/lang/String;[BJLjava/lang/String;)[Ljava/lang/Object;");
    if (!env || !cls || !m)
    {
        if (env && env->ExceptionCheck()) env->ExceptionClear();
        error = "cannot use the network (the app isn't there)";
        return false;
    }
    // Everything this makes on the Java side (the arguments, the answer array and what is in it,
    // the classes it looks up) in a local frame of its own, freed when it returns. Requests
    // come from the program's own threads (reports, RetroAchievements), which stay attached
    // to the VM: their local references are only freed by hand, and the ones this left (the
    // answer, its elements, Integer and String) filled the VM's table over a long session,
    // which aborts the app (Dec 5 bug scan).
    if (env->PushLocalFrame(32) != 0)
    {
        env->ExceptionClear();
        error = "cannot use the network (out of memory)";
        return false;
    }
    std::vector<std::string> all = headers;
    // the program's User-Agent, unless the caller gives one (RetroAchievements' own format)
    bool agent = std::any_of(headers.begin(), headers.end(), [](const std::string& h) { return strncasecmp(h.c_str(), "User-Agent:", 11) == 0; });
    if (!agent) all.push_back(std::string("User-Agent: ") + AppInfo::kName + "/" + g_version);
    jobjectArray h = env->NewObjectArray((jsize)all.size(), env->FindClass("java/lang/String"), nullptr);
    for (jsize i = 0; i < (jsize)all.size(); i++)
    {
        jstring s = Android_NewString(env, all[i].c_str());
        env->SetObjectArrayElement(h, i, s);
        env->DeleteLocalRef(s);
    }
    jbyteArray b = nullptr;
    if (body)
    {
        b = env->NewByteArray((jsize)size);
        env->SetByteArrayRegion(b, 0, (jsize)size, (const jbyte*)body);
    }
    jstring jm = Android_NewString(env, method.c_str()), ju = Android_NewString(env, url.c_str()), jr = Android_NewString(env, range.c_str());
    auto r = (jobjectArray)env->CallStaticObjectMethod(cls, m, jm, ju, h, b, (jlong)maxBytes, jr);
    bool ok = false;
    if (env->ExceptionCheck() || !r)
    {
        env->ExceptionClear();
        error = "cannot use the network";
    }
    else
    {
        // [Integer status, byte[] body, String error]
        jobject st = env->GetObjectArrayElement(r, 0);
        jclass integer = env->FindClass("java/lang/Integer");
        status = env->CallIntMethod(st, env->GetMethodID(integer, "intValue", "()I"));
        if (auto data = (jbyteArray)env->GetObjectArrayElement(r, 1))
        {
            jsize n = env->GetArrayLength(data);
            answer.resize((size_t)n);
            env->GetByteArrayRegion(data, 0, n, (jbyte*)answer.data());
        }
        if (auto e = (jstring)env->GetObjectArrayElement(r, 2))
        {
            const char* c = env->GetStringUTFChars(e, nullptr);
            error = c ? c : "";
            if (c) env->ReleaseStringUTFChars(e, c);
        }
        ok = error.empty();
    }
    env->PopLocalFrame(nullptr);
    return ok;
}
}   // namespace

// A GET's answer streams into a file in the app's folder (NativeLibrary.httpToFile, 64 KB at a
// time), then goes to the sink from there in pieces: a mod download can be gigabytes, which the
// whole-answer request (Request) held in the app's memory twice, as a Java array and a copy here
// (Dec 5 bug scan). The file's progress comes back through httpProgress; its cancel stops it.
bool Http_Fetch(const std::string& url, const std::function<bool(const uint8_t*, size_t)>& sink, std::string& error,
                HttpProgress* progress, uint64_t maxBytes, const std::string& range)
{
    JNIEnv* env = Android_Env();
    jclass cls = Android_NativeClass();
    static jmethodID m = nullptr;
    if (env && cls && !m)
        m = env->GetStaticMethodID(cls, "httpToFile",
                                   "(Ljava/lang/String;[Ljava/lang/String;JLjava/lang/String;Ljava/lang/String;J)[Ljava/lang/Object;");
    if (!env || !cls || !m)
    {
        if (env && env->ExceptionCheck()) env->ExceptionClear();
        error = "cannot use the network (the app isn't there)";
        return false;
    }
    // (a file of its own per download: several can run at once)
    static std::atomic<uint32_t> s_next{ 0 };
    std::error_code ec;
    const std::filesystem::path dir = Android_AppDir() / "tmp";
    std::filesystem::create_directories(dir, ec);
    const std::filesystem::path file = dir / std::format("download-{}.part", s_next++);
    struct Remove   // (the file goes whatever happens below)
    {
        std::filesystem::path p;
        ~Remove() { std::error_code e; std::filesystem::remove(p, e); }
    } remove{ file };

    if (env->PushLocalFrame(16) != 0)
    {
        env->ExceptionClear();
        error = "cannot use the network (out of memory)";
        return false;
    }
    const std::string agent = std::string("User-Agent: ") + AppInfo::kName + "/" + g_version;
    jobjectArray h = env->NewObjectArray(1, env->FindClass("java/lang/String"), nullptr);
    env->SetObjectArrayElement(h, 0, Android_NewString(env, agent));
    auto r = (jobjectArray)env->CallStaticObjectMethod(cls, m, Android_NewString(env, url), h, (jlong)maxBytes,
                                                        Android_NewString(env, range), Android_NewString(env, file.string()),
                                                        (jlong)(intptr_t)progress);
    long status = 0;
    if (env->ExceptionCheck() || !r)
    {
        env->ExceptionClear();
        error = "cannot use the network";
    }
    else
    {
        // [Integer status, String error]
        jobject st = env->GetObjectArrayElement(r, 0);
        status = env->CallIntMethod(st, env->GetMethodID(env->FindClass("java/lang/Integer"), "intValue", "()I"));
        if (auto e = (jstring)env->GetObjectArrayElement(r, 1))
        {
            const char* c = env->GetStringUTFChars(e, nullptr);
            error = c ? c : "network error";
            if (c) env->ReleaseStringUTFChars(e, c);
        }
    }
    env->PopLocalFrame(nullptr);
    if (!error.empty()) return false;
    if (status != (range.empty() ? 200 : 206))
    {
        error = std::format("the server answered {}", status);
        return false;
    }
    // the answer to the sink, 64 KB at a time
    FILE* f = fopen(file.c_str(), "rb");
    if (!f)
    {
        error = "the download couldn't be read back";
        return false;
    }
    std::vector<uint8_t> buf(1 << 16);
    bool ok = true;
    for (size_t n; ok && (n = fread(buf.data(), 1, buf.size(), f)) > 0;)
        ok = sink(buf.data(), n);
    fclose(f);
    if (!ok) error = "the download couldn't be kept";
    return ok;
}

// NativeLibrary.httpProgress: how far httpToFile got, into the caller's HttpProgress (0: none);
// false when the player cancelled
extern "C" JNIEXPORT jboolean JNICALL Java_io_github_flankrat_recomparch_NativeLibrary_httpProgress(JNIEnv*, jclass, jlong p,
                                                                                                     jlong done, jlong total)
{
    auto* progress = reinterpret_cast<HttpProgress*>((intptr_t)p);
    if (!progress) return JNI_TRUE;
    progress->done = (uint64_t)done;
    if (total > 0) progress->total = (uint64_t)total;
    return progress->cancel ? JNI_FALSE : JNI_TRUE;
}

bool Http_Post(const std::string& url, const std::vector<std::string>& headers, const void* body, size_t size, long& status,
               std::string& error)
{
    std::string answer;
    if (!Request("POST", url, headers, body, size, 1 << 20, "", status, answer, error)) return false;
    if (status < 200 || status >= 300)
    {
        error = std::format("the server answered {}", status);
        return false;
    }
    return true;
}

bool Http_Request(const std::string& url, const std::vector<std::string>& headers, const std::string& body,
                  HttpAnswer& answer, std::string& error, size_t maxBytes)
{
    answer = {};
    // (Request: false with a message when no answer came; an error status is an answer here)
    std::string why;
    bool ok = Request(body.empty() ? "GET" : "POST", url, headers, body.empty() ? nullptr : body.data(), body.size(), maxBytes,
                      "", answer.status, answer.body, why);
    if (!ok && answer.status == 0)
    {
        error = why;
        return false;
    }
    return true;
}
