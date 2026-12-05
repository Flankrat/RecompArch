// In-game notices (notices.h).
#include "notices.h"
#include "log.h"

#include <deque>
#include <mutex>

#ifdef __ANDROID__
void Android_Notice(const std::string& title, const std::string& text);   // platform/android/jni.cpp
#endif

namespace
{
std::mutex s_lock;
std::deque<Notice> s_queue;
}   // namespace

void Notice_Post(NoticeKind kind, const std::string& title, const std::string& text)
{
    LOG_INFO("notice: {}: {}", title, text);
#ifdef __ANDROID__
    Android_Notice(title, text);   // (a toast over the game; no overlay of ours there)
#else
    std::lock_guard lk(s_lock);
    s_queue.push_back({ kind, title, text });
    while (s_queue.size() > 16) s_queue.pop_front();   // (nobody showing them: the oldest go)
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
