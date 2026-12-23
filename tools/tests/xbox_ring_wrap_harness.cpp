// SPDX-License-Identifier: GPL-3.0-or-later
// Behaviour harness for toolkit patch 0041 (cores/xbox/patches/0041-scan-the-whole-lap-at-a-ring-wrap.patch),
// run by tools/tests/test_xbox_ring_wrap_patch.py. The test cuts the code the patch adds out of it into
// ring_funcs.inc next to this file and builds both together; the stubs below stand in for the toolkit.
//
// A title's Direct3D writes commands into a ring in guest memory and "kicks" by moving PUT. Here a writer
// does the same into a fake memory: batches tagged with a running number (a NOP whose parameter is the tag,
// inline "vertex" words that look like JUMP, RETURN and old-style JUMP words, a draw), a JUMP back to the
// ring's start when a batch no longer fits, kicks at irregular places. Before it starts, the ring is filled
// with an older lap's batches (tags >= 0x40000000), as real memory would be. For every kick the harness asks
// nv2a_pb_kick_segments for the pieces, walks them the way the toolkit's segment scan does (stopping at a
// top-level JUMP, stepping over parameters) and collects the tags. Every tag written must come out once and
// in order, and no stale tag ever. "Mixed" laps add a top-level CALL and a stray RETURN, and a 1100-parameter
// non-increasing method full of JUMP/CALL/RETURN-looking words, before each batch; other laps kick exactly at
// the JUMP's target, or run in a ring the title restarted higher up by writing GET. Then the cases where a
// JUMP-looking word is NOT the wrap (the previous PUT inside a split inline array, a second wrap going
// elsewhere, a JUMP out of the ring): the pieces must be exactly main's old guesses, and nothing outside the
// ring is read.
#include <cstdint>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <vector>

#define PB_PHYS_MASK 0x0FFFFFFCu
#define PB_RAM_BYTES (64u * 1024u * 1024u)
static ptrdiff_t xbox_GetMemoryOffset(void) { return 0; }      // (pb_read_guest: never called here)
static void nv2a_pb_scan_segment(uint32_t, uint32_t) {}          // (nv2a_pb_scan_kick: never called here)
#include "ring_funcs.inc"

static const uint32_t R0 = 0x00100000u, R1 = 0x00140000u;     // the ring: 256 KB of physical memory
static const uint32_t SUB = 0x00150000u;                      // where the lap's CALL points (never read)
static std::vector<uint32_t> mem((R1 - R0) / 4 + 64);
static int fails, outside;

static uint32_t rd(uint32_t phys)
{
    if (phys < R0 || phys >= R0 + mem.size() * 4) { outside++; return 0; }
    return mem[(phys - R0) / 4];
}
static void wr(uint32_t phys, uint32_t v) { mem[(phys - R0) / 4] = v; }
static uint32_t hdr(uint32_t method, uint32_t count) { return count << 18 | method; }

// One batch at pos: NOP(tag), 3 inline words that decode as commands if read as headers, a draw. 10 words.
static uint32_t batch(uint32_t pos, uint32_t tag)
{
    const uint32_t w[] = {hdr(0x0100, 1), tag, hdr(0x1818, 3), 0x3F800001u, 0x00020000u, 0x20000004u,
                          hdr(0x17FC, 1), 6, hdr(0x17FC, 1), 0};
    for (uint32_t i = 0; i < 10; i++) wr(pos + 4 * i, w[i]);
    return pos + 40;
}

// A mixed batch: a top-level CALL and a stray RETURN, a non-increasing method of 1100 parameters (more than
// 10 bits of count) that look like JUMP / old-style JUMP / CALL / RETURN words, then a batch.
static const uint32_t MIXED = 4 * (2 + 1 + 1100) + 40;
static uint32_t mixed(uint32_t pos, uint32_t tag)
{
    wr(pos, SUB | 2u);
    wr(pos + 4, 0x00020000u);
    wr(pos + 8, 0x40000000u | hdr(0x1818, 1100));
    const uint32_t looks[] = {R0 | 1u, 0x20000000u | R0, (R0 + 8) | 2u, 0x00020000u};
    for (uint32_t i = 0; i < 1100; i++) wr(pos + 12 + 4 * i, looks[i % 4]);
    return batch(pos + 12 + 4 * 1100, tag);
}

