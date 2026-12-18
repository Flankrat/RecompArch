// SPDX-License-Identifier: GPL-2.0-only
// HTTPS on Linux through the system's libcurl, opened with dlopen the first time it is needed:
// the program starts and runs without it (only the network features are then unavailable),
// and no curl headers are needed to build it. Only https addresses are allowed.
#include "app_info.h"
#include "../../log.h"
#include "../../version.h"

#include <dlfcn.h>
#include <strings.h>

#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "../http.h"

namespace
{
// The parts of libcurl's ABI used here (values from curl.h; they never change).
typedef void CURL;            // an easy handle (opaque)
struct curl_slist;            // a list of header lines (opaque)
typedef int64_t curl_off_t;   // 64-bit sizes

// curl_easy_setopt option numbers: long options below 10000, pointers from 10000, function
// pointers from 20000, curl_off_t from 30000.
enum : int
{  // CLEANROOM_BRACE(B3l.http.cpp.2)
              kOptUrl = 10002, kOptWriteFunction = 20011, kOptWriteData = 10001, kOptErrorBuffer = 10010,
              kOptUserAgent = 10018, kOptLowSpeedLimit = 19, kOptLowSpeedTime = 20, kOptNoProgress = 43,
              kOptFollowLocation = 52, kOptMaxRedirs = 68, kOptConnectTimeout = 78, kOptTimeout = 13,
              kOptNoSignal = 99, kOptXferInfoFunction = 20219, kOptXferInfoData = 10057,
              kOptSslVerifyPeer = 64, kOptSslVerifyHost = 81, kOptProtocols = 181, kOptRedirProtocols = 182,
              kOptProtocolsStr = 10318, kOptRedirProtocolsStr = 10319, kOptMaxFileSizeLarge = 30117,
              kOptRange = 10007,
              // for Http_Post: a POST with this body and these header lines
              kOptPost = 47, kOptPostFields = 10015, kOptPostFieldSizeLarge = 30120, kOptHttpHeader = 10023,
};
constexpr long kProtoHttps = 2;                  // CURLPROTO_HTTPS (bit mask)
constexpr int kInfoResponseCode = 0x200002;      // CURLINFO_RESPONSE_CODE (a long)
constexpr long kGlobalDefault = 3;               // CURL_GLOBAL_DEFAULT
constexpr int kErrWriteError = 23;               // CURLE_WRITE_ERROR
constexpr int kErrAbortedByCallback = 42;        // CURLE_ABORTED_BY_CALLBACK
constexpr int kErrFileSizeExceeded = 63;         // CURLE_FILESIZE_EXCEEDED
constexpr size_t kErrorBufferSize = 256;         // CURL_ERROR_SIZE

// The libcurl functions, resolved from the library (all null when it could not be loaded).
struct CurlApi
{
    int (*globalInit)(long flags) = nullptr;
    CURL* (*easyInit)() = nullptr;
    int (*easySetopt)(CURL*, int option, ...) = nullptr;
    int (*easyPerform)(CURL*) = nullptr;
    int (*easyGetinfo)(CURL*, int info, ...) = nullptr;
    void (*easyCleanup)(CURL*) = nullptr;
    const char* (*easyStrerror)(int code) = nullptr;
    curl_slist* (*slistAppend)(curl_slist*, const char*) = nullptr;
    void (*slistFreeAll)(curl_slist*) = nullptr;
};

// Loads libcurl once (thread-safe); null if it is missing or unusable.
const CurlApi* Curl()
{
    static CurlApi api;
    static const CurlApi* result = nullptr;
    static std::once_flag once;
    std::call_once(once, [] {
        void* h = nullptr;
        for (const char* name : {"libcurl.so.4", "libcurl-gnutls.so.4", "libcurl.so"})
            if ((h = dlopen(name, RTLD_NOW | RTLD_LOCAL))) break;
        if (!h)
        {
            const char* why = dlerror();
            LOG_WARN("libcurl was not found ({}); downloads and online features are off", why ? why : "?");
            return;
        }
        api.globalInit = (decltype(api.globalInit))dlsym(h, "curl_global_init");
        api.easyInit = (decltype(api.easyInit))dlsym(h, "curl_easy_init");
        api.easySetopt = (decltype(api.easySetopt))dlsym(h, "curl_easy_setopt");
        api.easyPerform = (decltype(api.easyPerform))dlsym(h, "curl_easy_perform");
        api.easyGetinfo = (decltype(api.easyGetinfo))dlsym(h, "curl_easy_getinfo");
        api.easyCleanup = (decltype(api.easyCleanup))dlsym(h, "curl_easy_cleanup");
        api.easyStrerror = (decltype(api.easyStrerror))dlsym(h, "curl_easy_strerror");
        api.slistAppend = (decltype(api.slistAppend))dlsym(h, "curl_slist_append");
        api.slistFreeAll = (decltype(api.slistFreeAll))dlsym(h, "curl_slist_free_all");
        bool all = api.globalInit && api.easyInit && api.easySetopt && api.easyPerform && api.easyGetinfo &&
                   api.easyCleanup && api.easyStrerror && api.slistAppend && api.slistFreeAll;
        if (!all || api.globalInit(kGlobalDefault) != 0)
        {
            LOG_WARN("the libcurl on this system can't be used; downloads and online features are off");
            return;
        }
        result = &api;
    });
    return result;
}

// Settings every request shares: our User-Agent, https only, certificate checks, no signals
// (we run on worker threads), a connect timeout and the error text buffer.
void CommonSetup(const CurlApi& c, CURL* h, char* errorBuffer, bool redirectProtocols)
{
    static const std::string agent = std::string(AppInfo::kName) + "/" + g_version;
    c.easySetopt(h, kOptUserAgent, agent.c_str());
    // https only: the string options need libcurl 7.85 or newer, the bit masks are older.
    bool strOk = c.easySetopt(h, kOptProtocolsStr, "https") == 0;
    if (redirectProtocols) strOk = c.easySetopt(h, kOptRedirProtocolsStr, "https") == 0 && strOk;
    if (!strOk)
    {
        c.easySetopt(h, kOptProtocols, kProtoHttps);
        if (redirectProtocols) c.easySetopt(h, kOptRedirProtocols, kProtoHttps);
    }
    c.easySetopt(h, kOptSslVerifyPeer, 1L);   // (libcurl's defaults, set anyway)
    c.easySetopt(h, kOptSslVerifyHost, 2L);
    c.easySetopt(h, kOptNoSignal, 1L);
    c.easySetopt(h, kOptConnectTimeout, 10L);
    c.easySetopt(h, kOptErrorBuffer, errorBuffer);
}

// "https://host" of an address: everything up to the first '/' after the scheme.
std::string HostOf(const std::string& url) { return url.substr(0, url.find('/', 8)); }

// Why a transfer failed: libcurl's detailed text if it wrote one, else the code's own text.
std::string Reason(const CurlApi& c, int rc, const char* errorBuffer)
{
    if (rc != kErrWriteError && rc != kErrAbortedByCallback && errorBuffer[0]) return errorBuffer;
    return c.easyStrerror(rc);
}

// What Http_Fetch's callbacks share during one transfer.
struct FetchState
{
    const CurlApi* curl;
    CURL* handle;
    const std::function<bool(const uint8_t*, size_t)>* sink;
    HttpProgress* progress;
    uint64_t maxBytes;
    long expected;            // 200, or 206 for a range
    long status = 0;          // 0 until read
    uint64_t received = 0;
    bool tooLarge = false;
    bool sinkFailed = false;
};

// Body data for Http_Fetch: checks the status first, then hands the bytes to the sink.
// Returning anything but the full size makes libcurl stop the transfer.
size_t OnFetchData(char* p, size_t size, size_t n, void* user)
{
    FetchState& st = *(FetchState*)user;
    const size_t bytes = size * n;
    if (st.status == 0) st.curl->easyGetinfo(st.handle, kInfoResponseCode, &st.status);
    if (st.status != st.expected) return 0;   // an error page, not the file
    if (st.progress && st.progress->cancel) return 0;
    st.received += bytes;
    if (st.received > st.maxBytes)
    {
        st.tooLarge = true;
        return 0;
    }
    if (!(*st.sink)((const uint8_t*)p, bytes))
    {
        st.sinkFailed = true;
        return 0;
    }
    if (st.progress) st.progress->done += bytes;
    return bytes;
}

}  // CLEANROOM_BRACE(B3l.http.cpp.4)

