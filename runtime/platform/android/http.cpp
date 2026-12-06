// SPDX-License-Identifier: GPL-2.0-only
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
    std::vector<std::string> all = headers;
    // the program's User-Agent, unless the caller gives one (RetroAchievements' own format)
    bool agent = std::any_of(headers.begin(), headers.end(), [](const std::string& h) { return strncasecmp(h.c_str(), "User-Agent:", 11) == 0; });
    if (!agent) all.push_back(std::string("User-Agent: ") + AppInfo::kName + "/" + g_version);
    jobjectArray h = env->NewObjectArray((jsize)all.size(), env->FindClass("java/lang/String"), nullptr);
    for (jsize i = 0; i < (jsize)all.size(); i++)
    {
        jstring s = env->NewStringUTF(all[i].c_str());
        env->SetObjectArrayElement(h, i, s);
        env->DeleteLocalRef(s);
    }
    jbyteArray b = nullptr;
    if (body)
    {
        b = env->NewByteArray((jsize)size);
        env->SetByteArrayRegion(b, 0, (jsize)size, (const jbyte*)body);
    }
    jstring jm = env->NewStringUTF(method.c_str()), ju = env->NewStringUTF(url.c_str()), jr = env->NewStringUTF(range.c_str());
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
    env->DeleteLocalRef(h);
    if (b) env->DeleteLocalRef(b);
    env->DeleteLocalRef(jm);
    env->DeleteLocalRef(ju);
    env->DeleteLocalRef(jr);
    return ok;
}
}   // namespace

bool Http_Fetch(const std::string& url, const std::function<bool(const uint8_t*, size_t)>& sink, std::string& error,
                HttpProgress* progress, uint64_t maxBytes, const std::string& range)
{
    long status = 0;
    std::string body;
    if (!Request("GET", url, {}, nullptr, 0, maxBytes, range, status, body, error)) return false;
    if (status != (range.empty() ? 200 : 206))
    {
        error = std::format("the server answered {}", status);
        return false;
    }
    if (progress)
    {
        if (range.empty()) progress->total = body.size();
        progress->done = body.size();
        if (progress->cancel) return false;
    }
    if (!sink((const uint8_t*)body.data(), body.size()))
    {
        error = "the download couldn't be kept";
        return false;
    }
    return true;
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