// The segment scan's walk of [a, b): tags of NOPs, stopping at a top-level JUMP.
static void walk(uint32_t a, uint32_t b, std::vector<uint32_t> &tags)
{
    while (a < b) {
        uint32_t w = rd(a);
        a += 4;
        if ((w & 3u) == 1u || (w & 0xE0000003u) == 0x20000000u) return;
        if ((w & 3u) == 2u || (w & 0xFFFF0003u) == 0x00020000u) continue;
        if ((w & 0x00030003u) == 0u) {
            uint32_t n = (w >> 18) & 0x7FFu;
            for (uint32_t i = 0; i < n && a < b; i++, a += 4)
                if ((w & 0x1FFCu) == 0x0100u) tags.push_back(rd(a));
            continue;
        }
    }
}

struct Ack {                               // what xbox_memory_layout.c's ack thread keeps (and the patch's state)
    Nv2aPbRing ring = {};
    uint32_t last_put = 0, get_written = 0xFFFFFFFFu, get = 0;
    std::vector<uint32_t> tags;
    void kick(uint32_t put)
    {
        uint32_t seg[2][2];
        int moved = get_written != 0xFFFFFFFFu && get != get_written;
        int n = nv2a_pb_kick_segments(rd, &ring, last_put, put, moved, get, seg);
        for (int i = 0; i < n; i++) walk(seg[i][0], seg[i][1], tags);
        get = get_written = put;           // "consumed"
        last_put = put;
    }
};

static void expect(const char *what, const std::vector<uint32_t> &got, uint32_t first, uint32_t count)
{
    bool ok = got.size() == count;
    for (uint32_t i = 0; ok && i < count; i++) ok = got[i] == first + i;
    if (!ok) {
        fails++;
        uint32_t stale = 0;
        for (uint32_t t : got) stale += t >= 0x40000000u;
        std::printf("FAIL %s: %u tags out (%u stale), want %u\n", what, (unsigned)got.size(), stale, count);
    } else
        std::printf("ok   %s: %u tags\n", what, count);
}

static void stale_fill()
{
    uint32_t p = R0, t = 0x40000000u;
    while (p + 44 <= R1) p = batch(p, t++);
    wr(p, R0 | 1u);
}

enum { NEW_JUMP = 0, OLD_JUMP = 1, MIX = 2, AT_TARGET = 4 };

// Laps of batches in the ring [S, R1), kicks every `every` batches (varied by `jitter`). S above R0: the title
// first kicked lower down, then restarted the ring at S by writing GET.
static void laps(const char *what, int nlaps, uint32_t every, uint32_t jitter, int how, uint32_t S = R0)
{
    stale_fill();
    Ack a;
    uint32_t pos = R0;
    for (int i = 0; i < 3; i++)            // consumed before the harness looks: the lowest PUT seen is past
        pos = batch(pos, 0xA0000000u + i); // the ring's start, so "lowest PUT" is not where a lap starts
    a.kick(pos);                           // the first kick only starts things off
    if (S != R0) {                         // the title restarts the ring higher up
        a.kick(pos = batch(pos, 0xA0000010u));
        a.get = pos = S;
        a.tags.clear();                    // (only the laps count)
    }
    uint32_t tag = 1, written = 0, lap = 0, since = 0, rnd = 12345;
    const uint32_t size = how & MIX ? MIXED : 40;
    while (lap < (uint32_t)nlaps) {
        if (pos + size + 4 > R1) {         // no room: JUMP back
            wr(pos, how & OLD_JUMP ? (0x20000000u | S) : (S | 1u));
            pos = S;
            lap++;
            if (how & AT_TARGET) a.kick(pos);   // PUT exactly at the JUMP's target
        }
        pos = how & MIX ? mixed(pos, tag++) : batch(pos, tag++);
        written++;
        rnd = rnd * 1103515245u + 12345u;
        if (++since >= every + (rnd >> 16) % (jitter + 1)) { a.kick(pos); since = 0; }
    }
    a.kick(pos);
    expect(what, a.tags, 1, written);
}

