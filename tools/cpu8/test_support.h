// SPDX-License-Identifier: GPL-3.0-or-later
// What the test programs of the SPC700 and the 65816 share (tools/spc700_test, tools/w65816_test): a
// memory that remembers every access, random numbers, results kept as check numbers, recompiled code run
// against the interpreter, and a reader for the published one-instruction tests.
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

struct BusAccess
{
    uint64_t at; // cpu->cycles when it started
    uint32_t addr;
    int data;  // -1: not known, or nothing was moved
    char kind; // r w, i (a cycle without an access), or what a processor's bus adds
    bool operator==(const BusAccess&) const = default;
};

// Plain memory; after a run Restore() puts back what was written.
struct TestMemory
{
    std::vector<uint8_t> mem;
    std::vector<BusAccess> log;
    std::vector<std::pair<uint32_t, uint8_t>> undo;
    uint32_t code_first = 0, code_end = 0; // compiled code was made from what lies here
    explicit TestMemory(uint32_t size) : mem(size) {}
    uint32_t Read(uint64_t at, uint32_t a, char kind)
    {
        log.push_back({at, a, mem[a], kind});
        return mem[a];
    }
    bool Write(uint64_t at, uint32_t a, uint32_t v) // true: it hit compiled code
    {
        log.push_back({at, a, (int)v, 'w'});
        Set(a, v);
        return a >= code_first && a < code_end;
    }
    void Set(uint32_t a, uint32_t v)
    {
        undo.push_back({a, mem[a]});
        mem[a] = (uint8_t)v;
    }
    void Restore()
    {
        for (; !undo.empty(); undo.pop_back())
            mem[undo.back().first] = undo.back().second;
    }
};

static int g_failed = 0;
static void Fail(const std::string& what)
{
    if (++g_failed <= 20)
        printf("FAILED: %s\n", what.c_str());
}

static uint64_t g_rng = 1;
static uint32_t Rnd()
{
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 7;
    g_rng ^= g_rng << 17;
    return (uint32_t)(g_rng >> 16);
}
static void Seed(uint64_t v) { g_rng = v * 0x9E3779B97F4A7C15ull | 1, Rnd(); }

static uint32_t Crc32(const uint8_t* p, uint32_t n)
{
    uint32_t crc = ~0u;
    while (n--)
    {
        crc ^= *p++;
        for (int k = 0; k < 8; k++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1)));
    }
    return ~crc;
}

// A list of named register values, to compare two states and to say what differs.
using Values = std::vector<std::pair<const char*, uint64_t>>;
static std::string Differences(const Values& x, const Values& y)
{
    std::string s;
    char t[80];
    for (size_t i = 0; i < x.size(); i++)
        if (x[i].second != y[i].second)
            snprintf(t, sizeof t, " %s %llX/%llX", x[i].first, (unsigned long long)x[i].second, (unsigned long long)y[i].second), s += t;
    return s;
}

// Everything an instruction leaves behind, in one number.
struct CheckNumber
{
    uint32_t sum = 2166136261u;
    void Add(uint64_t v)
    {
        for (int i = 0; i < 8; i++, v >>= 8)
            sum = (sum ^ (uint8_t)v) * 16777619u;
    }
    void Add(const Values& v, const std::vector<BusAccess>& log)
    {
        for (const auto& r : v)
            Add(r.second);
        for (const BusAccess& b : log)
            Add(b.at << 32 | b.addr), Add((uint64_t)(uint32_t)b.data << 8 | (uint8_t)b.kind);
    }
};

// ---- recompiled code against the interpreter ----

template <class Block> struct TestProgram
{
    const uint8_t* bytes;
    uint32_t size, base;
    const uint32_t* starts; // where to begin, in the form of Block::addr
    uint32_t start_count;
    const Block* blocks;
    uint32_t block_count;
};

