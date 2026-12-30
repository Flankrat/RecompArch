// SPDX-License-Identifier: GPL-3.0-or-later
// Written for RecompArch.
// A part of gs.cpp: the graphics chip on a thread of its own.
//
// WHAT THIS IS, IN PLAIN WORDS
// Reading the packets, working out the corners and preparing each shape takes its time too, before anybody draws. The program needn't wait for it: it
// writes the packets down here and goes on, and a second thread does with them what the chip does, in the same order. (gs_crew.h then shares the drawing
// itself out.)
//
// The program may only not see a difference. What a packet can tell it at once (SIGNAL, FINISH, LABEL, pixels for the main processor) is found before
// (Follow in gs.cpp); then it waits until everything before is done and does this packet itself. The same when it looks at the chip's memory or
// registers (Finish). So whatever the program reads of the chip's state is only written while nobody else is at work.
class Behind
{
public:
    Behind() : thread_([this] { Work(); }) {}
    ~Behind()
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            end_ = true;
        }
        wake_.notify_all();
        thread_.join();
    }
    Behind(const Behind&) = delete;
    Behind& operator=(const Behind&) = delete;

    void Add(Machine& m, const Path& from, const uint8_t* data, size_t size) // `from`: where the way is before
    {
        if (!size)
            return;
        now_.bytes.insert(now_.bytes.end(), data, data + size);
        now_.parts.push_back({from, size});
        if (now_.bytes.size() >= (idle_.load(std::memory_order_relaxed) ? SOME : MUCH))
            Hand(m);
    }
    void NextPicture(Machine& m) // the limit of the work counts anew from here on
    {
        now_.parts.push_back({{}, 0});
        Hand(m);
    }
    void Wait(Machine& m) // everything is done, but for the crew's drawing
    {
        if (!now_.parts.empty())
            Hand(m);
        if (!handed_)
            return;
        std::unique_lock<std::mutex> lock(mutex_);
        done_.wait(lock, [this] { return queue_.empty() && !working_; });
        handed_ = false;
    }

private:
    static constexpr size_t SOME = 16 << 10, MUCH = 64 << 10, MOST = 64; // bytes, bytes, loads that wait
    struct Part { Path from; size_t size; }; // (size 0: the next picture)
    struct Load { std::vector<uint8_t> bytes; std::vector<Part> parts; };
    void Hand(Machine& m)
    {
        std::unique_lock<std::mutex> lock(mutex_);
        done_.wait(lock, [this] { return queue_.size() < MOST; });
        machine_ = &m;
        queue_.push_back(std::move(now_)), handed_ = true;
        now_ = {};
        if (!spare_.empty())
            now_ = std::move(spare_.back()), spare_.pop_back();
        lock.unlock();
        wake_.notify_one();
    }
    void Work()
    {
        std::unique_lock<std::mutex> lock(mutex_);
        for (;;)
        {
            idle_ = queue_.empty();
            wake_.wait(lock, [this] { return end_ || !queue_.empty(); });
            if (queue_.empty())
                return;
            idle_ = false;
            Load l = std::move(queue_.front());
            queue_.pop_front(), working_ = true;
            Machine& m = *machine_;
            lock.unlock();
            const uint8_t* at = l.bytes.data();
            for (Part& p : l.parts)
            {
                if (!p.size)
                    m.work = 0;
                for (size_t used = 0; used < p.size;)
                    used += Take(m, p.from, at + used, p.size - used);
                at += p.size;
            }
            l.bytes.clear(), l.parts.clear();
            lock.lock();
            spare_.push_back(std::move(l)), working_ = false;
            done_.notify_all();
        }
    }

    // The program's side only
    Load now_;
    bool handed_ = false; // something since the last Wait
    std::atomic<bool> idle_{true};
    // Under the lock
    std::mutex mutex_;
    std::condition_variable wake_, done_;
    std::deque<Load> queue_;
    std::vector<Load> spare_;
    Machine* machine_ = nullptr;
    bool working_ = false, end_ = false;
    std::thread thread_; // the last one: it begins when everything above is there
};