// libcurl's progress report for Http_Fetch: notes the total size and stops on cancel.
static int OnFetchProgress(void* user, curl_off_t dlTotal, curl_off_t, curl_off_t, curl_off_t)
{
    FetchState& st = *(FetchState*)user;
    if (!st.progress) return 0;
    // (for a range the caller keeps its own total)
    if (dlTotal > 0 && st.expected == 200) st.progress->total = (uint64_t)dlTotal;
    return st.progress->cancel ? 1 : 0;
}

bool Http_Fetch(const std::string& location, const std::function<bool(const uint8_t*, size_t)>& consume, std::string& whyFailed, HttpProgress* tracker, uint64_t ceiling, const std::string& byteWindow)
{
    const CurlApi* c = Curl();
    if (!c)
    {
        whyFailed = "The network can't be used: libcurl is not installed on this system";
        return false;
    }
    CURL* h = c->easyInit();
    if (!h)
    {
        whyFailed = "The network can't be used: libcurl could not start a transfer";
        return false;
    }
    char errorBuffer[kErrorBufferSize] = {};
    FetchState st{c, h, &consume, tracker, ceiling, byteWindow.empty() ? 200L : 206L};
    c->easySetopt(h, kOptUrl, location.c_str());
    CommonSetup(*c, h, errorBuffer, true);
    if (!byteWindow.empty()) c->easySetopt(h, kOptRange, byteWindow.c_str());
    // Refuses a too large file by its Content-Length before any of the body arrives.
    c->easySetopt(h, kOptMaxFileSizeLarge, (curl_off_t)ceiling);
    c->easySetopt(h, kOptFollowLocation, 1L);
    c->easySetopt(h, kOptMaxRedirs, 10L);
    // Gives up when not one byte arrived for 30 seconds.
    c->easySetopt(h, kOptLowSpeedLimit, 1L);
    c->easySetopt(h, kOptLowSpeedTime, 30L);
    c->easySetopt(h, kOptWriteFunction, &OnFetchData);
    c->easySetopt(h, kOptWriteData, &st);
    c->easySetopt(h, kOptXferInfoFunction, &OnFetchProgress);
    c->easySetopt(h, kOptXferInfoData, &st);
    c->easySetopt(h, kOptNoProgress, 0L);
    int rc = c->easyPerform(h);
    if (st.status == 0) c->easyGetinfo(h, kInfoResponseCode, &st.status);
    c->easyCleanup(h);

    if (tracker && tracker->cancel)
    {
        whyFailed = "cancelled";
        return false;
    }
    if (st.tooLarge || rc == kErrFileSizeExceeded)
    {
        whyFailed = std::format("{} is bigger than the {} MB allowed", location, ceiling >> 20);
        return false;
    }
    if (st.sinkFailed)
    {
        whyFailed = std::format("The download from {} could not be saved", location);
        return false;
    }
    if (st.status != 0 && st.status != st.expected)
    {
        whyFailed = std::format("{} answered with HTTP status {}", location, st.status);
        return false;
    }
    if (rc != 0)
    {
        std::string why = Reason(*c, rc, errorBuffer);
        if (st.status != 0)
            whyFailed = std::format("The download from {} stopped before the end: {}", location, why);
        else
            whyFailed = std::format("{} could not be reached: {}", HostOf(location), why);
        return false;
    }
    return true;
}

