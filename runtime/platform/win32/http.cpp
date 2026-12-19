// SPDX-License-Identifier: GPL-3.0-or-later
#include "../http.h"
#include "app_info.h"
#include "../../log.h"
#include "../../version.h"
#include <algorithm>
#include <cstdio>
#include <format>
#include <functional>
#include <vector>
#include <windows.h>
#include <winhttp.h>
// HTTPS requests on Windows through WinHTTP, used synchronously (each call blocks its thread).

namespace
{
// Size of each read from a response.
constexpr DWORD kChunk = 64 * 1024;

// UTF-8 text to UTF-16 for the W-suffixed Win32 calls.
std::wstring Widen(const std::string& s)
{
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

// Owns one WinHTTP handle and closes it when it goes out of scope.
struct HttpHandle
{
    HINTERNET h = nullptr;
    HttpHandle() = default;
    explicit HttpHandle(HINTERNET handle) : h(handle) {}
    HttpHandle(const HttpHandle&) = delete;
    HttpHandle& operator=(const HttpHandle&) = delete;
    HttpHandle& operator=(HINTERNET handle)
    {
        if (h) WinHttpCloseHandle(h);
        h = handle;
        return *this;
    }
    ~HttpHandle()
    {
        if (h) WinHttpCloseHandle(h);
    }
    operator HINTERNET() const { return h; }
};

// The pieces of an https address that WinHTTP wants separately.
struct Target
{
    std::wstring host;
    INTERNET_PORT port = 0;
    std::wstring path;   // path plus query string, as sent in the request line
};

// Splits url into host, port and request path; false (with a message) for anything that
// doesn't parse or isn't https.
bool ParseUrl(const std::string& url, Target& t, std::string& error)
{
    std::wstring wide = Widen(url);
    wchar_t host[256];
    wchar_t path[4096];
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 4096;
    // (DWORD)-1: point into the input string instead of copying these parts
    uc.dwSchemeLength = (DWORD)-1;
    uc.dwExtraInfoLength = (DWORD)-1;
    if (wide.empty() || !WinHttpCrackUrl(wide.c_str(), 0, 0, &uc) || uc.nScheme != INTERNET_SCHEME_HTTPS)
    {
        error = std::format("not a usable https:// address: {}", url);
        return false;
    }
    t.host.assign(host, uc.dwHostNameLength);
    t.port = uc.nPort;
    t.path.assign(path, uc.dwUrlPathLength);
    if (uc.lpszExtraInfo && uc.dwExtraInfoLength) t.path.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    return true;
}

// The server part of an https address, for messages: what lies between "https://" and the
// next slash.
std::string HostOf(const std::string& url)
{
    size_t start = url.find("://");
    start = start == std::string::npos ? 0 : start + 3;
    size_t end = url.find('/', start);
    return url.substr(start, end == std::string::npos ? std::string::npos : end - start);
}

// A WinHTTP session with this user agent: the system's automatic proxy settings when the
// Windows version knows them, otherwise (older Windows, Wine) the default proxy mode.
HINTERNET OpenSession(const std::wstring& agent, std::string& error)
{
    HINTERNET s = WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                              WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s)
        s = WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) error = "WinHTTP could not be started, so the network can't be used";
    return s;
}

// The program's own user agent: "<name>/<version>".
std::wstring DefaultAgent()
{
    return std::wstring(AppInfo::kNameW) + L"/" + Widen(g_version);
}

// Sets how redirects are handled on a request.
void SetRedirectPolicy(HINTERNET request, DWORD policy)
{
    WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy));
}

// The numeric HTTP status of a received response, 0 if there is none.
DWORD StatusOf(HINTERNET request)
{
    DWORD status = 0, len = sizeof(status);
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                             &status, &len, WINHTTP_NO_HEADER_INDEX))
        return 0;
    return status;
}
}   // namespace

