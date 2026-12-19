// SPDX-License-Identifier: GPL-3.0-or-later
// Downloads built on Http_Fetch (http.h).
#include "http.h"
#include "../platform/http.h"
#include <cctype>
#include <cstdio>
#include <format>

bool Http_Get(const std::string& url, std::string& body, std::string& error, HttpProgress* progress)
{
    body.clear();
    // each received piece goes to the end of body
    return Http_Fetch(url, [&](const uint8_t* data, size_t size) {
        body.append(reinterpret_cast<const char*>(data), size);
        return true;
    }, error, progress, kHttpGetBodyLimit);
}

bool Http_GetRange(const std::string& url, uint64_t first, uint64_t last, std::string& body, std::string& error,
                   HttpProgress* progress)
{
    const uint64_t expected = last - first + 1;
    const size_t before = body.size();   // the part is appended after what body holds
    const bool ok = Http_Fetch(url, [&](const uint8_t* data, size_t size) {
        body.append(reinterpret_cast<const char*>(data), size);
        return true;
    }, error, progress, expected, std::format("{}-{}", first, last));
    if (!ok) return false;
    const uint64_t received = body.size() - before;
    if (received != expected)
    {
        error = std::format("{}: got {} bytes of the requested range, expected {}", url, received, expected);
        return false;
    }
    return true;
}

bool Http_Download(const std::string& url, const std::filesystem::path& file, std::string& error,
                   HttpProgress* progress, uint64_t maxBytes)
{
    // only secure addresses: the scheme is compared without regard to case
    static const char kHttps[] = "https://";
    bool https = url.size() >= sizeof(kHttps) - 1;
    for (size_t i = 0; https && i < sizeof(kHttps) - 1; i++)
        if (std::tolower((unsigned char)url[i]) != kHttps[i]) https = false;
    if (!https)
    {
        error = std::format("{} is not an https address", url);
        return false;
    }

    // the download goes to a side file that is renamed once complete
    std::filesystem::path part = file;
    part += ".part";
    FILE* f = _wfopen(part.c_str(), L"wb");
    if (!f)
    {
        error = std::format("could not open the download file {} for writing", part.string());
        return false;
    }
    bool ok = Http_Fetch(url, [&](const uint8_t* data, size_t size) {
        return std::fwrite(data, 1, size, f) == size;   // a short write stops the fetch
    }, error, progress, maxBytes);
    if (std::fclose(f) != 0 && ok)
    {
        error = std::format("writing the download to {} did not complete", part.string());
        ok = false;
    }

    std::error_code ec;
    if (ok)
    {
        std::filesystem::rename(part, file, ec);
        if (!ec) return true;
        error = std::format("the finished download could not be saved as {}", file.string());
    }
    std::filesystem::remove(part, ec);   // don't leave the partial file behind
    return false;
}
