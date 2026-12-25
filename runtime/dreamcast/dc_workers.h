// SPDX-License-Identifier: GPL-3.0-or-later
// dc_workers.h: a few threads that share out one piece of work at a time (the drawing of a picture, dc_draw.cpp). They belong to a
// machine and end with it, so none is left when the console's library is unloaded.
#pragma once
#include <algorithm>
#include <condition_variable>
#include <exception>
#include <functional>
#include <mutex>
#include <system_error>
#include <thread>
#include <vector>

class DcWorkers
{
public:
    explicit DcWorkers(int helpers)
    {
        for (int i = 0; i < helpers; i++)
        {
            try { threads_.emplace_back([this] { Help(); }); }
            catch (const std::system_error&) { break; }     // the PC gives no more: fewer do it as well
        }
    }
    ~DcWorkers()
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            end_ = true;
        }
        wake_.notify_all();
        for (std::thread& t : threads_) t.join();
    }
    DcWorkers(const DcWorkers&) = delete;
    DcWorkers& operator=(const DcWorkers&) = delete;

    int Threads() const { return int(threads_.size()) + 1; }        // with the one that calls Run
    // One less than the PC can run at once (the program's window and sound want one too), and never more than seven
    static int Helpers() { return std::clamp(int(std::thread::hardware_concurrency()) - 2, 0, 7); }

    // work(0) to work(count - 1), each once, in any order and at the same time; back when all are done. What one of them throws is
    // thrown here, after the others have ended.
    void Run(int count, const std::function<void(int)>& work)
    {
        std::unique_lock<std::mutex> lock(mutex_);
        work_ = &work, count_ = count, next_ = 0, left_ = count, failed_ = nullptr;
        if (count > 1) wake_.notify_all();
        Take(lock);
        done_.wait(lock, [this] { return left_ == 0; });
        work_ = nullptr;
        if (failed_) std::rethrow_exception(failed_);
    }

private:
    void Take(std::unique_lock<std::mutex>& lock)
    {
        while (work_ && next_ < count_)
        {
            const int i = next_++;
            const std::function<void(int)>& work = *work_;
            lock.unlock();
            std::exception_ptr failed;
            try { work(i); }
            catch (...) { failed = std::current_exception(); }
            lock.lock();
            if (failed && !failed_) failed_ = failed;
            if (--left_ == 0) done_.notify_one();
        }
    }
    void Help()
    {
        std::unique_lock<std::mutex> lock(mutex_);
        while (!end_)
        {
            Take(lock);
            wake_.wait(lock, [this] { return end_ || (work_ && next_ < count_); });
        }
    }

    std::mutex mutex_;
    std::condition_variable wake_, done_;
    std::vector<std::thread> threads_;
    const std::function<void(int)>* work_ = nullptr;
    int count_ = 0, next_ = 0, left_ = 0;
    std::exception_ptr failed_;
    bool end_ = false;
};
