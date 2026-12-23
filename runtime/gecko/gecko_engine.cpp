// SPDX-License-Identifier: GPL-3.0-or-later
// Gecko code parsing and the per-frame code engine (see gecko_engine.h).
#include "gecko_engine.h"

#include <algorithm>
#include <bit>
#include <cctype>
#include <format>
#include <set>
#include <sstream>

namespace
{
std::string Trim(const std::string& s)
{
    size_t a = 0, b = s.size();
    while (a < b && isspace((unsigned char)s[a])) a++;
    while (b > a && isspace((unsigned char)s[b - 1])) b--;
    return s.substr(a, b - a);
}

std::string Lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)tolower(c); });
    return s;
}

// "XXXXXXXX YYYYYYYY" -> true and the 64-bit line. Like Dolphin, whatever follows the two
// words is ignored (Slippi's lists end lines with "#<source file>").
bool HexLine(const std::string& line, uint64_t& out)
{
    std::istringstream in(line);
    std::string a, b;
    if (!(in >> a >> b) || a.size() != 8 || b.size() != 8) return false;
    auto hex = [](const std::string& s, uint32_t& v) {
        v = 0;
        for (char ch : s)
        {
            int d = isdigit((unsigned char)ch) ? ch - '0' : (tolower((unsigned char)ch) >= 'a' && tolower((unsigned char)ch) <= 'f') ? tolower((unsigned char)ch) - 'a' + 10 : -1;
            if (d < 0) return false;
            v = v << 4 | (uint32_t)d;
        }
        return true;
    };
    uint32_t hi, lo;
    if (!hex(a, hi) || !hex(b, lo)) return false;
    out = (uint64_t)hi << 32 | lo;
    return true;
}

constexpr uint32_t kDefault = 0x80000000;   // base address and pointer at the start of a frame

// "Name [Creator]" -> "Name": Dolphin's [Gecko_Enabled] names a code without its creator
std::string NameOnly(const std::string& s)
{
    return Trim(s.substr(0, s.find('[')));
}

// two 8-character words of letters and digits that aren't all hex: a code line with a value
// still to fill in
bool PlaceholderLine(const std::string& line)
{
    std::istringstream in(line);
    std::string a, b, extra;
    if (!(in >> a >> b) || (in >> extra) || a.size() != 8 || b.size() != 8) return false;
    std::string ab = a + b;
    return std::all_of(ab.begin(), ab.end(), [](unsigned char c) { return isalnum(c) != 0; }) &&
           !std::all_of(ab.begin(), ab.end(), [](unsigned char c) { return isxdigit(c) != 0; });
}
}   // namespace

std::vector<GeckoCode> Gecko_ParseText(const std::string& text)
{
    std::vector<GeckoCode> codes;
    std::set<std::string> enabled;
    bool hasSections = false, hasEnabled = false;
    std::string section;
    GeckoCode* cur = nullptr;
    std::istringstream in(text);
    std::string raw;
    while (std::getline(in, raw))
    {
        std::string line = Trim(raw);
        if (line.empty() || line[0] == '*' || line[0] == '#' || line[0] == ';') continue;   // notes
        if (line.front() == '[' && line.back() == ']')
        {
            hasSections = true;
            section = Lower(Trim(line.substr(1, line.size() - 2)));
            if (section == "gecko_enabled") hasEnabled = true;
            cur = nullptr;
            continue;
        }
        if (hasSections && section == "gecko_enabled")
        {
            if (line[0] == '$') enabled.insert(NameOnly(line.substr(1)));
            continue;
        }
        if (hasSections && section != "gecko") continue;   // [OnFrame], [ActionReplay], ...
        if (line[0] == '$')
        {
            codes.emplace_back();
            codes.back().name = Trim(line.substr(1));
            cur = &codes.back();
            continue;
        }
        uint64_t l;
        if (!cur) continue;
        if (HexLine(line, l)) cur->lines.push_back(l);
        else if (PlaceholderLine(line) && cur->enabled)
        {
            // e.g. "0000XXXX" from the code database: the player has to fill in a value
            cur->enabled = false;
            cur->problem = std::format("line \"{}\" has a value to fill in (letters that aren't hex digits); "
                                       "edit it in the code file; code turned off", line);
        }
    }
    if (hasSections)
    {
        // like Dolphin: only the codes named in [Gecko_Enabled], by their name without the
        // "[creator]" after it
        std::vector<GeckoCode> on;
        for (auto& c : codes)
            if (hasEnabled && enabled.count(NameOnly(c.name))) on.push_back(std::move(c));
        return on;
    }
    return codes;
}

std::vector<GeckoCode> Gecko_ParseGct(const std::vector<uint8_t>& d, const std::string& name)
{
    static const uint8_t magic[8] = { 0x00, 0xD0, 0xC0, 0xDE, 0x00, 0xD0, 0xC0, 0xDE };
    if (d.size() < 8 || !std::equal(magic, magic + 8, d.begin())) return {};
    GeckoCode c;
    c.name = name;
    for (size_t o = 8; o + 8 <= d.size(); o += 8)
    {
        uint64_t l = 0;
        for (int k = 0; k < 8; k++) l = l << 8 | d[o + k];
        if ((l >> 32) == 0xF0000000) break;   // end of the code list
        c.lines.push_back(l);
    }
    return { c };
}