// A wrap kick (PUT from last to put) where the first JUMP-looking word after `last` is `word`; the real lap-end
// JUMP (to R0) sits further on. `wrap_to` is what the last wrap took. Must give exactly the old guesses.
static void fake(const char *what, uint32_t word, uint32_t wrap_to, bool want_old)
{
    const uint32_t last = 0x00120000u, put = 0x00100200u, lo = 0x00100040u, hi = 0x00128000u, jump = 0x00130000u;
    uint32_t seg[2][2];
    Nv2aPbRing r = {lo, hi, wrap_to, 0};
    for (uint32_t p = last; p < jump; p += 4) wr(p, 0);   // (NOPs of no method: header 0, count 0)
    wr(last, word);
    wr(jump, R0 | 1u);
    int n = nv2a_pb_kick_segments(rd, &r, last, put, 0, 0, seg);
    bool old = n == 2 && seg[0][0] == last && seg[0][1] == hi && seg[1][0] == lo && seg[1][1] == put;
    bool lap = n == 1 && seg[0][0] == R0 && seg[0][1] == put && r.wrap_to == R0;   // (the JUMP is at `last` itself)
    bool ok = want_old ? old && r.wrap_to == wrap_to : lap;
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) { fails++; std::printf("     %d pieces:", n); for (int i = 0; i < n; i++) std::printf(" [%08x,%08x)", seg[i][0], seg[i][1]); std::printf("\n"); }
}

static void not_the_wrap()
{
    // the previous PUT inside a split inline array: a parameter that decodes as a JUMP
    fake("split array, parameter = JUMP into the ring above the lowest PUT", (R0 + 0x100u) | 1u, R0, true);
    fake("split array, parameter = JUMP into the ring above the lowest PUT, first wrap", (R0 + 0x100u) | 1u, 0, true);
    fake("split array, parameter = JUMP below the ring", (R0 - 0x1000u) | 1u, R0, true);
    fake("split array, parameter = old-style JUMP to 4 (like 0x20000004)", 0x20000004u, R0, true);
    // a second wrap whose JUMP goes somewhere else than the first
    fake("second wrap to another target", (R0 + 0x20u) | 1u, R0, true);
    // a JUMP out of the ring in the middle of a lap
    fake("mid-lap JUMP out of the ring (below it)", 0x00080000u | 1u, R0, true);
    // and the real thing: the same target as the last wrap, or the first wrap to the ring's start
    fake("wrap to the same target as before", R0 | 1u, R0, false);
    fake("first wrap to the ring's start", R0 | 1u, 0, false);
    {   // a refusal for going elsewhere is counted (the toolkit says so once on stderr)
        uint32_t seg[2][2];
        Nv2aPbRing r = {0x00100040u, 0x00128000u, R0, 0};
        wr(0x00120000u, (R0 + 0x20u) | 1u);
        nv2a_pb_kick_segments(rd, &r, 0x00120000u, 0x00100200u, 0, 0, seg);
        std::printf("%s a JUMP refused for going elsewhere is counted\n", r.refused == 1 ? "ok  " : "FAIL");
        fails += r.refused != 1;
    }
    {   // a ring restart through GET forgets the last wrap's target and starts the bounds again
        uint32_t seg[2][2];
        Nv2aPbRing r = {0x00100040u, 0x00128000u, R0, 0};
        nv2a_pb_kick_segments(rd, &r, 0x00120000u, 0x00110200u, 1, 0x00110000u, seg);
        bool ok = r.wrap_to == 0 && r.put_lo == 0x00110000u && r.put_hi == 0x00110200u;
        std::printf("%s restart through GET forgets the last wrap's target and the old bounds\n", ok ? "ok  " : "FAIL");
        fails += !ok;
    }
}

