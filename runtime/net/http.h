// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// Simple HTTP(S) downloads on top of Http_Fetch (platform/http.h): a whole body into memory,
// a byte range of a file, or a file on disk. Every function blocks until it is done, so
// callers run them on a worker thread.
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>

// Progress of a transfer, readable from another thread; set cancel to stop it.
struct HttpProgress
{
    std::atomic<uint64_t> done{ 0 };     // bytes received so far
    std::atomic<uint64_t> total{ 0 };    // expected size, 0 while not known
    std::atomic<bool> cancel{ false };   // set to true to abort the transfer
};

// largest body Http_Get accepts
constexpr uint64_t kHttpGetBodyLimit = 64ull << 20;
// default largest file Http_Download writes
constexpr uint64_t kHttpMaxDownload = 4ull << 30;

// Downloads url into body (cleared first). Returns false and sets error when the transfer
// fails, the HTTP status is not 200, the body is larger than kHttpGetBodyLimit, or it is cancelled.
bool Http_Get(const std::string& url, std::string& body, std::string& error, HttpProgress* progress = nullptr);

// Fetches bytes first..last (both included) of url and appends them to body, which keeps
// what it held. False with error set when the fetch fails or the size received is wrong.
bool Http_GetRange(const std::string& url, uint64_t first, uint64_t last, std::string& body, std::string& error,
                   HttpProgress* progress = nullptr);

// Downloads an https url to file, through "<file>.part" so a failed download never leaves
// a partial file under the real name. False with error set on any failure.
bool Http_Download(const std::string& url, const std::filesystem::path& file, std::string& error,
                   HttpProgress* progress = nullptr, uint64_t maxBytes = kHttpMaxDownload);