uint32_t Gecko_ListInDol(const std::vector<uint8_t>& d)
{
    if (d.size() < 0x100) return 0;
    auto be = [&](size_t o) { return (uint32_t)d[o] << 24 | d[o + 1] << 16 | d[o + 2] << 8 | d[o + 3]; };
    for (int i = 7; i < 18; i++)
    {
        // (the offset as size_t: in 32 bits one near the end of the range wraps in the check below)
        const size_t off = be(4 * i);
        const uint32_t addr = be(0x48 + 4 * i), size = be(0x90 + 4 * i);
        if (size >= 16 && off + 8 <= d.size() && be(off) == 0x00D0C0DE && be(off + 4) == 0x00D0C0DE) return addr + 8;
    }
    return 0;
}

bool Gecko_ValidAddress(uint32_t a, uint32_t size)
{
    if (size == 0) return false;
    uint64_t end = (uint64_t)a + size;   // one past the last byte
    auto in = [&](uint32_t lo, uint32_t len) { return a >= lo && end <= (uint64_t)lo + len; };
    return in(0x80000000, 0x01800000) || in(0xC0000000, 0x01800000) ||   // MEM1 cached/uncached
           in(0x90000000, 0x04000000) || in(0xD0000000, 0x04000000);     // MEM2 cached/uncached
}

uint32_t Gecko_HookKey(uint32_t addr, const uint32_t* words, size_t count)
{
    uint32_t h = 2166136261u;   // FNV-1a, byte by byte, big-endian words
    auto put = [&](uint32_t v) {
        for (int s = 24; s >= 0; s -= 8)
        {
            h ^= (uint8_t)(v >> s);
            h *= 16777619u;
        }
    };
    put(addr);
    for (size_t i = 0; i < count; i++) put(words[i]);
    return h;
}

namespace
{
constexpr size_t kMaxSteps = 200000;   // lines run in one frame before a loop counts as endless
// The same for what the lines do: one line can fill 128 KB, or add an if to thousands that are open.
// (bytes written, 16 for each write, 256 for each problem to describe, 8 for each line of assembly
// looked at and 1 for each open if a line looks at; all of MEM1 is 24 MB)
constexpr size_t kMaxWork = 64u << 20;

// a Gecko register operation (86/88): T selects it; false when T is not one
bool RegisterOp(uint32_t t, uint32_t a, uint32_t b, uint32_t& r)
{
    switch (t)
    {
    case 0x0: r = a + b; return true;
    case 0x1: r = a * b; return true;
    case 0x2: r = a | b; return true;
    case 0x3: r = a & b; return true;
    case 0x4: r = a ^ b; return true;
    case 0x5: r = (b & 0x20) ? 0 : a << (b & 31); return true;   // slw: 32+ shifts give 0
    case 0x6: r = (b & 0x20) ? 0 : a >> (b & 31); return true;   // srw
    case 0x7: r = std::rotl(a, (int)(b & 31)); return true;
    case 0x8: r = (uint32_t)((int32_t)a >> std::min<uint32_t>(b & 0x3F, 31)); return true;   // sraw
    case 0x9: r = std::bit_cast<uint32_t>(std::bit_cast<float>(a) + std::bit_cast<float>(b)); return true;
    case 0xA: r = std::bit_cast<uint32_t>(std::bit_cast<float>(a) * std::bit_cast<float>(b)); return true;
    default: return false;
    }
}
}   // namespace

void GeckoEngine::SetCodes(std::vector<GeckoCode> codes)
{
    m_codes = std::move(codes);
    m_flat = false;
}

// The enabled codes as one list. Codes that use 46/4E (the address of their own lines) or run
// their own PowerPC (C0, execute assembly) need the list in guest memory, as on a console; it
// is copied there once and read from there (after the inserted codes' words in the same
// area, GeckoMemory::freeFrom).
void GeckoEngine::Flatten()
{
    m_lines.clear();
    m_owner.clear();
    for (size_t k = 0; k < m_codes.size(); k++)
    {
        if (!m_codes[k].enabled) continue;
        for (uint64_t l : m_codes[k].lines)
        {
            m_lines.push_back(l);
            m_owner.push_back(k);
        }
    }
    bool ownLines = false;   // (a data line that looks like one of these only costs the copy)
    for (uint64_t l : m_lines)
    {
        uint32_t t = (uint32_t)(l >> 56);
        // 46/47/4E/4F (own lines), C0/C1 (execute), D2/D3 and F4/F5 (insert at the pointer:
        // done in memory, InsertInMemory)
        if ((t & 0xF6) == 0x46 || (t & 0xFE) == 0xC0 || (t & 0xFE) == 0xD2 || (t & 0xFE) == 0xF4) ownLines = true;
    }
    m_inGuest = false;
    // (8-aligned, after what the area holds already: the inserted codes' words)
    m_listBase = std::max(kGeckoListBase, (m_mem.freeFrom + 7) & ~7u);
    if (m_mem.listInGuest && m_lines.size() == m_mem.listLines)
    {
        // the list is in memory already (loaded with main.dol), where its codes expect it
        m_inGuest = true;
        m_listBase = m_mem.listInGuest;
    }
    else if (ownLines && m_listBase + 8 * (m_lines.size() + 1) <= kGeckoListEnd)
    {
        m_inGuest = true;
        size_t i = 0;
        for (; i < m_lines.size(); i++)
        {
            m_mem.write32(m_listBase + 8 * (uint32_t)i, (uint32_t)(m_lines[i] >> 32));
            m_mem.write32(m_listBase + 8 * (uint32_t)i + 4, (uint32_t)m_lines[i]);
        }
        m_mem.write32(m_listBase + 8 * (uint32_t)i, 0xF0000000);   // end of the list
        m_mem.write32(m_listBase + 8 * (uint32_t)i + 4, 0);
    }
    m_flat = true;
}