namespace
{
// the answer's body (Sentry's {"id": ...}) isn't needed: taken and dropped
size_t Discard(char*, size_t size, size_t n, void*) { return size * n; }
}   // namespace

bool Http_Post(const std::string& url, const std::vector<std::string>& headers, const void* body, size_t size, long& status, std::string& error)
{
    status = 0;
    const CurlApi* c = Curl();
    if (!c)
    {
        error = "The network can't be used: libcurl is not installed on this system";
        return false;
    }
    CURL* h = c->easyInit();
    if (!h)
    {
        error = "The network can't be used: libcurl could not start a transfer";
        return false;
    }
    // The header lines (one that can't be added is left out).
    curl_slist* list = nullptr;
    for (const std::string& line : headers)
        if (curl_slist* l = c->slistAppend(list, line.c_str())) list = l;
    char errorBuffer[kErrorBufferSize] = {};
    c->easySetopt(h, kOptUrl, url.c_str());
    CommonSetup(*c, h, errorBuffer, false);   // (no redirects for a POST)
    c->easySetopt(h, kOptTimeout, 60L);       // the whole send
    c->easySetopt(h, kOptPost, 1L);
    c->easySetopt(h, kOptPostFieldSizeLarge, (curl_off_t)size);
    c->easySetopt(h, kOptPostFields, body);     // not copied: must live until perform returns
    if (list) c->easySetopt(h, kOptHttpHeader, list);
    c->easySetopt(h, kOptWriteFunction, &Discard);
    int rc = c->easyPerform(h);
    c->easyGetinfo(h, kInfoResponseCode, &status);
    c->easyCleanup(h);
    if (list) c->slistFreeAll(list);
    if (rc != 0)
    {
        error = std::format("{} could not be reached: {}", HostOf(url), Reason(*c, rc, errorBuffer));
        return false;
    }
    if (status < 200 || status > 299)
    {
        error = std::format("{} answered with HTTP status {}", HostOf(url), status);
        return false;
    }
    return true;
}

