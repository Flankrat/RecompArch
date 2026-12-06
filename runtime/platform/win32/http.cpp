// SPDX-License-Identifier: GPL-2.0-only
// HTTPS through WinHTTP (automatic proxy where Windows has it).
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

namespace
{
std::wstring Wide(const std::string& s)
{
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

struct Handle
{
    HINTERNET h = nullptr;
    ~Handle() { if (h) WinHttpCloseHandle(h); }
};
}   // namespace

bool Http_Fetch(const std::string& url, const std::function<bool(const uint8_t*, size_t)>& sink, std::string& error,
                HttpProgress* progress, uint64_t maxBytes, const std::string& range)
{
    std::wstring wurl = Wide(url);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256], path[4096];
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 4096;
    uc.dwSchemeLength = (DWORD)-1;
    uc.dwExtraInfoLength = (DWORD)-1;
    // https only, as on Linux and Android (and Http_Download below): nothing this program
    // fetches is served over plain http, and an http answer could be changed on the way
    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc) || uc.nScheme != INTERNET_SCHEME_HTTPS)
    {
        error = "not an https address: " + url;
        return false;
    }
    std::wstring target = std::wstring(uc.lpszUrlPath, uc.dwUrlPathLength) +
                          (uc.lpszExtraInfo ? std::wstring(uc.lpszExtraInfo, uc.dwExtraInfoLength) : L"");
    std::wstring agent = std::wstring(AppInfo::kNameW) + L"/" + Wide(g_version);
    Handle session{ WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                WINHTTP_NO_PROXY_BYPASS, 0) };
    if (!session.h)   // older Windows (and Wine) without the automatic proxy mode
        session.h = WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                                WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session.h)
    {
        error = "cannot use the network (WinHTTP)";
        return false;
    }
    WinHttpSetTimeouts(session.h, 10000, 10000, 15000, 30000);
    Handle conn{ WinHttpConnect(session.h, std::wstring(host, uc.dwHostNameLength).c_str(), uc.nPort, 0) };
    bool https = uc.nScheme == INTERNET_SCHEME_HTTPS;
    Handle req{ conn.h ? WinHttpOpenRequest(conn.h, L"GET", target.c_str(), nullptr, WINHTTP_NO_REFERER,
                                            WINHTTP_DEFAULT_ACCEPT_TYPES, https ? WINHTTP_FLAG_SECURE : 0)
                       : nullptr };
    // never follow a redirect from https to plain http (WinHTTP's default, made explicit)
    DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    if (req.h) WinHttpSetOption(req.h, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy));
    // a part of the file only (the updater's changed files, from the release's zip)
    std::wstring headers = range.empty() ? L"" : L"Range: bytes=" + Wide(range);
    if (!req.h ||
        !WinHttpSendRequest(req.h, headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(),
                            headers.empty() ? 0 : (DWORD)-1L, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(req.h, nullptr))
    {
        error = std::format("cannot reach {} (error {})", std::string(url.substr(0, url.find('/', 8))), GetLastError());
        return false;
    }
    DWORD status = 0, len = sizeof(status);
    WinHttpQueryHeaders(req.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                        &status, &len, WINHTTP_NO_HEADER_INDEX);
    if (status != (range.empty() ? 200u : 206u))
    {
        error = std::format("{} answered with status {}", url, status);
        return false;
    }
    uint64_t length = 0;
    {
        wchar_t buf[32];
        DWORD n = sizeof(buf);
        if (WinHttpQueryHeaders(req.h, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX, buf, &n,
                                WINHTTP_NO_HEADER_INDEX))
            length = _wcstoui64(buf, nullptr, 10);
    }
    auto tooLarge = [&] { error = std::format("{} is larger than {} MB", url, maxBytes >> 20); return false; };
    if (length > maxBytes) return tooLarge();
    if (progress && range.empty()) progress->total = length;
    uint64_t received = 0;
    std::vector<uint8_t> chunk(1 << 16);
    for (;;)
    {
        if (progress && progress->cancel)
        {
            error = "canceled";
            return false;
        }
        DWORD got = 0;
        if (!WinHttpReadData(req.h, chunk.data(), (DWORD)chunk.size(), &got))
        {
            error = std::format("download from {} interrupted (error {})", url, GetLastError());
            return false;
        }
        if (got == 0) break;
        received += got;
        if (received > maxBytes) return tooLarge();
        if (!sink(chunk.data(), got))
        {
            error = "cannot write the download";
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
    std::wstring wurl = Wide(url);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256], path[4096];
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 4096;
    uc.dwSchemeLength = (DWORD)-1;
    uc.dwExtraInfoLength = (DWORD)-1;
    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc) || uc.nScheme != INTERNET_SCHEME_HTTPS)
    {
        error = "not an https address: " + url;
        return false;
    }
    std::wstring target = std::wstring(uc.lpszUrlPath, uc.dwUrlPathLength) +
                          (uc.lpszExtraInfo ? std::wstring(uc.lpszExtraInfo, uc.dwExtraInfoLength) : L"");
    // the User-Agent is the session's (a header line given for it replaces the program's)
    std::wstring agent = std::wstring(AppInfo::kNameW) + L"/" + Wide(g_version);
    std::wstring extra;
    for (const std::string& line : headers)
    {
        if (_strnicmp(line.c_str(), "User-Agent:", 11) == 0)
            agent = Wide(line.substr(std::min(line.size(), line.find_first_not_of(' ', 11))));
        else
            extra += Wide(line) + L"\r\n";
    }
    Handle session{ WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                WINHTTP_NO_PROXY_BYPASS, 0) };
    if (!session.h)
        session.h = WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                                WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session.h)
    {
        error = "cannot use the network (WinHTTP)";
        return false;
    }
    WinHttpSetTimeouts(session.h, 10000, 10000, 30000, 60000);
    Handle conn{ WinHttpConnect(session.h, std::wstring(host, uc.dwHostNameLength).c_str(), uc.nPort, 0) };
    bool post = !body.empty();
    Handle req{ conn.h ? WinHttpOpenRequest(conn.h, post ? L"POST" : L"GET", target.c_str(), nullptr, WINHTTP_NO_REFERER,
                                            WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                       : nullptr };
    if (req.h)
    {
        // a GET follows redirects (never to plain http); a POST isn't repeated somewhere else
        DWORD policy = post ? WINHTTP_OPTION_REDIRECT_POLICY_NEVER : WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
        WinHttpSetOption(req.h, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy));
    }
    if (!req.h ||
        !WinHttpSendRequest(req.h, extra.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : extra.c_str(), extra.empty() ? 0 : (DWORD)-1L,
                            post ? (LPVOID)body.data() : WINHTTP_NO_REQUEST_DATA, (DWORD)body.size(), (DWORD)body.size(), 0) ||
        !WinHttpReceiveResponse(req.h, nullptr))
    {
        error = std::format("cannot reach {} (error {})", std::string(url.substr(0, url.find('/', 8))), GetLastError());
        return false;
    }
    DWORD status = 0, len = sizeof(status);
    WinHttpQueryHeaders(req.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                        &status, &len, WINHTTP_NO_HEADER_INDEX);
    answer.status = (long)status;
    std::vector<uint8_t> chunk(1 << 16);
    for (;;)
    {
        DWORD got = 0;
        if (!WinHttpReadData(req.h, chunk.data(), (DWORD)chunk.size(), &got))
        {
            error = std::format("the answer from {} was cut off (error {})", std::string(url.substr(0, url.find('/', 8))),
                                GetLastError());
            return false;
        }
        if (got == 0) break;
        if (answer.body.size() + got > maxBytes)
        {
            error = std::format("the answer from {} is larger than {} KB", std::string(url.substr(0, url.find('/', 8))),
                                maxBytes >> 10);
            return false;
        }
        answer.body.append((const char*)chunk.data(), got);
    }
    return true;
}
