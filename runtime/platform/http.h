// SPDX-License-Identifier: GPL-2.0-only
#pragma once
// HTTPS requests, implemented per platform (WinHTTP on Windows, libcurl elsewhere).
#include "../net/http.h"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// Downloads url with a GET and hands the body to sink in pieces as it arrives.
// - Redirects are followed, but never from https to http.
// - sink returning false stops the download.
// - Returns false, with a message in error, on a transport failure, a status other than 200
//   (206 for a range request), a body above maxBytes (checked against Content-Length first and
//   again while reading), sink returning false, or progress->cancel being set.
// - range "first-last" (inclusive byte offsets) asks for that slice only; the reply must be one
//   206 part. With a range the caller, not this function, sets progress->total.
bool Http_Fetch(const std::string& url, const std::function<bool(const uint8_t*, size_t)>& sink, std::string& error,
                HttpProgress* progress, uint64_t maxBytes, const std::string& range = {});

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