int main()
{
    laps("three laps, new-style JUMP, kicks every 7-12 batches", 3, 7, 5, NEW_JUMP);
    laps("three laps, old-style JUMP", 3, 7, 5, OLD_JUMP);
    laps("five laps, kicks every 50-130 batches", 5, 50, 80, NEW_JUMP);
    laps("four mixed laps (CALL, RETURN, 1100-word non-increasing method), kicks every 1-3", 4, 1, 2, MIX);
    laps("three laps, a kick exactly at each JUMP's target", 3, 7, 5, NEW_JUMP | AT_TARGET);
    laps("three laps in a ring restarted higher up through GET", 3, 7, 5, NEW_JUMP, R0 + 0x10000u);
    laps("three mixed old-style laps in a restarted ring, kicks at the target", 3, 1, 2, MIX | OLD_JUMP | AT_TARGET, R0 + 0x10000u);

    {   // a kick that ends exactly at the JUMP, then the next lap
        stale_fill();
        Ack a; a.kick(R0);
        uint32_t pos = R0, tag = 1, n = 0;
        while (pos + 44 <= R1) { pos = batch(pos, tag++); n++; }
        wr(pos, R0 | 1u);
        a.kick(pos);                       // PUT at the JUMP
        pos = batch(R0, tag++); n++;
        pos = batch(pos, tag++); n++;
        a.kick(pos);
        expect("PUT exactly at the JUMP", a.tags, 1, n);
    }
    {   // the title restarts the ring by writing GET (no JUMP): only what it wrote after the restart
        stale_fill();
        Ack a; a.kick(R0);
        uint32_t pos = R0, tag = 1, n = 0;
        for (int i = 0; i < 100; i++) { pos = batch(pos, tag++); n++; }
        a.kick(pos);
        a.get = R0 + 0x400;                // restart at the ring's start + 1 KB (the old lap's words are still after PUT)
        pos = a.get;
        for (int i = 0; i < 5; i++) { pos = batch(pos, tag++); n++; }
        a.kick(pos);
        expect("ring restarted through GET, PUT below the last", a.tags, 1, n);
    }
    {   // a restart through GET ahead of the last PUT, PUT going forward of it: not the bytes in between
        stale_fill();
        Ack a; a.kick(R0);
        uint32_t pos = R0, tag = 1, n = 0;
        for (int i = 0; i < 100; i++) { pos = batch(pos, tag++); n++; }
        a.kick(pos);
        a.get = pos + 0x1000;
        pos = a.get;
        for (int i = 0; i < 5; i++) { pos = batch(pos, tag++); n++; }
        a.kick(pos);
        expect("ring restarted through GET ahead of the last PUT, PUT forward", a.tags, 1, n);
    }
    {   // no JUMP to be found (words that decode as nothing): the old guesses, exactly
        uint32_t seg[2][2];
        Nv2aPbRing r = {0x00100040u, 0x00130000u, 0, 0};
        for (uint32_t p = 0x00120000u; p < 0x00120000u + 4 * 200; p += 4) wr(p, 0x00000003u);
        int n = nv2a_pb_kick_segments(rd, &r, 0x00120000u, 0x00100100u, 0, 0, seg);
        bool ok = n == 2 && seg[0][0] == 0x00120000u && seg[0][1] == 0x00130000u
                  && seg[1][0] == 0x00100040u && seg[1][1] == 0x00100100u;
        std::printf("%s no JUMP: the old guesses\n", ok ? "ok  " : "FAIL");
        fails += !ok;
    }
    {   // a JUMP whose target lies past PUT is no wrap to this PUT: the old guesses
        uint32_t seg[2][2];
        Nv2aPbRing r = {0x00100040u, 0x00130000u, 0, 0};
        wr(0x00121000u, 0x00110000u | 1u);
        int n = nv2a_pb_kick_segments(rd, &r, 0x00121000u, 0x00100100u, 0, 0, seg);
        bool ok = n == 2 && seg[0][1] == 0x00130000u && seg[1][0] == 0x00100040u;
        std::printf("%s JUMP target past PUT: the old guesses\n", ok ? "ok  " : "FAIL");
        fails += !ok;
    }
    {   // plain cases: no movement, a forward kick
        uint32_t seg[2][2];
        Nv2aPbRing r = {0x00100000u, 0x00110000u, 0, 0};
        bool ok = nv2a_pb_kick_segments(rd, &r, 0x00101000u, 0x00101000u, 0, 0, seg) == 0
                  && nv2a_pb_kick_segments(rd, &r, 0, 0x00101000u, 0, 0, seg) == 0
                  && nv2a_pb_kick_segments(rd, &r, 0x00101000u, 0x00102000u, 0, 0, seg) == 1
                  && seg[0][0] == 0x00101000u && seg[0][1] == 0x00102000u;
        std::printf("%s no movement / forward kick\n", ok ? "ok  " : "FAIL");
        fails += !ok;
    }
    not_the_wrap();
    if (outside) { std::printf("FAIL %d reads outside the ring\n", outside); fails++; }
    std::printf("%s: %d failed\n", fails ? "FAILED" : "PASSED", fails);
    return fails ? 1 : 0;
}