bool Http_Fetch(const std::string& url, const std::function<bool(const uint8_t*, size_t)>& sink, std::string& error,
                HttpProgress* progress, uint64_t maxBytes, const std::string& range)
{
    Target t;
    if (!ParseUrl(url, t, error)) return false;
    HttpHandle session(OpenSession(DefaultAgent(), error));
    if (!session) return false;
    // name lookup, connect, send, receive limits in milliseconds
    WinHttpSetTimeouts(session, 10000, 10000, 15000, 30000);

    // the message used when the server can't be reached or doesn't answer
    auto unreachable = [&](DWORD code) {
        error = std::format("could not reach {} (error {})", HostOf(url), code);
        return false;
    };
    HttpHandle connection(WinHttpConnect(session, t.host.c_str(), t.port, 0));
    if (!connection) return unreachable(GetLastError());
    HttpHandle request(WinHttpOpenRequest(connection, L"GET", t.path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                          WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
    if (!request) return unreachable(GetLastError());
    // follow redirects, but never from https down to http (set even though it is the default)
    SetRedirectPolicy(request, WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP);

    // a part of the file only: one Range header, nothing else extra
    std::wstring headers;
    if (!range.empty()) headers = L"Range: bytes=" + Widen(range);
    BOOL sent = headers.empty()
                    ? WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)
                    : WinHttpSendRequest(request, headers.c_str(), (DWORD)headers.size(), WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
    if (!sent || !WinHttpReceiveResponse(request, nullptr)) return unreachable(GetLastError());

    // whole file: 200; a part: 206
    DWORD status = StatusOf(request);
    if (status != (range.empty() ? 200u : 206u))
    {
        error = std::format("{} answered with HTTP status {}", url, status);
        return false;
    }

    auto rejectOversizeBody = [&]() {
        error = std::format("{} is bigger than the {} MB allowed", url, maxBytes >> 20);
        return false;
    };
    // Content-Length (as text, so sizes above 4 GiB come through) when the server sends it
    uint64_t length = 0;
    wchar_t lenText[32];
    DWORD lenSize = sizeof(lenText);
    if (WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX, lenText, &lenSize,
                            WINHTTP_NO_HEADER_INDEX))
    {
        length = _wcstoui64(lenText, nullptr, 10);
        if (length > maxBytes) return rejectOversizeBody();
    }
    // for a part, the caller keeps track of the total itself
    if (range.empty() && progress) progress->total = length;

    // read the body piece by piece and hand each piece to the sink
    std::vector<uint8_t> buf(kChunk);
    uint64_t received = 0;
    for (;;)
    {
        if (progress && progress->cancel)
        {
            error = "download cancelled";
            return false;
        }
        DWORD got = 0;
        if (!WinHttpReadData(request, buf.data(), kChunk, &got))
        {
            error = std::format("the download from {} broke off (error {})", url, GetLastError());
            return false;
        }
        if (got == 0) break;   // end of the body
        received += got;
        if (received > maxBytes) return rejectOversizeBody();
        if (!sink(buf.data(), got))
        {
            error = "the downloaded data could not be stored";
            return false;
        }
        if (progress) progress->done += got;
    }
    return true;
}

bool Http_Request(const std::string& url, const std::vector<std::string>& headers, const std::string& body,
                  HttpAnswer& answer, std::string& error, size_t maxBytes)
{
    answer = {};
    Target t;
    if (!ParseUrl(url, t, error)) return false;

    // a "User-Agent:" line (any letter case) replaces the program's agent; the other lines are
    // sent as they are, each ended by CRLF
    std::wstring agent = DefaultAgent();
    std::wstring extra;
    static constexpr char kAgentPrefix[] = "User-Agent:";
    constexpr size_t kAgentLen = sizeof(kAgentPrefix) - 1;
    for (const std::string& line : headers)
    {
        if (line.size() >= kAgentLen && _strnicmp(line.c_str(), kAgentPrefix, kAgentLen) == 0)
        {
            size_t v = line.find_first_not_of(' ', kAgentLen);
            agent = Widen(v == std::string::npos ? std::string() : line.substr(v));
        }
        else
            extra += Widen(line) + L"\r\n";
    }

    HttpHandle session(OpenSession(agent, error));
    if (!session) return false;
    // name lookup, connect, send, receive limits in milliseconds
    WinHttpSetTimeouts(session, 10000, 10000, 30000, 60000);

    auto unreachable = [&](DWORD code) {
        error = std::format("could not reach {} (error {})", HostOf(url), code);
        return false;
    };
    bool post = !body.empty();
    HttpHandle connection(WinHttpConnect(session, t.host.c_str(), t.port, 0));
    if (!connection) return unreachable(GetLastError());
    HttpHandle request(WinHttpOpenRequest(connection, post ? L"POST" : L"GET", t.path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                          WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
    if (!request) return unreachable(GetLastError());
    // a POST is never redirected; a GET may be, but not from https to http
    SetRedirectPolicy(request, post ? WINHTTP_OPTION_REDIRECT_POLICY_NEVER : WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP);

    // the body goes out with the request itself (empty for a GET)
    LPVOID data = post ? (LPVOID)body.data() : WINHTTP_NO_REQUEST_DATA;
    DWORD dataLen = (DWORD)body.size();
    BOOL sent = extra.empty() ? WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, data, dataLen, dataLen, 0)
                              : WinHttpSendRequest(request, extra.c_str(), (DWORD)extra.size(), data, dataLen, dataLen, 0);
    if (!sent || !WinHttpReceiveResponse(request, nullptr)) return unreachable(GetLastError());

    // any status counts as an answer; the caller judges it
    answer.status = (long)StatusOf(request);

    std::vector<char> buf(kChunk);
    for (;;)
    {
        DWORD got = 0;
        if (!WinHttpReadData(request, buf.data(), kChunk, &got))
        {
            error = std::format("the answer from {} was cut short (error {})", HostOf(url), GetLastError());
            return false;
        }
        if (got == 0) break;   // end of the answer
        if (answer.body.size() + got > maxBytes)
        {
            error = std::format("the answer from {} is bigger than the {} KB allowed", HostOf(url), maxBytes >> 10);
            return false;
        }
        answer.body.append(buf.data(), got);
    }
    return true;
}