// P: what differs from processor to processor. Cpu, Block, Memory; Key(cpu) -> where it is, as in Block::addr; Leave(cpu): must
// something other than recompiled code go first?; Step, Run, Random, Start(cpu, start, round), Interrupts(cpu, rnd), List(cpu) -> Values.
template <class P, size_t N>
void CompareRecompiled(const TestProgram<typename P::Block> (&programs)[N], uint32_t memory, int rounds)
{
    using Block = typename P::Block;
    static typename P::Memory a(memory), b(memory); // a: interpreter only; b: recompiled code where there is some
    uint64_t turns = 0, accesses = 0, native = 0, steps = 0, own_code = 0;
    Seed(1);
    for (uint32_t i = 0; i < memory; i++)
        a.mem[i] = b.mem[i] = (uint8_t)Rnd();
    for (size_t n = 0; n < N; n++)
    {
        const auto& p = programs[n];
        std::unordered_map<uint32_t, const Block*> find;
        for (auto* m : {&a, &b})
        {
            memcpy(m->mem.data() + p.base, p.bytes, p.size);
            m->code_first = p.base, m->code_end = p.base + p.size;
        }
        for (uint32_t k = 0; k < p.block_count; k++)
        {
            find[p.blocks[k].addr] = &p.blocks[k];
            if (Crc32(a.mem.data() + (p.blocks[k].first & (memory - 1)), p.blocks[k].size) != p.blocks[k].crc)
                Fail("a block's CRC doesn't match its program");
        }
        for (uint32_t s = 0; s < p.start_count; s++)
            for (int round = 0; round < rounds; round++)
            {
                Seed((uint64_t)n << 40 | (uint64_t)s << 20 | (uint64_t)round);
                typename P::Cpu ca = P::Random(), cb;
                P::Start(ca, p.starts[s], round);
                cb = ca;
                ca.user = &a, cb.user = &b;
                bool changed = false, stop = false;
                for (int turn = 0; turn < 24 && !stop; turn++) // short turns
                {
                    const uint64_t before = native;
                    const uint32_t len = 1 + Rnd() % (round & 1 ? 300 : 20), what = Rnd();
                    for (auto* c : {&ca, &cb})
                        c->limit = c->cycles + len, P::Interrupts(*c, what);
                    a.log.clear(), b.log.clear();
                    P::Run(&ca);
                    while (cb.cycles < cb.limit)
                    {
                        if (cb.code_changed)
                            cb.code_changed = 0, changed = true;
                        const auto it = P::Leave(cb) ? find.end() : find.find(P::Key(cb));
                        const Block* f = it == find.end() ? nullptr : it->second;
                        if (f && changed && Crc32(b.mem.data() + (f->first & (memory - 1)), f->size) != f->crc)
                            f = nullptr;
                        if (f)
                            f->run(&cb), native++;
                        else
                            P::Step(&cb), steps++;
                    }
                    turns++;
                    accesses += a.log.size();
                    std::string diff = Differences(P::List(ca), P::List(cb));
                    if (a.log != b.log)
                        diff += " bus accesses";
                    if (!diff.empty())
                    {
                        char t[96];
                        snprintf(t, sizeof t, "program %d start %X round %d turn %d:", (int)n, p.starts[s], round, turn);
                        Fail(t + diff);
                        stop = true;
                    }
                    if (native == before && turn > 2)
                        break; // it has left the program for good
                }
                for (const auto& u : a.undo)
                    if (a.mem[u.first] != b.mem[u.first] && !stop)
                        Fail("memory differs"), stop = true;
                own_code += changed;
                a.Restore(), b.Restore();
            }
    }
    printf("recompiled against interpreted: %llu turns, %llu cycles compared, %llu entries into recompiled code, %llu single steps "
           "beside it, %llu runs changed their own program\n",
           (unsigned long long)turns, (unsigned long long)accesses, (unsigned long long)native, (unsigned long long)steps,
           (unsigned long long)own_code);
    if (native < 1000)
        Fail("recompiled code hardly ran");
}

// ---- the published tests: just enough JSON (numbers, strings, null, lists, objects) ----

struct Json
{
    double number = 0;
    bool null = false;
    std::string text;
    std::vector<Json> items;
    std::vector<std::string> keys; // an object's, in the order of items
    const Json& operator[](const char* key) const
    {
        static const Json none;
        for (size_t i = 0; i < keys.size() && i < items.size(); i++)
            if (keys[i] == key)
                return items[i];
        return none;
    }
    const Json& At(size_t i) const
    {
        static const Json none;
        return i < items.size() ? items[i] : none;
    }
    uint32_t N(const char* key) const { return (*this)[key].N(); }
    uint32_t N() const { return number >= 0 && number < 4294967296.0 ? (uint32_t)number : 0; }
};

struct JsonReader
{
    const char *p, *end;
    bool ok = true;
    void Space()
    {
        while (p < end && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t' || *p == ','))
            p++;
    }
    std::string Text()
    {
        std::string s;
        for (p++; p < end && *p != '"'; p++)
            s += *p;
        ok = ok && p < end;
        p += p < end;
        return s;
    }
    Json Read(int depth = 0)
    {
        Json j;
        Space();
        if (p >= end || depth > 8)
            return ok = false, j;
        if (*p == '"')
            j.text = Text();
        else if (*p == '[' || *p == '{')
        {
            const char close = *p++ == '[' ? ']' : '}';
            for (Space(); ok && p < end && *p != close; Space())
            {
                if (close == '}')
                {
                    if (*p != '"')
                        return ok = false, j;
                    j.keys.push_back(Text());
                    Space();
                    if (p >= end || *p++ != ':')
                        return ok = false, j;
                }
                j.items.push_back(Read(depth + 1));
            }
            ok = ok && p < end;
            p += p < end;
        }
        else if (end - p >= 4 && !memcmp(p, "null", 4))
            j.null = true, p += 4;
        else if (*p == '-' || (*p >= '0' && *p <= '9'))
        {
            char* q; // the text ends with a 0 byte (std::string), so strtod stops
            j.number = strtod(p, &q);
            p = q;
        }
        else
            ok = false;
        return j;
    }
};

static bool LoadTests(const char* path, Json& all)
{
    FILE* f = fopen(path, "rb");
    if (!f)
        return Fail(std::string("can't open ") + path), false;
    std::string data;
    static char buf[65536];
    for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0;)
        data.append(buf, n);
    fclose(f);
    JsonReader in{data.data(), data.data() + data.size()};
    all = in.Read();
    if (!in.ok || all.items.empty())
        return Fail(std::string(path) + ": not a test file, or cut off"), false;
    return true;
}