namespace
{
// a whole answer, up to a limit (Http_Request)
struct Collect
{
    std::string* body;
    size_t maxBytes;
    bool tooLarge = false;
};

size_t OnCollect(char* p, size_t size, size_t n, void* user)
{
    auto& c = *(Collect*)user;
    if (c.body->size() + size * n > c.maxBytes)
    {
        c.tooLarge = true;
        return 0;
    }
    c.body->append(p, size * n);
    return size * n;
}
}   // namespace

bool Http_Request(const std::string& url, const std::vector<std::string>& headers, const std::string& body, HttpAnswer& answer, std::string& error, size_t maxBytes)
{
    answer = HttpAnswer();
    const CurlApi* c = Curl();
    if (!c)
    {
        error = "The network can't be used: libcurl is not installed on this system";
        return false;
    }
    CURL* h = c->easyInit();
    if (!h)
    {
        error = "The network can't be used: libcurl could not start a transfer";
        return false;
    }
    // Header lines go into the list, except a User-Agent, which replaces ours.
    curl_slist* list = nullptr;
    std::string agent;
    for (const std::string& line : headers)
    {
        static const char kAgent[] = "User-Agent:";
        if (strncasecmp(line.c_str(), kAgent, sizeof(kAgent) - 1) == 0)
        {
            size_t at = line.find_first_not_of(' ', sizeof(kAgent) - 1);
            agent = at == std::string::npos ? std::string() : line.substr(at);
            continue;
        }
        if (curl_slist* l = c->slistAppend(list, line.c_str())) list = l;
    }
    char errorBuffer[kErrorBufferSize] = {};
    Collect collect{&answer.body, maxBytes};
    c->easySetopt(h, kOptUrl, url.c_str());
    CommonSetup(*c, h, errorBuffer, true);
    if (!agent.empty()) c->easySetopt(h, kOptUserAgent, agent.c_str());
    c->easySetopt(h, kOptTimeout, 60L);
    if (!body.empty())
    {
        // A POST of the body (its size given, so it may contain zero bytes).
        c->easySetopt(h, kOptPost, 1L);
        c->easySetopt(h, kOptPostFieldSizeLarge, (curl_off_t)body.size());
        c->easySetopt(h, kOptPostFields, body.data());
    }
    else
    {
        // A GET, following redirects.
        c->easySetopt(h, kOptFollowLocation, 1L);
        c->easySetopt(h, kOptMaxRedirs, 10L);
    }
    if (list) c->easySetopt(h, kOptHttpHeader, list);
    c->easySetopt(h, kOptWriteFunction, &OnCollect);
    c->easySetopt(h, kOptWriteData, &collect);
    int rc = c->easyPerform(h);
    c->easyGetinfo(h, kInfoResponseCode, &answer.status);
    c->easyCleanup(h);
    if (list) c->slistFreeAll(list);
    if (collect.tooLarge)
    {
        error = std::format("The answer from {} is bigger than {} KB", HostOf(url), maxBytes >> 10);
        return false;
    }
    if (rc != 0)
    {
        error = std::format("{} could not be reached: {}", HostOf(url), Reason(*c, rc, errorBuffer));
        return false;
    }
    return true;
}
