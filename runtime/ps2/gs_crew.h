// SPDX-License-Identifier: GPL-3.0-or-later
// Written for RecompArch.
// A part of gs.cpp, which includes it behind gs_rows.h: drawing over several threads.
//
// WHAT THIS IS, IN PLAIN WORDS
// A picture is made of thousands of shapes, and each may lie on top of the ones before, so they can't simply be shared out. But what happens in one line of
// the picture has nothing to do with the other lines. So shapes are collected with everything they need, the picture is cut into bands of 16 lines, and
// each thread takes a band and draws what every shape has in it, in the order they came. The memory ends up the same to the bit, however many threads there are.
// Shapes are handed over in batches. A band's part of a batch waits only for the same band's part of the one before, not for the whole of it.
//
// Meanwhile the program goes on. That is only right as long as nobody looks at what isn't drawn yet, or changes what is still to be read: for each of the
// memory's 512 pages it is written down whether somebody waiting draws there (and as which picture) or reads there. A shape or a transfer that doesn't
// fit in waits until all is drawn (Finish).
constexpr int BAND = 16, BANDS = 2048 / BAND;
struct Batch
{
    std::vector<Job> jobs;
    std::vector<uint32_t> band[BANDS]; // which jobs have lines there
    std::vector<int> used;             // the bands with something in them
    std::deque<std::array<uint32_t, 256>> tables;
    uint64_t pixels = 0;               // about how many
    size_t left = 0;                   // bands that aren't drawn yet (under the crew's lock)
    void Clear()
    {
        jobs.clear(), tables.clear(), pixels = 0, left = 0;
        for (const int b : used)
            band[b].clear();
        used.clear();
    }
};
} // namespace
class Crew
{
public:
    explicit Crew(int helpers)
    {
        for (int n = 0; n < helpers; n++)
        {
            try { threads_.emplace_back([this] { Help(); }); }
            catch (const std::system_error&) { break; } // the PC gives no more: fewer do it as well
        }
    }
    ~Crew()
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            end_ = true;
        }
        wake_.notify_all();
        for (std::thread& t : threads_)
            t.join();
    }
    Crew(const Crew&) = delete;
    Crew& operator=(const Crew&) = delete;

    // Takes a shape's rows from y0 to y1 (not any more). It is drawn later, but as if it were drawn now.
    void Add(Machine& m, Job& j, int32_t y0, int32_t y1, uint64_t pixels)
    {
        if (!Fits(j))
        {
            Finish(m);
            if (!Fits(j)) // (its picture goes round in the memory: lines aren't apart)
            {
                Drawn d{m.memory.data()};
                Rows(d, j, y0, y1), m.pixels += d.pixels;
                return;
            }
        }
        Mark(j);
        Batch& b = *now_;
        if (j.s.texture.by_table && j.s.a.texture)
        {
            const uint32_t* const from = j.s.texture.colors;
            if (b.tables.empty() || table_for_[0] != m.colors_for[0] || table_for_[1] != m.colors_for[1])
            {
                std::copy_n(from, 256, b.tables.emplace_back().begin());
                table_for_[0] = m.colors_for[0], table_for_[1] = m.colors_for[1];
            }
            j.s.texture.colors = b.tables.back().data();
        }
        for (int n = y0 / BAND; n <= (y1 - 1) / BAND; n++)
        {
            if (b.band[n].empty())
                b.used.push_back(n);
            b.band[n].push_back((uint32_t)b.jobs.size());
        }
        j.r_from = y0, j.r_to = y1;
        b.jobs.push_back(j);
        if ((b.pixels += pixels + 50) > ENOUGH)
            Hand(m);
    }
    void Finish(Machine& m) // everything that was asked for is drawn
    {
        if (!busy_ && now_->jobs.empty())
            return;
        std::unique_lock<std::mutex> lock(mutex_);
        if (!now_->jobs.empty())
            Queue(lock);
        while (!queue_.empty()) // (this thread draws too)
            if (!Take(lock, drawn_))
                done_.wait(lock);
        lock.unlock();
        m.pixels += drawn_.pixels + others_, drawn_.pixels = others_ = 0;
        busy_ = false;
        std::fill(std::begin(owner_), std::end(owner_), (uint8_t)0), pictures_.clear();
        changes_++;
    }
    // Before somebody else reads or writes these pages: true, nobody who waits has to do with them.
    bool Free(uint32_t from, uint32_t count, bool to_write) const
    {
        if (count >= 512)
            return !busy_ && now_->jobs.empty();
        for (uint32_t n = 0; n < count; n++)
            if (const uint8_t o = owner_[(from + n) & 511]; to_write ? o != 0 : o != 0 && o != READ)
                return false;
        return true;
    }
    // The same for the pages a transfer goes to. It comes in many parts, and is only looked at again when something has changed.
    bool FreeForTransfer(const Machine& m, uint32_t base, uint32_t width, uint32_t page_x, uint32_t page_y, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
    {
        if (asked_ == changes_ && !std::memcmp(transfer_, m.transfer, sizeof transfer_))
            return true;
        const uint32_t pages = width >> (page_x - 6), first = y >> page_y;
        const bool free = x + w <= 2048 && y + h <= 2048 && Free(base / 32 + first * pages, ((y + h - 1) >> page_y) * pages + ((x + w - 1) >> page_x) + 2 - first * pages, true);
        asked_ = free ? changes_ : 0, std::memcpy(transfer_, m.transfer, sizeof transfer_);
        return free;
    }
    void Memory(uint8_t* memory) // where it lies from now on
    {
        std::lock_guard<std::mutex> lock(mutex_);
        drawn_.memory = memory;
    }

private:
    static constexpr uint64_t ENOUGH = 60000;  // pixels: then the others can begin
    static constexpr uint8_t READ = 255;
    struct Picture { const Pages::Kind* kind; uint32_t base, pages; };

    static bool Plain(const Lines& l, const Job& j, uint32_t count) // do different lines always lie in different words?
    {
        return count <= 512 && ((uint32_t)(j.r.x1 - 1) >> l.kind->page_x) < l.pages;
    }
    int PictureOf(const Lines& l) const
    {
        for (size_t n = 0; n < pictures_.size(); n++)
            if (pictures_[n].kind == l.kind && pictures_[n].base == l.base && pictures_[n].pages == l.pages)
                return (int)n + 1;
        return 0;
    }
    bool Mine(uint32_t from, uint32_t count, int picture) const
    {
        for (uint32_t n = 0; n < count; n++)
            if (const uint8_t o = owner_[(from + n) & 511]; o && o != picture)
                return false;
        return true;
    }
    bool Fits(const Job& j) const
    {
        const Shape& s = j.s;
        if (!Plain(s.frame, j, s.count) || (s.a.z() && !Plain(s.depth, j, s.z_count)) || pictures_.size() > 200)
            return false;
        return Mine(s.from, s.count, PictureOf(s.frame)) && (!s.a.z() || Mine(s.z_from, s.z_count, PictureOf(s.depth))) && (!s.a.texture || Free(s.t_from, s.t_count, false));
    }
    void Mark(const Job& j)
    {
        const Shape& s = j.s;
        const auto picture = [&](const Lines& l, uint32_t from, uint32_t count) {
            int p = PictureOf(l);
            if (!p)
                pictures_.push_back({l.kind, l.base, l.pages}), p = (int)pictures_.size();
            for (uint32_t n = 0; n < count; n++)
                if (uint8_t& o = owner_[(from + n) & 511]; o != p)
                    o = (uint8_t)p, changes_++;
        };
        picture(s.frame, s.from, s.count);
        if (s.a.z())
            picture(s.depth, s.z_from, s.z_count);
        if (s.a.texture)
            for (uint32_t n = 0; n < std::min(s.t_count, 512u); n++)
                if (uint8_t& o = owner_[(s.t_from + n) & 511]; o != READ)
                    o = READ, changes_++;
    }
    void Hand(Machine& m)
    {
        if (threads_.empty())
            return Finish(m);
        std::unique_lock<std::mutex> lock(mutex_);
        while (queue_.size() >= 8) // (the program is far ahead)
            if (!Take(lock, drawn_))
                done_.wait(lock);
        Queue(lock);
        lock.unlock();
        wake_.notify_all();
    }
    void Queue(std::unique_lock<std::mutex>&)
    {
        now_->left = now_->used.size();
        for (const int b : now_->used)
            if (waits_[b].push_back(now_.get()); waits_[b].size() == 1)
                ready_.push_back(b);
        queue_.push_back(std::move(now_)), busy_ = true;
        if (spare_.empty())
            now_ = std::make_unique<Batch>();
        else
            now_ = std::move(spare_.back()), spare_.pop_back();
    }
    bool Take(std::unique_lock<std::mutex>& lock, Drawn& d) // draws a band's part of one batch; false: there is none that could be drawn now
    {
        if (ready_.empty())
            return false;
        const int band = ready_.front();
        ready_.pop_front();
        Batch& b = *waits_[band].front();
        lock.unlock();
        for (const uint32_t n : b.band[band])
        {
            const Job& j = b.jobs[n];
            Rows(d, j, std::max(j.r_from, band * BAND), std::min(j.r_to, (band + 1) * BAND));
        }
        lock.lock();
        waits_[band].pop_front(); // (until here nobody else took this band)
        if (!waits_[band].empty())
            ready_.push_front(band), wake_.notify_one();
        if (!--b.left)
        {
            b.Clear();
            const auto at = std::find_if(queue_.begin(), queue_.end(), [&](const auto& q) { return q.get() == &b; });
            spare_.push_back(std::move(*at)), queue_.erase(at);
            done_.notify_all();
        }
        return true;
    }
    void Help()
    {
        std::unique_lock<std::mutex> lock(mutex_);
        Drawn d{};
        while (!end_)
        {
            d.memory = drawn_.memory;
            if (Take(lock, d))
                others_ += std::exchange(d.pixels, 0);
            else
                wake_.wait(lock, [this] { return end_ || !ready_.empty(); });
        }
    }

    // The program's side only
    std::unique_ptr<Batch> now_ = std::make_unique<Batch>();
    uint8_t owner_[512]{};         // 0 nobody, READ, or the number of a picture that is drawn
    std::vector<Picture> pictures_;
    uint64_t changes_ = 1, table_for_[2]{~0ull, ~0ull};
    uint64_t asked_ = 0, transfer_[3]{};
    bool busy_ = false;            // something was handed over since the last Finish
    Drawn drawn_{};
    // Under the lock
    std::mutex mutex_;
    std::condition_variable wake_, done_;
    std::deque<std::unique_ptr<Batch>> queue_; // not drawn yet
    std::deque<Batch*> waits_[BANDS];          // of these, each band's, oldest first
    std::deque<int> ready_;                    // bands whose oldest part nobody has taken
    std::vector<std::unique_ptr<Batch>> spare_;
    uint64_t others_ = 0;
    bool end_ = false;
    std::vector<std::thread> threads_;
};
namespace
{
