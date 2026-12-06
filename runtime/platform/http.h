// SPDX-License-Identifier: GPL-2.0-only
#pragma once
// HTTPS GET for the mod browser (Windows: WinHTTP; Linux: the system's libcurl, loaded when
// first needed). runtime/net/http.h builds its downloads on it. On Linux also a POST, which
// sends the reports a player chooses to send (report_send.cpp; Windows sends those with
// Sentry's own WinHTTP transport).
#include "../net/http.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

// GET url (redirects followed, never from https to http), passing the body to sink in
// pieces; false with a message on failure, a non-200 status, a body over maxBytes (by its
// Content-Length or while reading), a sink that returned false or progress->cancel.
// range: "first-last" (bytes, both included) asks for that part of the file only, which must
// come back as one (status 206); progress->total is then left to the caller.
bool Http_Fetch(const std::string& url, const std::function<bool(const uint8_t*, size_t)>& sink, std::string& error,
                HttpProgress* progress, uint64_t maxBytes, const std::string& range = {});

#include <vector>

// One request with its whole answer (RetroAchievements' server calls: achievements/
// achievements.cpp). A POST of body when it isn't empty, else a GET, to an https address with
// these header lines ("Name: value"); the program's User-Agent unless one is among them. No
// redirects for a POST. The answer's status (0 when none came) and body (at most maxBytes).
// False with a message only when no answer came (or a bigger one); a non-2xx status is an
// answer like any other, for the caller to read.
struct HttpAnswer
{
    long status = 0;
    std::string body;
};
bool Http_Request(const std::string& url, const std::vector<std::string>& headers, const std::string& body,
                  HttpAnswer& answer, std::string& error, size_t maxBytes = 4u << 20);

#ifndef _WIN32
// POST body (size bytes) to an https url with the given header lines ("Name: value");
// status is the server's HTTP status (0 if none came). True for a 2xx answer; false with a
// message otherwise. The answer's body is ignored.
bool Http_Post(const std::string& url, const std::vector<std::string>& headers, const void* body, size_t size,
               long& status, std::string& error);
#endif