uint64_t GeckoEngine::Line(size_t i)
{
    if (!m_inGuest) return m_lines[i];
    uint32_t a = m_listBase + 8 * (uint32_t)i;
    return (uint64_t)m_mem.read32(a) << 32 | m_mem.read32(a + 4);
}

void GeckoEngine::SetLine(size_t i, uint64_t v)
{
    m_lines[i] = v;
    if (!m_inGuest) return;
    uint32_t a = m_listBase + 8 * (uint32_t)i;
    m_mem.write32(a, (uint32_t)(v >> 32));
    m_mem.write32(a + 4, (uint32_t)v);
}

bool GeckoEngine::Active() const
{
    return std::all_of(m_ifs.begin(), m_ifs.end(), [](bool b) { return b; });
}

void GeckoEngine::PushIf(bool cond) { m_ifs.push_back(Active() && cond); }

void GeckoEngine::PopIfs(int n)
{
    while (n-- > 0 && !m_ifs.empty()) m_ifs.pop_back();
}

void GeckoEngine::Report(GeckoCode& c, const std::string& what, std::vector<std::string>& out)
{
    m_work += 256;
    // each problem once per code (a big list, like a disc's own, can have several that come
    // back every frame: all of them are remembered, up to 64, then nothing more is logged)
    if (c.problem == what || std::find(c.seen.begin(), c.seen.end(), what) != c.seen.end()) return;
    c.problem = what;
    if (c.seen.size() >= 64) return;
    c.seen.push_back(what);
    out.push_back(c.name + ": " + what);
}

// A physical address (MEM1 00000000-017FFFFF, MEM2 10000000-13FFFFFF) means the cached view
// of the same RAM (Project+'s "44000000 001C75A4" stores a pointer in the game's code).
static uint32_t PhysToCached(uint32_t addr, uint32_t size)
{
    if (!Gecko_ValidAddress(addr, size) && Gecko_ValidAddress(addr | 0x80000000, size)) return addr | 0x80000000;
    return addr;
}

bool GeckoEngine::Read(GeckoCode& c, uint32_t addr, uint32_t size, uint32_t& v, std::vector<std::string>& out)
{
    addr = PhysToCached(addr, size);
    if (!Gecko_ValidAddress(addr, size))
    {
        Report(c, std::format("reads {:08X}, outside the console's memory (skipped)", addr), out);
        return false;
    }
    v = size == 1 ? m_mem.read8(addr) : size == 2 ? m_mem.read16(addr) : m_mem.read32(addr);
    return true;
}

