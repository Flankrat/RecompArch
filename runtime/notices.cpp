// SPDX-License-Identifier: GPL-2.0-or-later
// In-game notices (notices.h).
#include "notices.h"
#include "log.h"

#ifndef __ANDROID__
#include "platform/http.h"
#include "platform/image.h"
#endif

#include <deque>
#include <mutex>
#include <thread>

#ifdef __ANDROID__
void Android_Notice(const std::string& title, const std::string& text);   // platform/android/jni.cpp
#endif

namespace
{
std::mutex s_lock;
std::deque<Notice> s_queue;
}   // namespace

namespace
{
void Push(Notice n)
{
    LOG_INFO("notice: {}: {}{}", n.title, n.text, n.image.empty() ? "" : " (with its picture)");
#ifdef __ANDROID__
    Android_Notice(n.title, n.text);   // (a toast over the game; no overlay of ours there)
#else
    std::lock_guard lk(s_lock);
    s_queue.push_back(std::move(n));
    while (s_queue.size() > 16) s_queue.pop_front();   // (nobody showing them: the oldest go)
#endif
}
}   // namespace

void Notice_Post(NoticeKind kind, const std::string& title, const std::string& text) { Push({ kind, title, text }); }

void Notice_PostImage(NoticeKind kind, const std::string& title, const std::string& text, const std::string& imageUrl)
{
#ifdef __ANDROID__
    (void)imageUrl;
    Notice_Post(kind, title, text);
#else
    if (imageUrl.empty()) return Notice_Post(kind, title, text);
    std::thread([kind, title, text, imageUrl] {
        Notice n{ kind, title, text };
        HttpAnswer answer;
        std::string error;
        // (a badge is a few KB; 1 MB at most)
        if (!Http_Request(imageUrl, {}, "", answer, error, 1u << 20) || answer.status != 200)
            LOG_WARN("notice: its picture ({}) couldn't be downloaded: {}", imageUrl, error.empty() ? "status " + std::to_string(answer.status) : error);
        else if (!Image_Decode(answer.body.data(), answer.body.size(), n.imageW, n.imageH, n.image))
            LOG_WARN("notice: its picture ({}) couldn't be read", imageUrl);
        Push(std::move(n));
    }).detach();
#endif
}

bool Notice_Take(Notice& out)
{
    std::lock_guard lk(s_lock);
    if (s_queue.empty()) return false;
    out = std::move(s_queue.front());
    s_queue.pop_front();
    return true;
}
