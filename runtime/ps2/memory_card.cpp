// SPDX-License-Identifier: GPL-3.0-or-later
//
// See memory_card.h. The card's layout follows Ross Ridge's description and his program mymc (public domain).
#include "memory_card.h"
#include "platform/save_file.h"

#include <algorithm>
#include <bit>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>

namespace fs = std::filesystem;
namespace ps2
{
namespace
{
constexpr uint32_t PAGE = 512, RAW_PAGE = 528, CLUSTER = 1024, WORDS = 256, ENTRY = 512, NAME = 31;
constexpr uint32_t TAKEN = 0x80000000, END = 0xFFFFFFFF, STANDARD = 8192;
constexpr char MAGIC[] = "Sony PS2 Memory Card Format "; // (what a reader recognizes a card by: 28 letters)
constexpr uint32_t S_VERSION = 0x1C, S_PAGE = 0x28, S_CLUSTERS = 0x30, S_FIRST = 0x34, S_COUNT = 0x38, S_ROOT = 0x3C, S_BACKUP = 0x40, S_JOURNAL = 0x44,
                   S_TABLES = 0x50, S_BAD = 0xD0, S_TYPE = 0x150;
constexpr uint32_t E_MODE = 0, E_LENGTH = 4, E_CREATED = 8, E_FIRST = 16, E_INDEX = 20, E_MODIFIED = 24, E_ATTR = 32, E_NAME = 64;
constexpr uint16_t FOLDER_MODE = 0x8427, FILE_MODE = 0x8417, PARENT_MODE = 0xA426;

template <class T> T At(const uint8_t* p, uint32_t at)
{
    T v;
    std::memcpy(&v, p + at, sizeof v);
    return v;
}
template <class T> void To(uint8_t* p, uint32_t at, T v) { std::memcpy(p + at, &v, sizeof v); }
std::string Whole(const std::vector<std::string>& parts)
{
    std::string s;
    for (const std::string& p : parts)
        s += '/' + p;
    return s;
}

// The check bytes of 128 bytes: which columns and which lines have an odd number of ones. One wrong bit can be found with them.
constexpr auto COLUMNS = [] {
    std::array<uint8_t, 256> t{};
    constexpr uint8_t masks[] = {0x55, 0x33, 0x0F, 0, 0xAA, 0xCC, 0xF0, 0xFF}; // (the last: is the whole byte odd?)
    for (uint32_t v = 0; v < 256; v++)
        for (uint32_t k = 0; k < 8; k++)
            t[v] |= (uint8_t)((std::popcount((uint8_t)(v & masks[k])) & 1) << k);
    return t;
}();
void CheckBytes(const uint8_t* data, uint8_t* out)
{
    uint8_t columns = 0x77, even = 0x7F, odd = 0x7F;
    for (uint32_t n = 0; n < 128; n++)
    {
        const uint8_t v = COLUMNS[data[n]];
        columns ^= v & 0x7F;
        if (v & 0x80)
            even ^= (uint8_t)(~n & 0x7F), odd ^= (uint8_t)n;
    }
    out[0] = columns, out[1] = even, out[2] = odd;
}
bool Fits(const char* pattern, const char* name) // * and ?
{
    const char *star = nullptr, *back = nullptr;
    while (*name)
        if (*pattern == '*')
            star = pattern++, back = name;
        else if (*pattern == '?' || *pattern == *name)
            pattern++, name++;
        else if (star)
            pattern = star + 1, name = ++back;
        else
            return false;
    while (*pattern == '*')
        pattern++;
    return !*pattern;
}
std::string NameOf(const uint8_t* raw)
{
    const char* p = (const char*)raw + E_NAME;
    return std::string(p, strnlen(p, 32));
}
bool GoodName(const std::string& s)
{
    return !s.empty() && std::none_of(s.begin(), s.end(), [](char c) { return (uint8_t)c < 32 || c == '*' || c == '?' || c == '/'; });
}
} // namespace

// --- pages ---
void MemoryCard::Get(uint32_t cluster, uint32_t offset, void* out, uint32_t size) const
{
    uint8_t* to = (uint8_t*)out;
    while (size)
    {
        const uint32_t page = cluster * 2 + offset / PAGE, at = offset % PAGE, n = std::min(size, PAGE - at);
        std::memcpy(to, &image_[(size_t)page * RAW_PAGE + at], n);
        to += n, offset += n, size -= n;
    }
}
void MemoryCard::PutPage(uint32_t page, uint32_t offset, const void* in, uint32_t size)
{
    uint8_t* p = &image_[(size_t)page * RAW_PAGE];
    before_.try_emplace(page, p, p + RAW_PAGE);
    untouched_ = 0;
    std::memcpy(p + offset, in, size);
    std::memset(p + PAGE, 0, RAW_PAGE - PAGE);
    for (uint32_t k = 0; k < 4; k++)
        CheckBytes(p + k * 128, p + PAGE + k * 3);
}
void MemoryCard::Put(uint32_t cluster, uint32_t offset, const void* in, uint32_t size)
{
    const uint8_t* from = (const uint8_t*)in;
    while (size)
    {
        const uint32_t at = offset % PAGE, n = std::min(size, PAGE - at);
        PutPage(cluster * 2 + offset / PAGE, at, from, n);
        from += n, offset += n, size -= n;
    }
}

// --- the card itself ---
bool MemoryCard::ReadTables(std::string& why)
{
    count_ = used_ = limit_ = first_ = 0;
    next_.clear(), table_at_.clear();
    const uint8_t* s = image_.data();
    if (std::memcmp(s, MAGIC, sizeof MAGIC - 1))
    {
        // Never formatted: nothing but ones or nothing but zeros at its start. Anything else isn't a card.
        const bool blank = std::all_of(s, s + PAGE, [&](uint8_t b) { return b == s[0]; }) && (s[0] == 0 || s[0] == 0xFF);
        why = "it holds no memory card";
        return blank;
    }
    const uint32_t first = At<uint32_t>(s, S_FIRST), journal = At<uint32_t>(s, S_JOURNAL), blocks = clusters_ / 8;
    why = "its description is broken";
    if (At<uint16_t>(s, S_PAGE) != PAGE || At<uint16_t>(s, S_PAGE + 2) != 2 || At<uint16_t>(s, S_PAGE + 4) != 16 || s[S_TYPE] != 2 ||
        At<uint32_t>(s, S_CLUSTERS) != clusters_ || At<uint32_t>(s, S_ROOT) || first < 3 || first >= clusters_ || journal >= blocks ||
        At<uint32_t>(s, S_BACKUP) >= blocks || journal * 8 <= first)
        return false;
    // A write that a console's driver (or an emulated one) didn't finish: the block is still in the backup.
    uint8_t* const j = &image_[(size_t)journal * 16 * RAW_PAGE];
    if (const uint32_t block = At<uint32_t>(j, 0); block && block < blocks)
    {
        const uint32_t backup = At<uint32_t>(s, S_BACKUP);
        for (uint32_t p = 0; p < 16; p++)
        {
            const std::vector<uint8_t> page(&image_[(size_t)(backup * 16 + p) * RAW_PAGE], &image_[(size_t)(backup * 16 + p) * RAW_PAGE] + PAGE);
            PutPage(block * 16 + p, 0, page.data(), PAGE);
        }
        PutPage(journal * 16, 0, std::vector<uint8_t>(PAGE).data(), PAGE);
    }
    // How many pieces files can lie in. The console's driver never gives out the odd ones above a full thousand.
    const uint32_t count = std::min(std::min(At<uint32_t>(s, S_COUNT), journal * 8 - first), 32 * WORDS * WORDS);
    if (!count)
        return false;
    next_.resize((size_t)(count + WORDS - 1) / WORDS * WORDS);
    for (uint32_t n = 0; n < next_.size(); n += WORDS)
    {
        const uint32_t list = At<uint32_t>(s, S_TABLES + n / WORDS / WORDS * 4);
        uint32_t table = 0;
        if (list && list < first)
            Get(list, n / WORDS % WORDS * 4, &table, 4);
        if (!table || table >= first)
            return false;
        table_at_.push_back(table);
        Get(table, 0, &next_[n], CLUSTER);
    }
    bad_.assign(blocks, 0);
    for (uint32_t k = 0; k < 32; k++)
        if (const uint32_t b = At<uint32_t>(s, S_BAD + k * 4); b < blocks)
            bad_[b] = 1;
    first_ = first, count_ = count;
    limit_ = count >= 1000 ? count / 1000 * 1000 : count;
    used_ = (uint32_t)std::count_if(next_.begin(), next_.begin() + count, [](uint32_t v) { return v & TAKEN; });
    uint32_t c, o;
    const Raw root = EntryAt(0, 0, c, o);
    if (!(next_[0] & TAKEN) || !(At<uint16_t>(root.b, E_MODE) & M_FOLDER) || At<uint32_t>(root.b, E_LENGTH) < 2)
        return count_ = 0, false;
    why.clear();
    return true;
}
void MemoryCard::Build(uint32_t clusters)
{
    const std::vector<uint8_t> empty(PAGE);
    for (uint32_t p = 0; p < clusters * 2; p++)
        PutPage(p, 0, empty.data(), PAGE);
    const uint32_t blocks = clusters / 8, lists_at = 8;
    const uint32_t tables = (clusters - lists_at - 2 + WORDS - 1) / WORDS, lists = (tables + WORDS - 1) / WORDS, first = lists_at + lists + tables,
                   count = (blocks - 2) * 8 - first;
    uint8_t s[PAGE]{};
    std::memcpy(s, MAGIC, sizeof MAGIC - 1);
    std::memcpy(s + S_VERSION, "1.2.0.0", 7);
    To<uint16_t>(s, S_PAGE, PAGE), To<uint16_t>(s, S_PAGE + 2, 2), To<uint16_t>(s, S_PAGE + 4, 16), To<uint16_t>(s, S_PAGE + 6, 0xFF00);
    To(s, S_CLUSTERS, clusters), To(s, S_FIRST, first), To(s, S_COUNT, count), To(s, S_BACKUP, blocks - 1), To(s, S_JOURNAL, blocks - 2);
    for (uint32_t k = 0; k < lists; k++)
        To(s, S_TABLES + k * 4, lists_at + k);
    std::memset(s + S_BAD, 0xFF, 32 * 4);
    s[S_TYPE] = 2, s[S_TYPE + 1] = 0x52;
    PutPage(0, 0, s, PAGE);
    for (uint32_t k = 0; k < lists * WORDS; k++)
    {
        const uint32_t v = k < tables ? lists_at + lists + k : END;
        Put(lists_at + k / WORDS, k % WORDS * 4, &v, 4);
    }
    std::vector<uint32_t> table(WORDS);
    for (uint32_t t = 0; t < tables; t++)
    {
        for (uint32_t k = 0; k < WORDS; k++)
            table[k] = t * WORDS + k == 0 || t * WORDS + k >= count ? END : ~TAKEN;
        Put(lists_at + lists + t, 0, table.data(), CLUSTER);
    }
    const Time now = Now();
    for (uint32_t k = 0; k < 2; k++) // the root: itself and "..", which leads nowhere
    {
        Raw r{};
        To<uint16_t>(r.b, E_MODE, k ? PARENT_MODE : FOLDER_MODE);
        To<uint32_t>(r.b, E_LENGTH, k ? 0 : 2);
        To(r.b, E_CREATED, now), To(r.b, E_MODIFIED, now);
        std::memcpy(r.b + E_NAME, "..", 1 + k);
        Put(first, k * ENTRY, r.b, ENTRY);
    }
}

bool MemoryCard::Insert(const fs::path& file, std::string& why)
{
    Eject();
    const struct Still // (building or mending the card here is nothing a program did)
    {
        int& n;
        ~Still() { n = 60; }
    } still{untouched_};
    std::error_code ec;
    file_ = fs::weakly_canonical(file, ec); // (a link stays a link: what it points to is replaced)
    if (ec)
        file_ = file;
    why.clear(), problem.clear(), note.clear(), kept = false, ending = false;
    folder_.clear(), search_ = {}, before_.clear(), waited_ = 0, owed_.clear(), closed_ = false;
    std::fill(std::begin(files_), std::end(files_), File{});
    const auto read = [&](const fs::path& from) {
        const uintmax_t size = fs::file_size(from, ec);
        if (ec)
            return why = "it can't be read", false;
        clusters_ = 0;
        for (uint32_t c = STANDARD; c <= STANDARD * 8; c *= 2) // 8 to 64 MB
            if (size == (uintmax_t)c * 2 * RAW_PAGE)
                clusters_ = c;
        if (!clusters_)
            return why = "it hasn't the size of a memory card with check bytes", false;
        const bool all = SaveFile_Read(from, image_) && image_.size() == size; // (tried again for a second while somebody holds it)
        if (!all)
            why = "it can't be read";
        return all && ReadTables(why);
    };
    // A card that couldn't take the old one's place the last time
    fs::path instead;
    for (const SaveFileFound& f : SaveFile_Recover(file_))
        if (f.state == SaveFileFound::Restored)
            note = "The memory card's last save could not be put in its place the last time. That is done now; nothing is lost.";
        else if (f.state == SaveFileFound::Waiting)
            note = "Another program still has the memory card's file open. The newer card beside it is used until that ends.", instead = f.file;
        else
            note = "The memory card's file was changed by somebody else since the last save couldn't be put in its place. The changed one is used; the other lies beside it as " +
                   f.file.filename().string() + ".";
    fs::path left_over = file_;
    left_over += ".new";
    const auto status = fs::status(file_, ec);
    if (status.type() == fs::file_type::not_found)
    {
        if (fs::exists(left_over, ec) && read(left_over) && count_)
        {
            // The program was ended between two steps on a disk that can't replace a file at once. Whole? Then this is the card.
            bool whole = true;
            for (size_t p = 0; p < image_.size() && whole; p += RAW_PAGE)
                for (uint32_t k = 0; k < 4 && whole; k++)
                {
                    uint8_t c[3];
                    CheckBytes(&image_[p + k * 128], c);
                    whole = !std::memcmp(c, &image_[p + PAGE + k * 3], 3);
                }
            if (whole)
            {
                fs::rename(left_over, file_, ec);
                if (!ec)
                    return true;
            }
        }
        why.clear(), before_.clear();
        clusters_ = STANDARD;
        image_.assign((size_t)clusters_ * 2 * RAW_PAGE, 0);
        Build(clusters_);
        before_.clear(); // (an empty card isn't worth a file)
        return ReadTables(why);
    }
    if (status.type() != fs::file_type::regular || !read(instead.empty() ? file_ : instead))
    {
        if (why.empty())
            why = "it isn't a file";
        image_.clear(), before_.clear(), count_ = 0;
        return false;
    }
    return true;
}
bool MemoryCard::Eject(bool cut, int wait_ms)
{
    const bool half = Unfinished() && (!owed_.empty() || untouched_ < 30);
    const bool gone = !owed_.empty() && (cut || !closed_); // an old save was deleted, and the new one isn't there
    dropped = Present() && !before_.empty() && (half || gone || (cut && !closed_ && !Unfinished()));
    const bool ok = !Present() || before_.empty() || dropped || (WriteFile(wait_ms) == OK && problem.empty());
    image_.clear(), before_.clear(), count_ = 0, owed_.clear(), closed_ = false;
    std::fill(std::begin(files_), std::end(files_), File{});
    return ok;
}

bool MemoryCard::Unfinished() const
{
    return std::any_of(std::begin(files_), std::end(files_), [](const File& f) { return f.used && f.changed; });
}
void MemoryCard::Paid(const std::string& path) { std::erase(owed_, path); }

// --- pieces ---
void MemoryCard::SetNext(uint32_t cluster, uint32_t v)
{
    next_[cluster] = v;
    Put(table_at_[cluster / WORDS], cluster % WORDS * 4, &v, 4);
}
std::vector<uint32_t> MemoryCard::Chain(uint32_t first) const
{
    std::vector<uint32_t> v;
    while (first < count_ && (next_[first] & TAKEN) && v.size() < count_) // (a broken card may go round in circles)
    {
        v.push_back(first);
        if (next_[first] == END)
            break;
        first = next_[first] & ~TAKEN;
        if (!first) // a broken link into piece 0, the root's: the chain ends here (it never belongs to anything but the root)
            break;
    }
    return v;
}
uint32_t MemoryCard::Take()
{
    if (used_ < limit_)
        for (uint32_t c = 0; c < count_; c++)
            if (!(next_[c] & TAKEN) && !bad_[(first_ + c) / 8])
            {
                SetNext(c, END);
                used_++;
                const uint8_t zero[CLUSTER]{};
                Put(first_ + c, 0, zero, CLUSTER);
                return c;
            }
    return END;
}
void MemoryCard::Release(uint32_t first)
{
    if (!first) // piece 0 is the root's: an entry that names it is broken, and it is never given back (the card would be lost)
        return;
    for (const uint32_t c : Chain(first))
        if (next_[c] & TAKEN) // (a chain that goes round in circles names a piece more than once)
            SetNext(c, next_[c] & ~TAKEN), used_--;
}
uint32_t MemoryCard::Free() const { return limit_ > used_ ? limit_ - used_ : 0; }

// --- folders ---
MemoryCard::Raw MemoryCard::EntryAt(uint32_t in, uint32_t index, uint32_t& cluster, uint32_t& offset) const
{
    Raw r{};
    cluster = in, offset = index % 2 * ENTRY;
    for (uint32_t n = 0; n < index / 2 && cluster < count_; n++)
        cluster = next_[cluster] == END || !(next_[cluster] & TAKEN) ? END : next_[cluster] & ~TAKEN;
    if (cluster < count_)
        Get(first_ + cluster, offset, r.b, ENTRY);
    return r;
}
bool MemoryCard::ReadEntry(const Dir& d, const std::vector<uint32_t>& chain, uint32_t index, Raw& out) const
{
    if (index >= d.length || index / 2 >= chain.size())
        return false;
    Get(first_ + chain[index / 2], index % 2 * ENTRY, out.b, ENTRY);
    return true;
}
void MemoryCard::WriteEntry(uint32_t in, uint32_t index, const Raw& r)
{
    uint32_t cluster, offset;
    EntryAt(in, index, cluster, offset);
    if (cluster < count_)
        Put(first_ + cluster, offset, r.b, ENTRY);
}
MemoryCard::Dir MemoryCard::Root() const
{
    uint32_t c, o;
    return {0, At<uint32_t>(EntryAt(0, 0, c, o).b, E_LENGTH), 0, 0};
}
std::vector<std::string> MemoryCard::Parts(const std::string& path) const
{
    std::vector<std::string> v;
    if (path.empty() || path[0] != '/')
        v = folder_;
    for (size_t at = 0; at <= path.size();)
    {
        const size_t end = std::min(path.find('/', at), path.size());
        const std::string part = path.substr(at, end - at);
        at = end + 1;
        if (part == "..")
        {
            if (!v.empty())
                v.pop_back();
        }
        else if (!part.empty() && part != ".")
            v.push_back(part.substr(0, NAME));
    }
    return v;
}
int32_t MemoryCard::FindIn(const Dir& d, const std::string& name, uint32_t& index, Raw& out) const
{
    const std::vector<uint32_t> chain = Chain(d.first);
    for (index = 2; ReadEntry(d, chain, index, out); index++)
        if ((At<uint16_t>(out.b, E_MODE) & M_EXISTS) && NameOf(out.b).substr(0, NAME) == name)
            return OK;
    return NO_ENTRY;
}
int32_t MemoryCard::Walk(const std::vector<std::string>& parts, Dir& out) const
{
    out = Root();
    for (const std::string& name : parts)
    {
        Raw r;
        uint32_t index;
        if (FindIn(out, name, index, r) != OK || !(At<uint16_t>(r.b, E_MODE) & M_FOLDER))
            return NO_ENTRY;
        out = {At<uint32_t>(r.b, E_FIRST), At<uint32_t>(r.b, E_LENGTH), out.first, index};
    }
    return OK;
}
int32_t MemoryCard::Add(Dir& d, const std::string& name, uint16_t mode, uint32_t& index)
{
    if (!GoodName(name))
        return NO_ENTRY;
    const std::vector<uint32_t> chain = Chain(d.first);
    Raw r;
    for (index = 2; ReadEntry(d, chain, index, r) && (At<uint16_t>(r.b, E_MODE) & M_EXISTS); index++)
        ;
    if (index < d.length && index / 2 >= chain.size())
        return DENIED; // the folder is shorter than it says: broken, hands off
    const bool grow = index / 2 >= chain.size(), folder = mode & M_FOLDER;
    if (Free() < (uint32_t)grow + folder)
        return FULL;
    if (grow)
    {
        const uint32_t c = Take();
        if (c == END)
            return FULL;
        SetNext(chain.back(), c | TAKEN);
    }
    const Time now = Now();
    r = {};
    To(r.b, E_MODE, mode), To(r.b, E_CREATED, now), To(r.b, E_MODIFIED, now), To(r.b, E_FIRST, END);
    std::memcpy(r.b + E_NAME, name.data(), name.size());
    if (folder)
    {
        const uint32_t c = Take();
        if (c == END)
            return FULL;
        To(r.b, E_LENGTH, 2u), To(r.b, E_FIRST, c);
        for (uint32_t k = 0; k < 2; k++) // "." says where the folder's own entry is
        {
            Raw e{};
            To(e.b, E_MODE, FOLDER_MODE), To(e.b, E_CREATED, now), To(e.b, E_MODIFIED, now);
            if (!k)
                To(e.b, E_FIRST, d.first), To(e.b, E_INDEX, index);
            std::memcpy(e.b + E_NAME, "..", 1 + k);
            Put(first_ + c, k * ENTRY, e.b, ENTRY);
        }
    }
    WriteEntry(d.first, index, r);
    uint32_t c, o;
    Raw owner = EntryAt(d.in, d.index, c, o);
    d.length = std::max(d.length, index + 1);
    To(owner.b, E_LENGTH, d.length), To(owner.b, E_MODIFIED, now);
    WriteEntry(d.in, d.index, owner);
    return OK;
}

// --- files ---
MemoryCard::File* MemoryCard::Handle(int32_t file)
{
    return Formatted() && file >= 0 && file < MAX_FILES && files_[file].used && !files_[file].broken ? &files_[file] : nullptr;
}
bool MemoryCard::IsOpen(uint32_t in, uint32_t index) const
{
    return std::any_of(std::begin(files_), std::end(files_), [&](const File& f) { return f.used && !f.broken && f.in == in && f.index == index; });
}
int32_t MemoryCard::Open(const std::string& path, uint32_t flags)
{
    if (!Formatted())
        return Present() ? NO_FORMAT : NO_CARD;
    std::vector<std::string> parts = Parts(path);
    if (parts.empty())
        return NO_ENTRY;
    const std::string name = parts.back();
    const std::string full = Whole(parts);
    parts.pop_back();
    Dir d;
    if (Walk(parts, d) != OK)
        return NO_ENTRY;
    Raw r;
    uint32_t index;
    const bool there = FindIn(d, name, index, r) == OK;
    if (flags & NEW_FOLDER)
        return there ? NO_ENTRY : Add(d, name, FOLDER_MODE, index);
    const auto slot = std::find_if(std::begin(files_), std::end(files_), [](const File& f) { return !f.used; });
    if (slot == std::end(files_))
        return TOO_MANY;
    if (!there)
    {
        if (!(flags & CREATE))
            return NO_ENTRY;
        if (const int32_t v = Add(d, name, FILE_MODE, index); v != OK)
            return v;
    }
    else
    {
        const uint16_t mode = At<uint16_t>(r.b, E_MODE);
        if (mode & M_FOLDER)
            return NO_ENTRY;
        if (((flags & READ) && !(mode & M_READ)) || ((flags & WRITE) && !(mode & M_WRITE)))
            return DENIED;
        if ((flags & TRUNCATE) && (flags & WRITE))
        {
            if (At<uint32_t>(r.b, E_LENGTH))
                owed_.push_back(full);
            Release(At<uint32_t>(r.b, E_FIRST));
            To(r.b, E_FIRST, END), To(r.b, E_LENGTH, 0u);
            WriteEntry(d.first, index, r);
        }
    }
    *slot = {true, false, !there || (flags & TRUNCATE), flags, 0, d.first, index, full};
    return (int32_t)(slot - files_);
}
int32_t MemoryCard::Read(int32_t file, void* out, uint32_t size)
{
    File* f = Handle(file);
    if (!f || !(f->flags & READ))
        return DENIED;
    uint32_t c, o;
    const Raw r = EntryAt(f->in, f->index, c, o);
    const uint32_t length = At<uint32_t>(r.b, E_LENGTH);
    size = f->position < length ? std::min(size, length - f->position) : 0;
    if (size && !At<uint32_t>(r.b, E_FIRST))
        return DENIED; // a broken entry that names the root's piece
    const std::vector<uint32_t> chain = size ? Chain(At<uint32_t>(r.b, E_FIRST)) : std::vector<uint32_t>{};
    for (uint32_t done = 0; done < size;)
    {
        const uint32_t at = f->position % CLUSTER, n = std::min(size - done, CLUSTER - at), k = f->position / CLUSTER;
        if (k >= chain.size())
            return DENIED; // the file is shorter than its entry says
        Get(first_ + chain[k], at, (uint8_t*)out + done, n);
        done += n, f->position += n;
    }
    return (int32_t)size;
}
int32_t MemoryCard::Write(int32_t file, const void* in, uint32_t size)
{
    File* f = Handle(file);
    if (!f || !(f->flags & WRITE))
        return DENIED;
    if (!size)
        return 0;
    uint32_t c, o;
    Raw r = EntryAt(f->in, f->index, c, o);
    const uint32_t length = At<uint32_t>(r.b, E_LENGTH);
    const uint64_t end = (uint64_t)f->position + size;
    if (!At<uint32_t>(r.b, E_FIRST))
        return DENIED; // a broken entry that names the root's piece: writing would go into the root folder
    std::vector<uint32_t> chain = Chain(At<uint32_t>(r.b, E_FIRST));
    if (chain.size() < ((uint64_t)length + CLUSTER - 1) / CLUSTER)
        return DENIED;
    const uint64_t need = (end + CLUSTER - 1) / CLUSTER;
    if (need > chain.size() + (uint64_t)Free())
        return FULL; // nothing of it is written
    const size_t had = chain.size();
    while (chain.size() < need)
    {
        const uint32_t n = Take();
        if (n == END) // (blocks marked bad: fewer than counted)
        {
            for (size_t k = had; k < chain.size(); k++)
                SetNext(chain[k], ~TAKEN), used_--;
            if (had)
                SetNext(chain[had - 1], END);
            return FULL;
        }
        if (chain.empty())
            To(r.b, E_FIRST, n);
        else
            SetNext(chain.back(), n | TAKEN);
        chain.push_back(n);
    }
    for (uint32_t at = length; at < f->position && at / CLUSTER < had;) // a gap after the old end reads as zeros
    {
        const uint8_t zero[CLUSTER]{};
        const uint32_t n = std::min(f->position - at, CLUSTER - at % CLUSTER);
        Put(first_ + chain[at / CLUSTER], at % CLUSTER, zero, n);
        at += n;
    }
    for (uint32_t done = 0; done < size;)
    {
        const uint32_t at = f->position % CLUSTER, n = std::min(size - done, CLUSTER - at);
        Put(first_ + chain[f->position / CLUSTER], at, (const uint8_t*)in + done, n);
        done += n, f->position += n;
    }
    To(r.b, E_LENGTH, std::max(length, (uint32_t)end));
    To(r.b, E_MODIFIED, Now());
    To<uint16_t>(r.b, E_MODE, At<uint16_t>(r.b, E_MODE) & ~M_CLOSED);
    WriteEntry(f->in, f->index, r);
    f->changed = true;
    return (int32_t)size;
}
int32_t MemoryCard::Seek(int32_t file, int32_t offset, uint32_t from)
{
    File* f = Handle(file);
    if (!f || from > 2)
        return DENIED;
    uint32_t c, o;
    const int64_t base = from == 0 ? 0 : from == 1 ? f->position : At<uint32_t>(EntryAt(f->in, f->index, c, o).b, E_LENGTH);
    f->position = (uint32_t)std::clamp<int64_t>(base + offset, 0, INT32_MAX);
    return (int32_t)f->position;
}
int32_t MemoryCard::Flush(int32_t file)
{
    File* f = Handle(file);
    if (!f)
        return DENIED;
    if (!f->changed)
        return OK;
    uint32_t c, o;
    Raw r = EntryAt(f->in, f->index, c, o);
    To<uint16_t>(r.b, E_MODE, At<uint16_t>(r.b, E_MODE) | M_CLOSED);
    WriteEntry(f->in, f->index, r);
    f->changed = false;
    Paid(f->path), closed_ = true;
    return owed_.empty() ? Commit() : OK; // (another save of this program is only half replaced: HalfPicture decides)
}
int32_t MemoryCard::Close(int32_t file)
{
    if (file < 0 || file >= MAX_FILES || !files_[file].used)
        return DENIED;
    const int32_t v = Flush(file);
    files_[file] = {};
    return v;
}
int32_t MemoryCard::Delete(const std::string& path)
{
    if (!Formatted())
        return Present() ? NO_FORMAT : NO_CARD;
    std::vector<std::string> parts = Parts(path);
    if (parts.empty())
        return DENIED;
    const std::vector<std::string> whole = parts;
    const std::string name = parts.back();
    parts.pop_back();
    Dir d;
    Raw r;
    uint32_t index;
    if (Walk(parts, d) != OK || FindIn(d, name, index, r) != OK)
        return NO_ENTRY;
    const uint16_t mode = At<uint16_t>(r.b, E_MODE);
    if (!(mode & M_WRITE) || IsOpen(d.first, index))
        return DENIED;
    const uint32_t first = At<uint32_t>(r.b, E_FIRST);
    if (!(mode & M_FOLDER) && At<uint32_t>(r.b, E_LENGTH))
        owed_.push_back(Whole(whole));
    if (mode & M_FOLDER)
    {
        const Dir inner{first, At<uint32_t>(r.b, E_LENGTH), d.first, index};
        const std::vector<uint32_t> chain = Chain(first);
        Raw e;
        for (uint32_t n = 2; ReadEntry(inner, chain, n, e); n++)
            if (At<uint16_t>(e.b, E_MODE) & M_EXISTS)
                return NOT_EMPTY;
        if (!first) // (a broken entry that names the root)
            return DENIED;
        if (folder_.size() >= whole.size() && std::equal(whole.begin(), whole.end(), folder_.begin()))
            folder_ = parts;
    }
    Release(first);
    To<uint16_t>(r.b, E_MODE, mode & ~M_EXISTS);
    WriteEntry(d.first, index, r);
    return OK;
}
int32_t MemoryCard::List(const std::string& pattern, bool more, uint32_t most, std::vector<Entry>& out)
{
    out.clear();
    if (!Formatted())
        return Present() ? NO_FORMAT : NO_CARD;
    if (!more)
    {
        search_ = {};
        const size_t cut = pattern.rfind('/');
        const std::string where = cut == std::string::npos ? "" : pattern.substr(0, cut + 1);
        search_.pattern = pattern.substr(cut == std::string::npos ? 0 : cut + 1);
        if (Walk(Parts(where), search_.dir) != OK)
            return NO_ENTRY;
        search_.active = true;
    }
    if (!search_.active)
        return 0;
    const std::vector<uint32_t> chain = Chain(search_.dir.first);
    Raw r;
    while (out.size() < most && ReadEntry(search_.dir, chain, search_.next, r))
    {
        search_.next++;
        const std::string name = NameOf(r.b);
        if ((At<uint16_t>(r.b, E_MODE) & M_EXISTS) && Fits(search_.pattern.c_str(), name.c_str()))
            out.push_back({At<uint16_t>(r.b, E_MODE), At<uint32_t>(r.b, E_LENGTH), At<uint32_t>(r.b, E_ATTR), At<Time>(r.b, E_CREATED), At<Time>(r.b, E_MODIFIED), name});
    }
    return (int32_t)out.size();
}
int32_t MemoryCard::Info(const std::string& path, Entry& out)
{
    if (!Formatted())
        return Present() ? NO_FORMAT : NO_CARD;
    std::vector<std::string> parts = Parts(path);
    Dir d;
    Raw r;
    uint32_t index = 0, c, o;
    if (parts.empty())
        r = EntryAt(0, 0, c, o);
    else
    {
        const std::string name = parts.back();
        parts.pop_back();
        if (Walk(parts, d) != OK || FindIn(d, name, index, r) != OK)
            return NO_ENTRY;
    }
    out = {At<uint16_t>(r.b, E_MODE), At<uint32_t>(r.b, E_LENGTH), At<uint32_t>(r.b, E_ATTR), At<Time>(r.b, E_CREATED), At<Time>(r.b, E_MODIFIED), NameOf(r.b)};
    return OK;
}
int32_t MemoryCard::SetInfo(const std::string& path, uint32_t what, const Entry& in)
{
    if (!Formatted())
        return Present() ? NO_FORMAT : NO_CARD;
    std::vector<std::string> parts = Parts(path);
    if (parts.empty())
        return DENIED;
    const std::string name = parts.back();
    parts.pop_back();
    Dir d;
    Raw r, other;
    uint32_t index, n;
    if (Walk(parts, d) != OK || FindIn(d, name, index, r) != OK)
        return NO_ENTRY;
    if (what & C_NAME)
    {
        const std::string now = in.name.substr(0, NAME);
        if (!GoodName(now) || now == "." || now == "..")
            return NO_ENTRY;
        if (now != name && FindIn(d, now, n, other) == OK)
            return DENIED;
        std::vector<std::string> named = parts;
        named.push_back(now), Paid(Whole(named)); // (written under another name first)
        std::memset(r.b + E_NAME, 0, 32);
        std::memcpy(r.b + E_NAME, now.data(), now.size());
        const size_t deep = parts.size();
        if (folder_.size() > deep && folder_[deep] == name && std::equal(parts.begin(), parts.end(), folder_.begin()))
            folder_[deep] = now;
    }
    if (what & C_CREATED)
        To(r.b, E_CREATED, in.created);
    if (what & C_MODIFIED)
        To(r.b, E_MODIFIED, in.modified);
    if (what & C_MODE) // what it is and that it is there can't be changed
    {
        constexpr uint16_t fixed = M_FILE | M_FOLDER | M_EXISTS;
        To<uint16_t>(r.b, E_MODE, (At<uint16_t>(r.b, E_MODE) & fixed) | (in.mode & ~fixed));
        To(r.b, E_ATTR, in.attr);
    }
    WriteEntry(d.first, index, r);
    return OK;
}
int32_t MemoryCard::ChangeFolder(const std::string& path)
{
    if (!Formatted())
        return Present() ? NO_FORMAT : NO_CARD;
    const std::vector<std::string> parts = Parts(path);
    Dir d;
    if (Walk(parts, d) != OK)
        return NO_ENTRY;
    folder_ = parts;
    return OK;
}
std::string MemoryCard::Folder() const
{
    std::string s;
    for (const std::string& p : folder_)
        s += '/' + p;
    return s.empty() ? "/" : s;
}
int32_t MemoryCard::FreeEntries(const std::string& folder)
{
    if (!Formatted())
        return Present() ? NO_FORMAT : NO_CARD;
    Dir d;
    if (Walk(Parts(folder), d) != OK)
        return NO_ENTRY;
    const std::vector<uint32_t> chain = Chain(d.first);
    int32_t n = (int32_t)chain.size() * 2;
    Raw r;
    for (uint32_t k = 0; ReadEntry(d, chain, k, r); k++)
        n -= (At<uint16_t>(r.b, E_MODE) & M_EXISTS) != 0;
    return n;
}
int32_t MemoryCard::Format()
{
    if (!Present())
        return NO_CARD;
    std::string why;
    std::fill(std::begin(files_), std::end(files_), File{});
    folder_.clear(), search_ = {};
    Build(clusters_);
    ReadTables(why);
    return Commit();
}
int32_t MemoryCard::Unformat()
{
    if (!Present())
        return NO_CARD;
    std::fill(std::begin(files_), std::end(files_), File{});
    folder_.clear(), search_ = {};
    const std::vector<uint8_t> empty(PAGE);
    for (uint32_t p = 0; p < clusters_ * 2; p++)
        PutPage(p, 0, empty.data(), PAGE);
    std::string why;
    ReadTables(why);
    return Commit();
}
MemoryCard::Time MemoryCard::Now() const
{
    using namespace std::chrono;
    const sys_seconds t{seconds{(clock ? clock() : (int64_t)std::time(nullptr)) + 9 * 3600}};
    const sys_days day = floor<days>(t);
    const year_month_day date{day};
    const hh_mm_ss time{t - day};
    const int year = (int)date.year();
    return {0, (uint8_t)time.seconds().count(), (uint8_t)time.minutes().count(), (uint8_t)time.hours().count(), (uint8_t)(unsigned)date.day(),
            (uint8_t)(unsigned)date.month(), (uint8_t)year, (uint8_t)(year >> 8)};
}

// --- to the disk ---
int32_t MemoryCard::WriteFile(int wait_ms)
{
    const SaveWriting writing; // (nobody ends the program on purpose before the new card is in its place: platform/save_gate.h)
    kept = false;
    fs::path to = file_;
    to += ".new";
    std::error_code ec;
    int step = 0, error = 0;
    bool gone = false;
    const auto next = [&] {
        const Step s = before_step ? before_step(step++) : GO;
        gone = gone || s == GONE;
        if (s == FAIL)
            error = ENOSPC;
        return s == GO;
    };
    if (!file_.parent_path().empty())
        fs::create_directories(file_.parent_path(), ec);
    FILE* f = nullptr;
    errno = 0;
    if (next())
    {
        f = SaveFile_Open(to, "wb");
    }
    bool ok = f != nullptr;
    constexpr size_t PART = 1u << 20;
    for (size_t at = 0; ok && at < image_.size(); at += PART)
    {
        const size_t n = std::min(PART, image_.size() - at);
        ok = next() && std::fwrite(&image_[at], 1, n, f) == n;
    }
    // Forced to the disk before it takes the old one's place: otherwise a power cut could leave the new name with nothing in it.
    ok = ok && next() && SaveFile_Flush(f);
    if (!ok && !error)
        error = errno ? errno : EIO;
    if (f && std::fclose(f) != 0 && ok)
        ok = false, error = errno;
    // In the old one's place in one step, also while another program reads that (save_file.h). If another one holds it so that this can't be done, the new card is
    // kept beside it, whole and on the disk: nothing is lost, the program goes on, the player hears it, and it is tried again (HalfPicture; at the next start: Insert).
    std::string held;
    if (ok && (ok = next()) && !SaveFile_Commit(to, file_, &held, {.keep = true, .wait_ms = wait_ms}))
    {
        const auto name = file_.filename().native() + fs::path(".unsaved-").native();
        for (fs::directory_iterator it(file_.has_parent_path() ? file_.parent_path() : fs::path("."), ec), none; !ec && it != none; it.increment(ec))
            kept = kept || it->path().filename().native().starts_with(name);
        if (kept)
            return problem = held, OK;
        ok = false, error = EACCES;
    }
    if (gone)
        return NO_CARD;
    if (!ok)
    {
        fs::remove(to, ec);
        problem = !held.empty() ? held : std::string(std::strerror(error));
        return error == ENOSPC || error == EFBIG
#if defined(EDQUOT)
                       || error == EDQUOT
#endif
                   ? FULL : DENIED;
    }
    problem.clear();
    return OK;
}
void MemoryCard::Undo()
{
    for (const auto& [page, was] : before_)
        std::memcpy(&image_[(size_t)page * RAW_PAGE], was.data(), RAW_PAGE);
    before_.clear(), owed_.clear(), closed_ = false;
    std::string why;
    ReadTables(why);
    for (File& f : files_)
        f.broken = f.broken || (f.used && (f.flags & (WRITE | CREATE)));
    search_ = {};
    Dir d;
    if (count_ && Walk(folder_, d) != OK)
        folder_.clear();
}
int32_t MemoryCard::Commit()
{
    waited_ = 0;
    if (before_.empty())
        return OK;
    const int32_t v = WriteFile(100);
    if (v != OK)
        Undo();
    else if (problem.empty())
        before_.clear(), owed_.clear(), closed_ = false;
    return v;
}
void MemoryCard::HalfPicture()
{
    untouched_ = std::min(untouched_ + 1, 60);
    if (before_.empty() || ending)
    {
        waited_ = 0;
        return;
    }
    // A second of quiet; five when a file is being changed; half a minute when an older save would go and nothing is there in its place.
    constexpr int SOON = 60, OPEN = 300, OWED = 1800;
    const bool open = Unfinished();
    const int enough = open ? (owed_.empty() ? OPEN : OWED) : owed_.empty() || closed_ ? SOON : OWED;
    if (++waited_ < enough || (!open && untouched_ < SOON && waited_ < OWED))
        return;
    // Nobody waits for an answer to this one: if the disk refuses, it stays as it is and is tried again in ten seconds; held by another program, in five.
    if (WriteFile(0) != OK)
        waited_ = enough - 600;
    else if (!problem.empty())
        waited_ = enough - 300;
    else
        before_.clear(), owed_.clear(), closed_ = false, waited_ = 0;
}
} // namespace ps2