void GeckoEngine::WriteValue(GeckoCode& c, uint32_t addr, uint32_t size, uint32_t v, std::vector<std::string>& out)
{
    uint8_t b[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
    Write(c, addr, b + 4 - size, size, out);
}

void GeckoEngine::Write(GeckoCode& c, uint32_t addr, const uint8_t* data, uint32_t size, std::vector<std::string>& out)
{
    m_work += 16 + (size_t)size;
    addr = PhysToCached(addr, size);
    if (!Gecko_ValidAddress(addr, size))
    {
        Report(c, std::format("write to {:08X} is outside the console's memory, skipped", addr), out);
        return;
    }
    if (m_mem.isCode && (m_mem.isCode(addr) || m_mem.isCode(addr + size - 1)))
    {
        if (m_mem.codeCompiledIn)
        {
            // compiled both ways: a game option's write, or one inside an if-block, which the
            // generated code takes once this switch is on (tools/gecko.py write_key)
            if (m_mem.hookOn)
            {
                uint32_t w[64] = {};
                uint32_t n = std::min<uint32_t>((size + 3) / 4, 64);
                for (uint32_t k = 0; k < size && k < 4 * n; k++) w[k / 4] |= (uint32_t)data[k] << (24 - 8 * (k % 4));
                m_mem.hookOn(Gecko_HookKey(addr, w, n));
            }
            // and the word goes into memory too: the recompiled code never reads it there,
            // but codes keep data in the game's code (Project+ stores a pointer at 801C75A4,
            // over a blr, and reads it back from its sound code)
        }
        else
        {
            Report(c, std::format("writes the game's code at {:08X}: the recompiled code doesn't see that; "
                                  "bake the code in when building the game (tools/stage.py --gecko)", addr), out);
            return;
        }
    }
    // aligned 16/32-bit writes keep the access size the game would see; anything else bytewise
    if (size == 4 && !(addr & 3)) m_mem.write32(addr, (uint32_t)data[0] << 24 | data[1] << 16 | data[2] << 8 | data[3]);
    else if (size == 2 && !(addr & 1)) m_mem.write16(addr, (uint16_t)(data[0] << 8 | data[1]));
    else
        for (uint32_t k = 0; k < size; k++) m_mem.write8(addr + k, data[k]);
}

// Insert assembly done in memory, as the real code handler does it: the instruction at addr
// becomes a branch to the code's PowerPC (its n lines after line i, in the list in guest
// memory), whose last word becomes a branch back to addr + 4. Into recompiled code (D2/F4 at
// the pointer: an address only known while playing) the program is then told the code there
// changed (GeckoMemory::codeWritten, the icbi the real handler does), which runs that code in
// the interpreter for now and notes the instruction for the next build to check
// (cpu/discovered.h Discovered_NotePatch), as for a game's own hooks.
void GeckoEngine::InsertInMemory(uint32_t addr, size_t i, size_t n, GeckoCode& c, std::vector<std::string>& out)
{
    if (!Gecko_ValidAddress(addr, 4)) return;
    if (!m_inGuest)
    {
        // (the list didn't fit in the code handler's area next to the inserted codes)
        Report(c, "insert assembly at the pointer: the enabled codes are too long to put in memory", out);
        return;
    }
    uint32_t cave = m_listBase + 8 * (uint32_t)(i + 1), last = cave + 8 * (uint32_t)n - 4;
    uint32_t branch = 0x48000000 | ((cave - addr) & 0x03FFFFFC);
    m_mem.write32(last, 0x48000000 | ((addr + 4 - last) & 0x03FFFFFC));
    if (m_mem.read32(addr) == branch) return;   // (in already: each frame writes it again otherwise)
    m_mem.write32(addr, branch);
    if (m_mem.codeWritten) m_mem.codeWritten(addr);
}

std::vector<std::string> GeckoEngine::RunFrame()
{
    std::vector<std::string> out;
    if (!m_flat)
    {
        // codes turned off while parsing (values to fill in): reported once
        for (auto& c : m_codes)
            if (!c.enabled && !c.problem.empty() && !c.reported)
            {
                out.push_back(c.name + ": " + c.problem);
                c.reported = true;
            }
        Flatten();
    }
    // a real handler starts every pass with the default base address and pointer
    m_ba = m_po = kDefault;
    m_ifs.clear();
    size_t steps = 0;
    m_work = 0;
    size_t i = 0;
    while (i < m_lines.size())
    {
        GeckoCode& c = m_codes[m_owner[i]];
        if (!c.enabled) { i++; continue; }   // turned off earlier in this frame
        auto unsupported = [&](const std::string& what) {
            c.enabled = false;
            m_flat = false;              // the list is rebuilt without it next frame
            Report(c, what + "; code turned off", out);
            m_ifs.clear();               // don't let a half-run code affect the next ones
            m_ba = m_po = kDefault;
        };
        m_work += m_ifs.size();
        if (++steps > kMaxSteps || m_work > kMaxWork)
        {
            unsupported(steps > kMaxSteps
                            ? std::format("ran more than {} lines in one frame (a goto or repeat that never ends)", kMaxSteps)
                            : std::string("does more in one frame than a game has time for (a goto or repeat that never ends)"));
            break;
        }
        // the lines after this one (multi-line codes); 0 past the end
        auto word = [&](size_t k) -> uint32_t {   // k-th word after this line (0, 1 = next line)
            size_t l = i + 1 + k / 2;
            if (l >= m_lines.size()) return 0;
            uint64_t v = Line(l);
            return (k & 1) ? (uint32_t)v : (uint32_t)(v >> 32);
        };
        uint64_t L = Line(i);
        uint32_t hi = (uint32_t)(L >> 32), lo = (uint32_t)L;
        uint32_t ct = hi >> 24;
        uint32_t off = hi & 0x01FFFFFF;   // the low bit of the first byte is address bit 24
        bool act = Active();

        if (ct < 0x20)
        {
            // ---------------------------------------------------------------- writes
            uint32_t op = ct & 0xEE;
            uint32_t addr = ((ct & 0x10) ? m_po : m_ba) + off;
            // the handler writes words and halfwords at aligned addresses (low bits ignored):
            // Project+'s "0407935A 3B7B0010" puts its instruction at 8007935C
            if (op == 0x04) addr &= ~3u;
            else if (op == 0x02) addr &= ~1u;
            if (op == 0x00 || op == 0x02 || op == 0x04)
            {
                if (act)
                {
                    if (op == 0x04) WriteValue(c, addr, 4, lo, out);
                    else
                    {
                        // 00: byte lo & 0xFF, 02: halfword lo & 0xFFFF; (lo >> 16) + 1 times
                        uint32_t n = (lo >> 16) + 1, w = op == 0x00 ? 1 : 2;
                        std::vector<uint8_t> b(n * w);
                        for (uint32_t k = 0; k < n; k++)
                        {
                            if (w == 1) b[k] = (uint8_t)lo;
                            else { b[2 * k] = (uint8_t)(lo >> 8); b[2 * k + 1] = (uint8_t)lo; }
                        }
                        Write(c, addr, b.data(), (uint32_t)b.size(), out);
                    }
                }
                i++;
            }
            else if (op == 0x06)
            {
                // string write: lo bytes in the following lines
                size_t n = (lo + 7) / 8;
                if (i + 1 + n > m_lines.size()) { unsupported("string write runs past the end of the code"); continue; }
                if (act && lo)
                {
                    std::vector<uint8_t> b;
                    for (size_t k = 0; k < 2 * n; k++)
                        for (int s = 24; s >= 0; s -= 8) b.push_back((uint8_t)(word(k) >> s));
                    Write(c, addr, b.data(), lo, out);
                }
                i += 1 + n;
            }
            else if (op == 0x08)
            {
                // serial write: 08XXXXXX YYYYYYYY / TNNNZZZZ VVVVVVVV: value Y, NNN + 1 times,
                // address += ZZZZ and value += V each time; T: 0 byte, 1 halfword, 2 word
                if (i + 1 >= m_lines.size()) { unsupported("serial write runs past the end of the code"); continue; }
                uint32_t h2 = word(0), step = word(1);
                uint32_t t = h2 >> 28, count = ((h2 >> 16) & 0xFFF) + 1, astep = h2 & 0xFFFF;
                if (t > 2) { unsupported(std::format("serial write size {} is not 0, 1 or 2", t)); continue; }
                if (act)
                {
                    uint32_t v = lo;
                    for (uint32_t k = 0; k < count; k++, addr += astep, v += step) WriteValue(c, addr, 1u << t, v, out);
                }
                i += 2;
            }
            else { unsupported(std::format("code type {:02X} is not a Gecko code type", ct)); continue; }
        }
        else if (ct < 0x40)
        {
            // ---------------------------------------------------------------- ifs on memory
            uint32_t op = ct & 0xEE;
            if (off & 1) PopIfs(1);   // "endif, then if"
            uint32_t addr = ((ct & 0x10) ? m_po : m_ba) + (off & ~1u);
            bool cond = false;
            if (Active())
            {
                bool w32 = op < 0x28;   // 20-26: 32-bit, 28-2E: 16-bit masked
                uint32_t v, y;
                if (Read(c, addr, w32 ? 4 : 2, v, out))
                {
                    if (w32) y = lo;
                    else { v = v & ~(lo >> 16) & 0xFFFF; y = lo & 0xFFFF; }
                    switch (op & 0x06)
                    {
                    case 0x00: cond = v == y; break;
                    case 0x02: cond = v != y; break;
                    case 0x04: cond = v > y; break;
                    default:   cond = v < y; break;
                    }
                }
            }
            PushIf(cond);
            i++;
        }
        else if (ct < 0x60)
        {
            // ---------------------------------------------------------------- ba / po
            // 40/48 load, 42/4A set, 44/4C store, 46/4E own line address; 5x: Y adds po
            uint32_t fam = ct & 0x0E, f = fam & 0x06;
            uint32_t& dst = fam >= 0x08 ? m_po : m_ba;
            uint32_t T = (hi >> 20) & 0xF, Y = (hi >> 16) & 0xF, Z = (hi >> 12) & 0xF, N = hi & 0xF;
            if (act)
            {
                if (f == 0x06)
                {
                    if (!m_inGuest)
                    {
                        unsupported("uses the address of its own lines (46/4E), but the enabled codes don't fit "
                                    "in 80002000-80003000 where they would be copied");
                        continue;
                    }
                    dst = m_listBase + 8 * (uint32_t)(i + 1) + (uint32_t)(int32_t)(int16_t)(hi & 0xFFFF);
                }
                else
                {
                    uint32_t a = lo + (Y ? ((ct & 0x10) ? m_po : m_ba) : 0) + (Z ? m_gr[N] : 0);
                    uint32_t v;
                    if (f == 0x00) { if (Read(c, a, 4, v, out)) dst = T ? dst + v : v; }
                    else if (f == 0x02) dst = T ? dst + a : a;
                    else WriteValue(c, a, 4, dst, out);
                }
            }
            i++;
        }
        else if (ct < 0x80)
        {
            // ---------------------------------------------------------------- flow control
            uint32_t P = lo & 0xF, Yc = (hi >> 20) & 0xF;
            bool go = Yc == 2 || (Yc == 0 && act) || (Yc == 1 && !act);
            auto jump = [&](size_t to) {
                if (to > m_lines.size()) { unsupported("jumps past the end of the code list"); return false; }
                i = to;
                return true;
            };
            int32_t rel = (int16_t)(hi & 0xFFFF);
            switch (ct & 0xFE)
            {
            case 0x60:   // set repeat: bP = (next line, NNNN)
                if (act) m_b[P] = { i + 1, hi & 0xFFFF };
                i++;
                break;
            case 0x62:   // execute repeat
                if (act && m_b[P].count) { m_b[P].count--; jump(m_b[P].line); }
                else i++;
                break;
            case 0x64:   // return to bP's line
                if (go) jump(m_b[P].line);
                else i++;
                break;
            case 0x66:   // goto: next line + XXXX lines
            case 0x68:   // gosub: the same, remembering the next line in bP
                if (go)
                {
                    if ((int64_t)i + 1 + rel < 0) { unsupported("jumps before the start of the code list"); break; }
                    if ((ct & 0xFE) == 0x68) m_b[P].line = i + 1;
                    jump((size_t)((int64_t)i + 1 + rel));
                }
                else i++;
                break;
            default: unsupported(std::format("code type {:02X} is not a Gecko code type", ct)); break;
            }
        }
        else if (ct < 0xA0)
        {
            // ---------------------------------------------------------------- Gecko registers
            uint32_t ptr = (ct & 0x10) ? m_po : m_ba;
            uint32_t& gN = m_gr[hi & 0xF];
            uint32_t op = ct & 0xEE;
            if (!act) { i++; continue; }
            if (op == 0x80)
            {
                // 80SY000N: grN (S=1: +=) X (+ba/po when Y=1)
                uint32_t v = lo + (((hi >> 16) & 0xF) ? ptr : 0);
                gN = ((hi >> 20) & 0xF) ? gN + v : v;
            }
            else if (op == 0x82)
            {
                // 82UY000N: grN = [X (+ba/po)], U: 0 byte, 1 halfword, 2 word
                uint32_t u = (hi >> 20) & 0xF, v;
                if (u > 2) { unsupported(std::format("load size {} is not 0, 1 or 2", u)); continue; }
                if (Read(c, lo + (((hi >> 16) & 0xF) ? ptr : 0), 1u << u, v, out)) gN = v;
            }
            else if (op == 0x84)
            {
                // 84TBYYYN: grN to YYY+1 consecutive T-sized addresses from X (+ba/po when B=1)
                uint32_t t = (hi >> 20) & 0xF, count = ((hi >> 4) & 0xFFF) + 1;
                if (t > 2) { unsupported(std::format("store size {} is not 0, 1 or 2", t)); continue; }
                uint32_t a = lo + (((hi >> 16) & 0xF) ? ptr : 0);
                for (uint32_t k = 0; k < count; k++) WriteValue(c, a + k * (1u << t), 1u << t, gN, out);
            }
            else if (op == 0x86 || op == 0x88)
            {
                // 86TY000N X / 88TY000N K: Y bit 0: the target is [grN]; Y bit 1: the operand is
                // read from memory at X (86) or [grK] (88)
                uint32_t t = (hi >> 20) & 0xF, y = (hi >> 16) & 0xF;
                uint32_t b = op == 0x86 ? lo : m_gr[lo & 0xF], a, r;
                if ((y & 2) && !Read(c, b, 4, b, out)) { i++; continue; }
                if (y & 1) { if (!Read(c, gN, 4, a, out)) { i++; continue; } }
                else a = gN;
                if (!RegisterOp(t, a, b, r)) { unsupported(std::format("register operation {:X} is not one", t)); continue; }
                if (y & 1) WriteValue(c, gN, 4, r, out);
                else gN = r;
            }
            else if (op == 0x8A || op == 0x8C)
            {
                // 8AYYYYNK X: YYYY bytes from [grN] to grK + X (K = F: ba/po + X)
                // 8CYYYYNK X: YYYY bytes from grN + X (N = F: ba/po + X) to [grK]
                uint32_t n = (hi >> 8) & 0xFFFF, N = (hi >> 4) & 0xF, K = hi & 0xF;
                uint32_t src = op == 0x8A ? m_gr[N] : (N == 0xF ? ptr : m_gr[N]) + lo;
                uint32_t dst = op == 0x8A ? (K == 0xF ? ptr : m_gr[K]) + lo : m_gr[K];
                if (n)
                {
                    if (!Gecko_ValidAddress(src, n))
                        Report(c, std::format("copies from {:08X}, outside the console's memory (skipped)", src), out);
                    else
                    {
                        std::vector<uint8_t> buf(n);
                        for (uint32_t k = 0; k < n; k++) buf[k] = m_mem.read8(src + k);
                        Write(c, dst, buf.data(), n, out);
                    }
                }
            }
            else { unsupported(std::format("code type {:02X} is not a Gecko code type", ct)); continue; }
            i++;
        }
        else if (ct < 0xC0)
        {
            // ---------------------------------------------------------------- register / counter ifs
            uint32_t op = ct & 0xEE;
            uint32_t ptr = (ct & 0x10) ? m_po : m_ba;
            if (op <= 0xA6)
            {
                // A0-A6 ______ KN00MMMM: 16-bit [grN] and not M ==, !=, >, < [grK] and not M;
                // N or K = F: the halfword at ba/po + ______ instead
                if (off & 1) PopIfs(1);
                bool cond = false;
                if (Active())
                {
                    uint32_t K = lo >> 28, N = (lo >> 24) & 0xF, m = lo & 0xFFFF;
                    uint32_t aN = N == 0xF ? ptr + (off & ~1u) : m_gr[N];
                    uint32_t aK = K == 0xF ? ptr + (off & ~1u) : m_gr[K];
                    uint32_t vN, vK;
                    if (Read(c, aN, 2, vN, out) && Read(c, aK, 2, vK, out))
                    {
                        vN &= ~m & 0xFFFF;
                        vK &= ~m & 0xFFFF;
                        switch (op & 0x06)
                        {
                        case 0x00: cond = vN == vK; break;
                        case 0x02: cond = vN != vK; break;
                        case 0x04: cond = vN > vK; break;
                        default:   cond = vN < vK; break;
                        }
                    }
                }
                PushIf(cond);
            }
            else
            {
                // A8-AE 0ZZZZT MMMMXXXX: counter ZZZZ (kept in the line) counts up while the
                // execution is on and drops to 0 when it is off; then if (X and not M) ==, !=,
                // >, < counter. T bit 0: endif first; T bit 3: counter back to 0 when true
                uint32_t T = hi & 0xF;
                if (T & 1) PopIfs(1);
                uint32_t cnt = (hi >> 4) & 0xFFFF;
                cnt = Active() ? (cnt + 1) & 0xFFFF : 0;
                uint32_t x = lo & ~(lo >> 16) & 0xFFFF;
                bool cond = false;
                switch (op)
                {
                case 0xA8: cond = x == cnt; break;
                case 0xAA: cond = x != cnt; break;
                case 0xAC: cond = x > cnt; break;
                default:   cond = x < cnt; break;
                }
                if (cond && (T & 8)) cnt = 0;
                SetLine(i, (uint64_t)((hi & 0xFFF0000Fu) | cnt << 4) << 32 | lo);
                PushIf(cond);
            }
            i++;
        }
        else if (ct < 0xE0)
        {
            // ---------------------------------------------------------------- assembly, switch, range
            uint32_t op = ct & 0xEE;
            uint32_t ptr = (ct & 0x10) ? m_po : m_ba;
            if (op == 0xC0)
            {
                // execute assembly: its PowerPC (the next lo lines, ending in blr) is run where
                // the list is in guest memory, as the real handler calls it there (only when
                // the list is in memory: a list built into the disc's main.dol)
                size_t n = lo;
                if (i + 1 + n > m_lines.size()) { unsupported("execute assembly runs past the end of the code"); continue; }
                if (!m_mem.execute)
                {
                    unsupported("execute assembly every frame (C0) can't run here");
                    continue;
                }
                if (!m_inGuest)
                {
                    // (the list didn't fit in the code handler's area next to the inserted codes)
                    unsupported("execute assembly every frame (C0): the enabled codes are too long to put in memory "
                                "(at most " + std::to_string((kGeckoListEnd - m_listBase) / 8 - 1) + " lines)");
                    continue;
                }
                if (act) m_mem.execute(m_listBase + 8 * (uint32_t)(i + 1));
                i += 1 + n;
                continue;
            }
            if (op == 0xC2)
            {
                // insert assembly: compiled into the game at build time (tools/gecko.py); reaching
                // it with the execution on turns it on, like the real handler writing the branch
                size_t n = lo;
                if (i + 1 + n > m_lines.size()) { unsupported("insert assembly runs past the end of the code"); continue; }
                m_work += 8 * n;
                if (act)
                {
                    uint32_t addr = ptr + off;
                    // C2 into code the codes put in memory themselves (run by the interpreter;
                    // Project+ hooks 80585540 that way), or at an address the build couldn't know
                    // (D2 at the pointer, C2 after a code changed the base address): in memory,
                    // as the real handler does it
                    bool runtimeAddr = (ct & 0x10) || m_ba != 0x80000000;
                    if (n && m_mem.isCode && (runtimeAddr || !m_mem.isCode(addr))) InsertInMemory(addr, i, n, c, out);
                    std::vector<uint32_t> w(2 * n);
                    for (size_t k = 0; k < 2 * n; k++) w[k] = word(k);
                    if (m_mem.hookOn) m_mem.hookOn(Gecko_HookKey(addr, w.data(), w.size()));
                }
                i += 1 + n;
                continue;
            }
            if (op == 0xC6)
            {
                // branch write "b Y" at ba/po + ______: a write into the game's code
                if (act)
                {
                    uint32_t addr = ptr + off;
                    WriteValue(c, addr, 4, 0x48000000 | ((lo - addr) & 0x03FFFFFC), out);
                }
                i++;
                continue;
            }
            if (op == 0xCC)
            {
                // on/off switch, state in its own line: bit 0 on, bit 1 the execution was off since
                // the last toggle. Each time the execution comes back on, the switch toggles; it
                // then sets the execution to its state. Runs whether the execution is on or off.
                uint32_t s = lo;
                if (!act) s |= 2;
                else
                {
                    if (s & 2) s = (s ^ 1) & ~2u;
                    if (m_ifs.empty()) m_ifs.push_back(s & 1);
                    else m_ifs.back() = (s & 1) != 0;
                }
                if (s != lo) SetLine(i, (uint64_t)hi << 32 | s);
                i++;
                continue;
            }
            if (op == 0xCE)
            {
                // if XXXX0000 <= ba/po < YYYY0000 (never when XXXX >= YYYY); T = 1: endif first
                if (hi & 1) PopIfs(1);
                uint32_t a = lo & 0xFFFF0000, b = lo << 16;
                PushIf(a < b && ptr >= a && ptr < b);
                i++;
                continue;
            }
            unsupported(std::format("code type {:02X} is not a Gecko code type", ct));
        }
        else
        {
            // ---------------------------------------------------------------- terminators, F codes
            uint32_t op = ct & 0xFE;
            if (op == 0xE0 || op == 0xE2)
            {
                if (op == 0xE0) m_ifs.clear();
                else if (((hi >> 20) & 0xF) == 1)
                {
                    // else: end VV ifs, then turn the innermost one over
                    PopIfs((int)(hi & 0xFF));
                    if (!m_ifs.empty()) m_ifs.back() = !m_ifs.back();
                }
                else PopIfs(std::max(1u, hi & 0xFF));
                if (lo >> 16) m_ba = lo & 0xFFFF0000;
                if (lo & 0xFFFF) m_po = lo << 16;
                i++;
            }
            else if (op == 0xF0) break;   // end of the code list
            else if (op == 0xF2 || op == 0xF4)
            {
                // insert assembly with a 16-bit XOR checksum: F2______ YYZZZZNN (F4: po). Like
                // C2 when the YY halfwords after (YY > 0) or before (YY < 0) ba/po + ______ XOR to
                // ZZZZ. Whether the halfword at the address itself counts isn't documented
                // clearly; either reading turns it on.
                size_t n = lo & 0xFF;
                if (i + 1 + n > m_lines.size()) { unsupported("insert assembly runs past the end of the code"); continue; }
                m_work += 8 * n;
                if (act)
                {
                    uint32_t addr = (op == 0xF4 ? m_po : m_ba) + off;
                    int yy = (int8_t)(lo >> 24);
                    uint32_t want = (lo >> 8) & 0xFFFF;
                    auto xorFrom = [&](int64_t first, int step, int count) {
                        uint32_t x = 0, v;
                        for (int k = 0; k < count; k++)
                        {
                            uint32_t a = (uint32_t)(first + (int64_t)step * k);
                            if (!Gecko_ValidAddress(a, 2)) return 0x10000u;   // never matches
                            v = m_mem.read16(a);
                            x ^= v;
                        }
                        return x;
                    };
                    int count = yy < 0 ? -yy : yy, step = yy < 0 ? -2 : 2;
                    bool ok = xorFrom(addr, step, count) == want || xorFrom((int64_t)addr + step, step, count) == want;
                    // F4 (at the pointer, an address the build couldn't know): in memory
                    if (ok && op == 0xF4 && n) InsertInMemory(addr, i, n, c, out);
                    if (ok)
                    {
                        std::vector<uint32_t> w(2 * n);
                        for (size_t k = 0; k < 2 * n; k++) w[k] = word(k);
                        if (m_mem.hookOn) m_mem.hookOn(Gecko_HookKey(addr, w.data(), w.size()));
                    }
                    else Report(c, std::format("checksum at {:08X} doesn't match: not inserted (as on a console)", addr), out);
                }
                i += 1 + n;
            }
            else if (op == 0xF6)
            {
                // F60000NN XXXXYYYY + NN lines: an if. Searches XXXX0000-YYYY0000 (XXXX = 8000:
                // from 80003000) for the NN lines' words once; found: po = there and the line
                // becomes F60003NN <address>; not found: false, F60001NN XXXXYYYY
                size_t n = hi & 0xFF;
                if (i + 1 + n > m_lines.size()) { unsupported("search runs past the end of the code"); continue; }
                uint32_t state = (hi >> 8) & 0xFF;
                bool cond = false;
                if (act)
                {
                    if (state == 0)
                    {
                        uint32_t from = (lo >> 16) == 0x8000 ? 0x80003000 : lo & 0xFFFF0000, to = lo << 16;
                        std::vector<uint32_t> w(2 * n);
                        for (size_t k = 0; k < 2 * n; k++) w[k] = word(k);
                        uint32_t found = 0;
                        if (!w.empty() && to > from && Gecko_ValidAddress(from, to - from))
                        {
                            uint32_t len = 4 * (uint32_t)w.size();
                            for (uint32_t a = from; a + len <= to && !found; a += 4)
                            {
                                if (m_mem.read32(a) != w[0]) continue;
                                size_t k = 1;
                                while (k < w.size() && m_mem.read32(a + 4 * (uint32_t)k) == w[k]) k++;
                                if (k == w.size()) found = a;
                            }
                        }
                        else Report(c, std::format("search range {:08X}-{:08X} is not in the console's memory", from, to), out);
                        if (found) SetLine(i, (uint64_t)((hi & 0xFF0000FFu) | 0x0300u) << 32 | found);
                        else SetLine(i, (uint64_t)((hi & 0xFF0000FFu) | 0x0100u) << 32 | lo);
                        state = found ? 3 : 1;
                        lo = found ? found : lo;
                    }
                    if (state == 3) { m_po = lo; cond = true; }
                }
                PushIf(cond);
                i += 1 + n;
            }
            else { unsupported(std::format("code type {:02X} is not a Gecko code type", ct)); }
        }
    }
    return out;
}
