// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// HTTPS requests, implemented per platform (WinHTTP on Windows, libcurl elsewhere).
#include "../net/http.h"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// Streams one download: the reply body is passed to consume piece after piece as it comes in, and
// consume answering false ends the transfer. Redirects are followed, but never from https to plain
// http. The call returns false with a reason in whyFailed when the connection fails, the status is
// not 200 (206 when byteWindow is set), the body exceeds ceiling (tested against the announced size
// before reading and again on the bytes counted while reading), consume stopped it, or
// tracker->cancel became true. byteWindow, when not empty, is "first-last" with both offsets
// included and must come back as one 206 part; the caller fills tracker->total itself then.
bool Http_Fetch(const std::string& location,
                const std::function<bool(const uint8_t*, size_t)>& consume,
                std::string& whyFailed,
                HttpProgress* tracker,
                uint64_t ceiling,
                const std::string& byteWindow = {});

// Result of Http_Request.
struct HttpAnswer
{
    long status = 0;    // HTTP status, 0 when none arrived
    std::string body;   // reply body, at most maxBytes
};
// One request/response to an https address: POST when body is non-empty, otherwise GET.
// headers are complete "Name: value" lines; the program's User-Agent is added unless a line
// already sets one. A POST does not follow redirects. Returns false (with error) only when no
// reply arrived or it exceeded maxBytes; 4xx/5xx statuses are still a successful call.
bool Http_Request(const std::string& url, const std::vector<std::string>& headers, const std::string& body,
                  HttpAnswer& answer, std::string& error, size_t maxBytes = 4u << 20);

#ifndef _WIN32
// POSTs size bytes of body with the given header lines (used by the report sender). status is the
// HTTP status (0 if none); returns true only for a 2xx status. The reply body is discarded.
bool Http_Post(const std::string& url, const std::vector<std::string>& headers, const void* body, size_t size,
               long& status, std::string& error);
#endif
