// SPDX-License-Identifier: GPL-3.0-or-later
// Checks RecompArch's SPU instructions (runtime/ps3/spu) against "SPU Instruction Set Architecture" v1.2.
//
//   spu_test [rounds]     rounds: random cases per instruction, at least 300, default 2000. Prints how many checks ran and failed; ends with 1 if any did.
//   Build: g++ -std=c++20 -O2 -I runtime tools/ps3_test/spu_test.cpp -o spu_test      (clang++ and clang-cl /std:c++20 /EHsc too)
//
// Where the expected values come from, never from the code under test:
//   - "hand" checks: worked out by hand from the document's text;
//   - whole numbers: a second calculation on 16 single bytes and 128 single bits, with 64-bit sums, remainders and divisions
//     where the code uses words, masks and shifts;
//   - floating point: exact fixed-point numbers of 640 or 4352 bits. Results are found by comparing the exact value with the numbers next to it.
//   - the opcodes: a second table in this file, typed from a separate reading of the document.
#include "ps3/spu/spu_interpreter.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cfenv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#if defined(__x86_64__) || defined(_M_X64)
#include <xmmintrin.h>
#endif

using namespace ps3::spu;
using u8 = std::uint8_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using i64 = std::int64_t;

// ---------------------------------------------------------------- counting
static u64 g_checks = 0, g_failed = 0;
static std::map<std::string, u64> g_runs;  // per instruction

static bool check(bool ok, const std::string& what) {
  ++g_checks;
  if (!ok && ++g_failed <= 40) std::printf("FAIL %s\n", what.c_str());
  return ok;
}

// ---------------------------------------------------------------- random numbers and awkward values
static u64 g_seed = 0x243f6a8885a308d3ull;
static u64 rnd() {
  g_seed ^= g_seed << 13;
  g_seed ^= g_seed >> 7;
  g_seed ^= g_seed << 17;
  return g_seed * 0x2545f4914f6cdd1dull;
}
static u32 rnd32() { return static_cast<u32>(rnd() >> 32); }
// Never two draws in one expression outside braces: C++ leaves their order open, and the inputs would differ between compilers.
static u32 below(u32 n) { return static_cast<u32>((rnd() >> 32) % n); }

using Bytes = std::array<u8, 16>;  // a register as the console's 16 bytes

static Bytes bytesOf(const Quad& q) {
  Bytes b{};
  for (int i = 0; i < 16; ++i) b[i] = static_cast<u8>(q.word[i / 4] / (1u << (8 * (3 - i % 4))) % 256);
  return b;
}
static Quad quadOf(const Bytes& b) {
  Quad q{};
  for (int i = 0; i < 16; ++i) q.word[i / 4] = q.word[i / 4] * 256 + b[i];
  return q;
}
static std::string hex(const Bytes& b) {
  std::string s;
  char t[4];
  for (int i = 0; i < 16; ++i) {
    std::snprintf(t, sizeof t, "%02x", b[i]);
    s += t;
    if (i % 4 == 3 && i != 15) s += '_';
  }
  return s;
}
static std::string hex(const Quad& q) { return hex(bytesOf(q)); }
static Quad Q(u32 a, u32 b, u32 c, u32 d) { return {{a, b, c, d}}; }

static Quad awkward() {
  static const u32 bytes[] = {0x00, 0x01, 0x7f, 0x80, 0x81, 0xfe, 0xff, 0x10, 0x1f, 0xc0, 0xe0};
  static const u32 halves[] = {0x0000, 0x0001, 0x7fff, 0x8000, 0x8001, 0xffff, 0xfffe, 0x00ff, 0xff00, 0x0010, 0x0020};
  static const u32 words[] = {0x00000000, 0x00000001, 0x7fffffff, 0x80000000, 0x80000001, 0xffffffff, 0xfffffffe, 0x0000ffff, 0xffff0000, 0x00008000, 0x00007fff, 0x00000020, 0x00000040};
  Quad q{};
  const u32 kind = below(5);
  for (int i = 0; i < 4; ++i) {
    u32 v = rnd32();
    if (kind == 1) v = words[v % 13];
    if (kind == 2) v = halves[v % 11] << 16 | halves[v / 11 % 11];
    if (kind == 3) v = bytes[v % 11] << 24 | bytes[v / 11 % 11] << 16 | bytes[v / 121 % 11] << 8 | bytes[v / 1331 % 11];
    if (kind == 4) v = v % 200;
    q.word[i] = v;
  }
  return q;
}

// ---------------------------------------------------------------- opcodes, from the second reading
struct Code {
  const char* name;
  const char* bits;
};
static const Code kCodes[] = {
    {"lqd", "00110100"}, {"lqx", "00111000100"}, {"lqa", "001100001"}, {"lqr", "001100111"}, {"stqd", "00100100"}, {"stqx", "00101000100"},
    {"stqa", "001000001"}, {"stqr", "001000111"}, {"cbd", "00111110100"}, {"cbx", "00111010100"}, {"chd", "00111110101"}, {"chx", "00111010101"},
    {"cwd", "00111110110"}, {"cwx", "00111010110"}, {"cdd", "00111110111"}, {"cdx", "00111010111"}, {"ilh", "010000011"}, {"ilhu", "010000010"},
    {"il", "010000001"}, {"ila", "0100001"}, {"iohl", "011000001"}, {"fsmbi", "001100101"}, {"ah", "00011001000"}, {"ahi", "00011101"},
    {"a", "00011000000"}, {"ai", "00011100"}, {"sfh", "00001001000"}, {"sfhi", "00001101"}, {"sf", "00001000000"}, {"sfi", "00001100"},
    {"addx", "01101000000"}, {"cg", "00011000010"}, {"cgx", "01101000010"}, {"sfx", "01101000001"}, {"bg", "00001000010"}, {"bgx", "01101000011"},
    {"mpy", "01111000100"}, {"mpyu", "01111001100"}, {"mpyi", "01110100"}, {"mpyui", "01110101"}, {"mpya", "1100"}, {"mpyh", "01111000101"},
    {"mpys", "01111000111"}, {"mpyhh", "01111000110"}, {"mpyhha", "01101000110"}, {"mpyhhu", "01111001110"}, {"mpyhhau", "01101001110"},
    {"clz", "01010100101"}, {"cntb", "01010110100"}, {"fsmb", "00110110110"}, {"fsmh", "00110110101"}, {"fsm", "00110110100"}, {"gbb", "00110110010"},
    {"gbh", "00110110001"}, {"gb", "00110110000"}, {"avgb", "00011010011"}, {"absdb", "00001010011"}, {"sumb", "01001010011"}, {"xsbh", "01010110110"},
    {"xshw", "01010101110"}, {"xswd", "01010100110"}, {"and", "00011000001"}, {"andc", "01011000001"}, {"andbi", "00010110"}, {"andhi", "00010101"},
    {"andi", "00010100"}, {"or", "00001000001"}, {"orc", "01011001001"}, {"orbi", "00000110"}, {"orhi", "00000101"}, {"ori", "00000100"},
    {"orx", "00111110000"}, {"xor", "01001000001"}, {"xorbi", "01000110"}, {"xorhi", "01000101"}, {"xori", "01000100"}, {"nand", "00011001001"},
    {"nor", "00001001001"}, {"eqv", "01001001001"}, {"selb", "1000"}, {"shufb", "1011"}, {"shlh", "00001011111"}, {"shlhi", "00001111111"},
    {"shl", "00001011011"}, {"shli", "00001111011"}, {"shlqbi", "00111011011"}, {"shlqbii", "00111111011"}, {"shlqby", "00111011111"},
    {"shlqbyi", "00111111111"}, {"shlqbybi", "00111001111"}, {"roth", "00001011100"}, {"rothi", "00001111100"}, {"rot", "00001011000"},
    {"roti", "00001111000"}, {"rotqby", "00111011100"}, {"rotqbyi", "00111111100"}, {"rotqbybi", "00111001100"}, {"rotqbi", "00111011000"},
    {"rotqbii", "00111111000"}, {"rothm", "00001011101"}, {"rothmi", "00001111101"}, {"rotm", "00001011001"}, {"rotmi", "00001111001"},
    {"rotqmby", "00111011101"}, {"rotqmbyi", "00111111101"}, {"rotqmbybi", "00111001101"}, {"rotqmbi", "00111011001"}, {"rotqmbii", "00111111001"},
    {"rotmah", "00001011110"}, {"rotmahi", "00001111110"}, {"rotma", "00001011010"}, {"rotmai", "00001111010"}, {"heq", "01111011000"},
    {"heqi", "01111111"}, {"hgt", "01001011000"}, {"hgti", "01001111"}, {"hlgt", "01011011000"}, {"hlgti", "01011111"}, {"ceqb", "01111010000"},
    {"ceqbi", "01111110"}, {"ceqh", "01111001000"}, {"ceqhi", "01111101"}, {"ceq", "01111000000"}, {"ceqi", "01111100"}, {"cgtb", "01001010000"},
    {"cgtbi", "01001110"}, {"cgth", "01001001000"}, {"cgthi", "01001101"}, {"cgt", "01001000000"}, {"cgti", "01001100"}, {"clgtb", "01011010000"},
    {"clgtbi", "01011110"}, {"clgth", "01011001000"}, {"clgthi", "01011101"}, {"clgt", "01011000000"}, {"clgti", "01011100"}, {"br", "001100100"},
    {"bra", "001100000"}, {"brsl", "001100110"}, {"brasl", "001100010"}, {"bi", "00110101000"}, {"iret", "00110101010"}, {"bisled", "00110101011"},
    {"bisl", "00110101001"}, {"brnz", "001000010"}, {"brz", "001000000"}, {"brhnz", "001000110"}, {"brhz", "001000100"}, {"biz", "00100101000"},
    {"binz", "00100101001"}, {"bihz", "00100101010"}, {"bihnz", "00100101011"}, {"hbr", "00110101100"}, {"hbra", "0001000"}, {"hbrr", "0001001"},
    {"fa", "01011000100"}, {"dfa", "01011001100"}, {"fs", "01011000101"}, {"dfs", "01011001101"}, {"fm", "01011000110"}, {"dfm", "01011001110"},
    {"fma", "1110"}, {"dfma", "01101011100"}, {"fnms", "1101"}, {"dfnms", "01101011110"}, {"fms", "1111"}, {"dfms", "01101011101"},
    {"dfnma", "01101011111"}, {"frest", "00110111000"}, {"frsqest", "00110111001"}, {"fi", "01111010100"}, {"csflt", "0111011010"},
    {"cflts", "0111011000"}, {"cuflt", "0111011011"}, {"cfltu", "0111011001"}, {"frds", "01110111001"}, {"fesd", "01110111000"},
    {"dfceq", "01111000011"}, {"dfcmeq", "01111001011"}, {"dfcgt", "01011000011"}, {"dfcmgt", "01011001011"}, {"dftsv", "01110111111"},
    {"fceq", "01111000010"}, {"fcmeq", "01111001010"}, {"fcgt", "01011000010"}, {"fcmgt", "01011001010"}, {"fscrwr", "01110111010"},
    {"fscrrd", "01110011000"}, {"stop", "00000000000"}, {"stopd", "00101000000"}, {"lnop", "00000000001"}, {"nop", "01000000001"},
    {"sync", "00000000010"}, {"dsync", "00000000011"}, {"mfspr", "00000001100"}, {"mtspr", "00100001100"}, {"rdch", "00000001101"},
    {"rchcnt", "00000001111"}, {"wrch", "00100001101"}};

static u32 opcodeOf(const std::string& name) {
  static std::map<std::string, u32> codes;
  if (codes.empty()) {
    for (const Code& c : kCodes) {
      u32 v = 0;
      for (int i = 0; i < 32; ++i) v = v * 2 + (i < static_cast<int>(std::strlen(c.bits)) && c.bits[i] == '1' ? 1 : 0);
      codes[c.name] = v;
    }
  }
  const auto it = codes.find(name);
  if (it == codes.end()) {
    std::printf("the test itself asks for an unknown instruction: %s\n", name.c_str());
    std::exit(2);
  }
  return it->second;
}
// Instruction words, by the figures of 2.3. Immediates may be given with their sign.
static u32 rr(const std::string& n, u32 rt, u32 ra, u32 rb) { return opcodeOf(n) + rb * 16384 + ra * 128 + rt; }
static u32 rrr(const std::string& n, u32 rt, u32 ra, u32 rb, u32 rc) { return opcodeOf(n) + rt * 2097152 + rb * 16384 + ra * 128 + rc; }
static u32 ri7(const std::string& n, u32 rt, u32 ra, int i) { return opcodeOf(n) + static_cast<u32>((i + 256) % 128) * 16384 + ra * 128 + rt; }
static u32 ri8(const std::string& n, u32 rt, u32 ra, int i) { return opcodeOf(n) + static_cast<u32>(i) * 16384 + ra * 128 + rt; }
static u32 ri10(const std::string& n, u32 rt, u32 ra, int i) { return opcodeOf(n) + static_cast<u32>((i + 1024) % 1024) * 16384 + ra * 128 + rt; }
static u32 ri16(const std::string& n, u32 rt, int i) { return opcodeOf(n) + static_cast<u32>((i + 65536) % 65536) * 128 + rt; }
static u32 ri18(const std::string& n, u32 rt, u32 i) { return opcodeOf(n) + i * 128 + rt; }

// ---------------------------------------------------------------- a machine with a door that keeps notes
struct TestDoor final : Door {
  ChannelReply reply = ChannelReply::Taken;
  Quad toRead{};
  Quad written{};
  u32 count = 0;
  int channel = -1;
  int reads = 0, writes = 0, counts = 0;
  bool event = false;
  Quad leftover{};  // what a door may leave in `value` although it says NotNow
  ChannelReply readChannel(Spu&, unsigned c, Quad& v) override {
    ++reads;
    channel = static_cast<int>(c);
    v = reply == ChannelReply::Taken ? toRead : leftover;
    return reply;
  }
  ChannelReply writeChannel(Spu& spu, unsigned c, const Quad& v) override {
    ++writes;
    channel = static_cast<int>(c);
    if (reply == ChannelReply::Taken) {
      written = v;
      if (c == 14) spu.interruptReturn = v.word[0];  // the channel p.252 names
    }
    return reply;
  }
  u32 channelCount(Spu&, unsigned c) override {
    ++counts;
    channel = static_cast<int>(c);
    return count;
  }
  bool eventWaiting(Spu&) override { return event; }
};

static constexpr u32 kStore = 262144;
struct Machine {
  alignas(16) u8 store[kStore];
  Spu spu;
  TestDoor door;
  Machine() {
    for (u32 i = 0; i < kStore; ++i) store[i] = static_cast<u8>(rnd());
    spu.localStore = store;
    spu.door = &door;
  }
  void scramble() {
    for (auto& r : spu.reg) r = awkward();
  }
};
static std::unique_ptr<Machine> g_machine;

struct Snapshot {
  Quad reg[128];
  u32 pc, srr0;
  bool ints;
  Quad status;
};
static Snapshot take(const Spu& s) {
  Snapshot n;
  std::copy(std::begin(s.reg), std::end(s.reg), std::begin(n.reg));
  n.pc = s.pc;
  n.srr0 = s.interruptReturn;
  n.ints = s.interruptsOn;
  n.status = s.floatStatus;
  return n;
}
static bool same(const Snapshot& a, const Spu& s) {
  return std::equal(std::begin(a.reg), std::end(a.reg), std::begin(s.reg)) && a.pc == s.pc && a.srr0 == s.interruptReturn &&
         a.ints == s.interruptsOn && a.status == s.floatStatus;
}
static std::string difference(const Snapshot& want, const Spu& s) {
  std::string t;
  for (int i = 0; i < 128; ++i)
    if (!(want.reg[i] == s.reg[i])) t += " r" + std::to_string(i) + " is " + hex(s.reg[i]) + " not " + hex(want.reg[i]);
  if (want.pc != s.pc) t += " pc is " + std::to_string(s.pc) + " not " + std::to_string(want.pc);
  if (want.srr0 != s.interruptReturn) t += " srr0";
  if (want.ints != s.interruptsOn) t += " interrupts";
  if (!(want.status == s.floatStatus)) t += " status is " + hex(s.floatStatus) + " not " + hex(want.status);
  return t;
}

// Every instruction's function, as a translator calls it.
struct Function {
  Operation run;
  PcUse pc;
};
static const std::map<std::string, Function>& functions() {
  static const std::map<std::string, Function> all = {
#define SPU_INSTRUCTION(function, name, opcode, bits, format, pc, page) {name, {function, PcUse::pc}},
#include "ps3/spu/spu_instructions.def"
#undef SPU_INSTRUCTION
  };
  return all;
}

// Runs one word and compares the whole state: nothing else may have changed. Both ways to run it, the interpreter's and the direct call
// of a translator, must end in the same state.
static bool expectRun(const std::string& name, u32 word, const Snapshot& want, Answer answer = {}, const std::string& note = "") {
  Spu& s = g_machine->spu;
  Spu direct = s;
  TestDoor itsDoor = g_machine->door;
  direct.door = &itsDoor;
  const Answer got = execute(s, word);
  ++g_runs[name];
  const Function& f = functions().at(name);
  const Answer called = f.run(direct, word);
  if (f.pc != PcUse::SETS && called.outcome == Outcome::Done) direct.pc = (direct.pc + 4) % 262144;
  check(called == got && same(take(s), direct), name + " called directly differs from the interpreter:" + difference(take(s), direct));
  const bool ok = got == answer && same(want, s);
  char w[16];
  std::snprintf(w, sizeof w, "%08x", word);
  return check(ok, ok ? "" : name + " " + w + " " + note + (got == answer ? "" : " answer " + std::to_string(int(got.outcome))) + difference(want, s));
}

// ---------------------------------------------------------------- the second calculation for whole numbers
struct In {
  Bytes a, b, c, t;
  int imm;  // with its sign, where the document extends it
};
// Slots of `size` bytes as plain numbers.
static i64 get(const Bytes& q, int size, int slot) {
  i64 v = 0;
  for (int i = 0; i < size; ++i) v = v * 256 + q[slot * size + i];
  return v;
}
static i64 signedGet(const Bytes& q, int size, int slot) {
  const i64 v = get(q, size, slot), full = i64{1} << (8 * size);
  return v >= full / 2 ? v - full : v;
}
static void put(Bytes& q, int size, int slot, i64 v) {
  for (int i = size - 1; i >= 0; --i) {
    const i64 r = ((v % 256) + 256) % 256;
    q[slot * size + i] = static_cast<u8>(r);
    v = (v - r) / 256;
  }
}
static bool bitOf(const Bytes& q, int bit) { return q[bit / 8] / (1 << (7 - bit % 8)) % 2 != 0; }
static void setBit(Bytes& q, int bit, bool on) {
  if (on) q[bit / 8] = static_cast<u8>(q[bit / 8] + (1 << (7 - bit % 8)));
}
using Slot = std::function<i64(const In&, int)>;
static std::function<Bytes(const In&)> slots(int size, Slot f) {
  return [=](const In& in) {
    Bytes r{};
    for (int i = 0; i < 16 / size; ++i) put(r, size, i, f(in, i));
    return r;
  };
}
// Bit by bit: result bit = f(a bit, b bit).
static std::function<Bytes(const In&)> logic(int size, bool immediate, std::function<bool(bool, bool)> f) {
  return [=](const In& in) {
    Bytes other = in.b;
    if (immediate)
      for (int i = 0; i < 16 / size; ++i) put(other, size, i, in.imm);
    Bytes r{};
    for (int i = 0; i < 128; ++i) setBit(r, i, f(bitOf(in.a, i), bitOf(other, i)));
    return r;
  };
}
enum Move { Left, Right, RightSigned, Turn };
// Moves single bits inside slots of `size` bytes. `count` gives the number of places for a slot.
static std::function<Bytes(const In&)> move(int size, Move how, Slot count) {
  return [=](const In& in) {
    Bytes r{};
    const int width = 8 * size;
    for (int s = 0; s < 16 / size; ++s) {
      const int n = static_cast<int>(count(in, s)), start = s * width;
      for (int i = 0; i < width; ++i) {
        const int from = how == Left || how == Turn ? i + n : i - n;
        bool v;
        if (how == Turn) v = bitOf(in.a, start + from % width);
        else if (from >= width) v = false;
        else if (from < 0) v = how == RightSigned && bitOf(in.a, start);
        else v = bitOf(in.a, start + from);
        setBit(r, start + i, v);
      }
    }
    return r;
  };
}
static i64 mod(i64 v, i64 m) { return ((v % m) + m) % m; }
static i64 floorDiv(i64 v, i64 m) { return (v - mod(v, m)) / m; }

enum Shape { sRR, sR, sRRT, sRRR, sRI7, sRI10, sRI16, sRI18, sRI16T };
struct Plain {
  const char* name;
  Shape shape;
  std::function<Bytes(const In&)> f;
};

static i64 all(bool v) { return v ? -1 : 0; }

static std::vector<Plain> plainInstructions() {
  const auto lo = [](const Bytes& q, int i) { return signedGet(q, 2, 2 * i + 1); };
  const auto hi = [](const Bytes& q, int i) { return signedGet(q, 2, 2 * i); };
  const auto ulo = [](const Bytes& q, int i) { return get(q, 2, 2 * i + 1); };
  const auto uhi = [](const Bytes& q, int i) { return get(q, 2, 2 * i); };
  const i64 k32 = i64{1} << 32;
  const auto carry = [](const In& in, int i) { return get(in.t, 4, i) % 2; };
  const auto place = [](bool x, int size) {
    return [=](const In& in) {
      const i64 at = mod(get(in.a, 4, 0) + (x ? get(in.b, 4, 0) : in.imm), 16) / size * size;
      Bytes r{};
      for (int i = 0; i < 16; ++i) r[i] = static_cast<u8>(16 + i);
      const int first = size == 1 ? 3 : size == 2 ? 2 : 0;
      for (int i = 0; i < size; ++i) r[at + i] = static_cast<u8>(first + i);
      return r;
    };
  };
  const auto spread = [](int size, std::function<i64(const In&)> bits) {
    return [=](const In& in) {
      Bytes r{};
      const int n = 16 / size;
      for (int i = 0; i < n; ++i) put(r, size, i, all(bits(in) / (1 << (n - 1 - i)) % 2 != 0));
      return r;
    };
  };
  const auto gather = [](int size) {
    return [=](const In& in) {
      i64 v = 0;
      for (int i = 0; i < 16 / size; ++i) v = v * 2 + get(in.a, size, i) % 2;
      Bytes r{};
      put(r, 4, 0, v);
      return r;
    };
  };
  const auto regCount = [](int size, int m, bool negative) {
    return [=](const In& in, int i) { return mod(negative ? -get(in.b, size, i) : get(in.b, size, i), m); };
  };
  const auto immCount = [](int m, bool negative) { return [=](const In& in, int) { return mod(negative ? -in.imm : in.imm, m); }; };
  // Counts for the whole register, in bits: from bits 29-31, 27-31 or 24-28 of the preferred slot.
  const auto whole = [](int divide, int m, bool negative, int unit) {
    return [=](const In& in, int) {
      const i64 field = get(in.b, 4, 0) / divide % m;
      return mod(negative ? -field : field, m) * unit;
    };
  };
  const auto wholeImm = [](int m, bool negative, int unit) { return [=](const In& in, int) { return mod(negative ? -in.imm : in.imm, m) * unit; }; };
  const auto compare = [](int size, bool isSigned, bool immediate, bool equal) {
    return slots(size, [=](const In& in, int i) {
      const i64 x = isSigned ? signedGet(in.a, size, i) : get(in.a, size, i);
      Bytes other = in.b;
      if (immediate) put(other, size, i, in.imm);
      const i64 y = isSigned ? signedGet(other, size, i) : get(other, size, i);
      return all(equal ? x == y : x > y);
    });
  };
  const auto fAnd = [](bool x, bool y) { return x && y; };
  const auto fOr = [](bool x, bool y) { return x || y; };
  const auto fXor = [](bool x, bool y) { return x != y; };

  return {
      {"cbd", sRI7, place(false, 1)}, {"cbx", sRR, place(true, 1)}, {"chd", sRI7, place(false, 2)}, {"chx", sRR, place(true, 2)},
      {"cwd", sRI7, place(false, 4)}, {"cwx", sRR, place(true, 4)}, {"cdd", sRI7, place(false, 8)}, {"cdx", sRR, place(true, 8)},
      {"ilh", sRI16, slots(2, [](const In& in, int) { return in.imm; })},
      {"ilhu", sRI16, slots(4, [](const In& in, int) { return i64{in.imm} * 65536; })},
      {"il", sRI16, slots(4, [](const In& in, int) { return in.imm; })},
      {"ila", sRI18, slots(4, [](const In& in, int) { return in.imm; })},
      {"iohl", sRI16T, slots(4, [](const In& in, int i) { return get(in.t, 4, i) / 65536 * 65536 + (get(in.t, 4, i) % 65536 | mod(in.imm, 65536)); })},
      {"fsmbi", sRI16, spread(1, [](const In& in) { return mod(in.imm, 65536); })},

      {"ah", sRR, slots(2, [](const In& in, int i) { return get(in.a, 2, i) + get(in.b, 2, i); })},
      {"ahi", sRI10, slots(2, [](const In& in, int i) { return get(in.a, 2, i) + in.imm; })},
      {"a", sRR, slots(4, [](const In& in, int i) { return get(in.a, 4, i) + get(in.b, 4, i); })},
      {"ai", sRI10, slots(4, [](const In& in, int i) { return get(in.a, 4, i) + in.imm; })},
      {"sfh", sRR, slots(2, [](const In& in, int i) { return get(in.b, 2, i) - get(in.a, 2, i); })},
      {"sfhi", sRI10, slots(2, [](const In& in, int i) { return in.imm - get(in.a, 2, i); })},
      {"sf", sRR, slots(4, [](const In& in, int i) { return get(in.b, 4, i) - get(in.a, 4, i); })},
      {"sfi", sRI10, slots(4, [](const In& in, int i) { return in.imm - get(in.a, 4, i); })},
      {"addx", sRRT, slots(4, [=](const In& in, int i) { return get(in.a, 4, i) + get(in.b, 4, i) + carry(in, i); })},
      {"cg", sRR, slots(4, [=](const In& in, int i) { return i64{get(in.a, 4, i) + get(in.b, 4, i) >= k32}; })},
      {"cgx", sRRT, slots(4, [=](const In& in, int i) { return i64{get(in.a, 4, i) + get(in.b, 4, i) + carry(in, i) >= k32}; })},
      {"sfx", sRRT, slots(4, [=](const In& in, int i) { return get(in.b, 4, i) - get(in.a, 4, i) - (1 - carry(in, i)); })},
      {"bg", sRR, slots(4, [](const In& in, int i) { return i64{get(in.b, 4, i) >= get(in.a, 4, i)}; })},
      {"bgx", sRRT, slots(4, [=](const In& in, int i) { return i64{carry(in, i) != 0 ? get(in.b, 4, i) >= get(in.a, 4, i) : get(in.b, 4, i) > get(in.a, 4, i)}; })},

      {"mpy", sRR, slots(4, [=](const In& in, int i) { return lo(in.a, i) * lo(in.b, i); })},
      {"mpyu", sRR, slots(4, [=](const In& in, int i) { return ulo(in.a, i) * ulo(in.b, i); })},
      {"mpyi", sRI10, slots(4, [=](const In& in, int i) { return lo(in.a, i) * in.imm; })},
      {"mpyui", sRI10, slots(4, [=](const In& in, int i) { return ulo(in.a, i) * mod(in.imm, 65536); })},
      {"mpya", sRRR, slots(4, [=](const In& in, int i) { return lo(in.a, i) * lo(in.b, i) + get(in.c, 4, i); })},
      {"mpyh", sRR, slots(4, [=](const In& in, int i) { return hi(in.a, i) * lo(in.b, i) * 65536; })},
      {"mpys", sRR, slots(4, [=](const In& in, int i) { return floorDiv(lo(in.a, i) * lo(in.b, i), 65536); })},
      {"mpyhh", sRR, slots(4, [=](const In& in, int i) { return hi(in.a, i) * hi(in.b, i); })},
      {"mpyhha", sRRT, slots(4, [=](const In& in, int i) { return hi(in.a, i) * hi(in.b, i) + get(in.t, 4, i); })},
      {"mpyhhu", sRR, slots(4, [=](const In& in, int i) { return uhi(in.a, i) * uhi(in.b, i); })},
      {"mpyhhau", sRRT, slots(4, [=](const In& in, int i) { return uhi(in.a, i) * uhi(in.b, i) + get(in.t, 4, i); })},

      {"clz", sR, slots(4, [](const In& in, int i) { i64 n = 0; while (n < 32 && !bitOf(in.a, 32 * i + int(n))) ++n; return n; })},
      {"cntb", sR, slots(1, [](const In& in, int i) { i64 n = 0; for (int k = 0; k < 8; ++k) n += bitOf(in.a, 8 * i + k); return n; })},
      {"avgb", sRR, slots(1, [](const In& in, int i) { return (get(in.a, 1, i) + get(in.b, 1, i) + 1) / 2; })},
      {"absdb", sRR, slots(1, [](const In& in, int i) { return std::llabs(get(in.a, 1, i) - get(in.b, 1, i)); })},
      {"sumb", sRR, slots(2, [](const In& in, int i) {
         const Bytes& q = i % 2 == 0 ? in.b : in.a;
         i64 n = 0;
         for (int k = 0; k < 4; ++k) n += q[i / 2 * 4 + k];
         return n;
       })},
      {"xsbh", sR, slots(2, [](const In& in, int i) { return signedGet(in.a, 1, 2 * i + 1); })},
      {"xshw", sR, slots(4, [](const In& in, int i) { return signedGet(in.a, 2, 2 * i + 1); })},
      {"xswd", sR, [](const In& in) {
         Bytes r{};
         for (int d = 0; d < 2; ++d) {
           const i64 v = signedGet(in.a, 4, 2 * d + 1);
           put(r, 4, 2 * d + 1, v);
           put(r, 4, 2 * d, v < 0 ? -1 : 0);
         }
         return r;
       }},
      {"fsmb", sR, spread(1, [](const In& in) { return get(in.a, 2, 1); })},
      {"fsmh", sR, spread(2, [](const In& in) { return i64{in.a[3]}; })},
      {"fsm", sR, spread(4, [](const In& in) { return i64{in.a[3] % 16}; })},
      {"gbb", sR, gather(1)}, {"gbh", sR, gather(2)}, {"gb", sR, gather(4)},

      {"and", sRR, logic(4, false, fAnd)}, {"andc", sRR, logic(4, false, [](bool x, bool y) { return x && !y; })},
      {"andbi", sRI10, logic(1, true, fAnd)}, {"andhi", sRI10, logic(2, true, fAnd)}, {"andi", sRI10, logic(4, true, fAnd)},
      {"or", sRR, logic(4, false, fOr)}, {"orc", sRR, logic(4, false, [](bool x, bool y) { return x || !y; })},
      {"orbi", sRI10, logic(1, true, fOr)}, {"orhi", sRI10, logic(2, true, fOr)}, {"ori", sRI10, logic(4, true, fOr)},
      {"orx", sR, [](const In& in) {
         Bytes r{};
         for (int i = 0; i < 32; ++i) setBit(r, i, bitOf(in.a, i) || bitOf(in.a, i + 32) || bitOf(in.a, i + 64) || bitOf(in.a, i + 96));
         return r;
       }},
      {"xor", sRR, logic(4, false, fXor)}, {"xorbi", sRI10, logic(1, true, fXor)}, {"xorhi", sRI10, logic(2, true, fXor)}, {"xori", sRI10, logic(4, true, fXor)},
      {"nand", sRR, logic(4, false, [](bool x, bool y) { return !(x && y); })}, {"nor", sRR, logic(4, false, [](bool x, bool y) { return !(x || y); })},
      {"eqv", sRR, logic(4, false, [](bool x, bool y) { return x == y; })},
      {"selb", sRRR, [](const In& in) {
         Bytes r{};
         for (int i = 0; i < 128; ++i) setBit(r, i, bitOf(in.c, i) ? bitOf(in.b, i) : bitOf(in.a, i));
         return r;
       }},
      {"shufb", sRRR, [](const In& in) {
         Bytes r{};
         for (int i = 0; i < 16; ++i) {
           const int k = in.c[i];
           if (k >= 224) r[i] = 0x80;
           else if (k >= 192) r[i] = 0xff;
           else if (k >= 128) r[i] = 0;
           else r[i] = k % 32 < 16 ? in.a[k % 32] : in.b[k % 32 - 16];
         }
         return r;
       }},

      {"shlh", sRR, move(2, Left, regCount(2, 32, false))}, {"shlhi", sRI7, move(2, Left, immCount(32, false))},
      {"shl", sRR, move(4, Left, regCount(4, 64, false))}, {"shli", sRI7, move(4, Left, immCount(64, false))},
      {"roth", sRR, move(2, Turn, regCount(2, 16, false))}, {"rothi", sRI7, move(2, Turn, immCount(16, false))},
      {"rot", sRR, move(4, Turn, regCount(4, 32, false))}, {"roti", sRI7, move(4, Turn, immCount(32, false))},
      {"rothm", sRR, move(2, Right, regCount(2, 32, true))}, {"rothmi", sRI7, move(2, Right, immCount(32, true))},
      {"rotm", sRR, move(4, Right, regCount(4, 64, true))}, {"rotmi", sRI7, move(4, Right, immCount(64, true))},
      {"rotmah", sRR, move(2, RightSigned, regCount(2, 32, true))}, {"rotmahi", sRI7, move(2, RightSigned, immCount(32, true))},
      {"rotma", sRR, move(4, RightSigned, regCount(4, 64, true))}, {"rotmai", sRI7, move(4, RightSigned, immCount(64, true))},
      {"shlqbi", sRR, move(16, Left, whole(1, 8, false, 1))}, {"shlqbii", sRI7, move(16, Left, wholeImm(8, false, 1))},
      {"shlqby", sRR, move(16, Left, whole(1, 32, false, 8))}, {"shlqbyi", sRI7, move(16, Left, wholeImm(32, false, 8))},
      {"shlqbybi", sRR, move(16, Left, whole(8, 32, false, 8))},
      {"rotqbi", sRR, move(16, Turn, whole(1, 8, false, 1))}, {"rotqbii", sRI7, move(16, Turn, wholeImm(8, false, 1))},
      {"rotqby", sRR, move(16, Turn, whole(1, 16, false, 8))}, {"rotqbyi", sRI7, move(16, Turn, wholeImm(16, false, 8))},
      {"rotqbybi", sRR, move(16, Turn, whole(8, 32, false, 8))},
      {"rotqmbi", sRR, move(16, Right, whole(1, 8, true, 1))}, {"rotqmbii", sRI7, move(16, Right, wholeImm(8, true, 1))},
      {"rotqmby", sRR, move(16, Right, whole(1, 32, true, 8))}, {"rotqmbyi", sRI7, move(16, Right, wholeImm(32, true, 8))},
      {"rotqmbybi", sRR, move(16, Right, whole(8, 32, true, 8))},

      {"ceqb", sRR, compare(1, false, false, true)}, {"ceqbi", sRI10, compare(1, false, true, true)},
      {"ceqh", sRR, compare(2, false, false, true)}, {"ceqhi", sRI10, compare(2, false, true, true)},
      {"ceq", sRR, compare(4, false, false, true)}, {"ceqi", sRI10, compare(4, false, true, true)},
      {"cgtb", sRR, compare(1, true, false, false)}, {"cgtbi", sRI10, compare(1, true, true, false)},
      {"cgth", sRR, compare(2, true, false, false)}, {"cgthi", sRI10, compare(2, true, true, false)},
      {"cgt", sRR, compare(4, true, false, false)}, {"cgti", sRI10, compare(4, true, true, false)},
      {"clgtb", sRR, compare(1, false, false, false)}, {"clgtbi", sRI10, compare(1, false, true, false)},
      {"clgth", sRR, compare(2, false, false, false)}, {"clgthi", sRI10, compare(2, false, true, false)},
      {"clgt", sRR, compare(4, false, false, false)}, {"clgti", sRI10, compare(4, false, true, false)},
  };
}

static void runPlain(const Plain& p, u32 rt, u32 ra, u32 rb, u32 rc, int imm) {
  Machine& m = *g_machine;
  Snapshot want = take(m.spu);
  u32 word = 0;
  switch (p.shape) {
    case sRR: case sRRT: word = rr(p.name, rt, ra, rb); break;
    case sR: word = rr(p.name, rt, ra, rb); break;  // RB is reserved there and must not matter
    case sRRR: word = rrr(p.name, rt, ra, rb, rc); break;
    case sRI7: word = ri7(p.name, rt, ra, imm); break;
    case sRI10: word = ri10(p.name, rt, ra, imm); break;
    case sRI16: case sRI16T: word = ri16(p.name, rt, imm); break;
    case sRI18: word = ri18(p.name, rt, static_cast<u32>(imm)); break;
  }
  const In in{bytesOf(m.spu.reg[ra]), bytesOf(m.spu.reg[rb]), bytesOf(m.spu.reg[rc]), bytesOf(m.spu.reg[rt]), imm};
  want.reg[rt] = quadOf(p.f(in));
  want.pc = (m.spu.pc + 4) % kStore;
  expectRun(p.name, word, want, {}, "a=" + hex(in.a) + " b=" + hex(in.b) + " c=" + hex(in.c) + " t=" + hex(in.t) + " imm=" + std::to_string(imm));
}

static void testPlain(int rounds) {
  static const u32 regs[] = {0, 3, 4, 5, 77, 127};
  Machine& m = *g_machine;
  for (const Plain& p : plainInstructions()) {
    const auto freshen = [&](u32 rt, u32 ra, u32 rb, u32 rc) {
      m.spu.reg[rt] = awkward();
      m.spu.reg[ra] = awkward();
      m.spu.reg[rb] = below(4) == 0 ? m.spu.reg[ra] : awkward();
      m.spu.reg[rc] = awkward();
    };
    for (int i = 0; i < rounds; ++i) {
      u32 rt = regs[below(6)], ra = regs[below(6)], rb = regs[below(6)], rc = regs[below(6)];
      switch (i) {  // the target equal to each source, for certain
        case 0: rt = ra = 3; rb = 4; rc = 5; break;
        case 1: rt = rb = 3; ra = 4; rc = 5; break;
        case 2: rt = rc = 3; ra = 4; rb = 5; break;
        case 3: rt = ra = rb = rc = 3; break;
        default: break;
      }
      freshen(rt, ra, rb, rc);
      m.spu.pc = below(kStore / 4) * 4;
      int imm = 0;
      switch (p.shape) {
        case sRI7: imm = static_cast<int>(below(128)) - 64; break;
        case sRI10: imm = static_cast<int>(below(1024)) - 512; break;
        case sRI16: case sRI16T: imm = static_cast<int>(below(65536)) - 32768; break;
        case sRI18: imm = static_cast<int>(below(262144)); break;
        default: break;
      }
      runPlain(p, rt, ra, rb, rc, imm);
    }
    // Every 7-bit and 10-bit immediate, and the ends and single bits of the longer ones.
    std::vector<int> imms;
    if (p.shape == sRI7) for (int i = -64; i < 64; ++i) imms.push_back(i);
    if (p.shape == sRI10) for (int i = -512; i < 512; ++i) imms.push_back(i);
    if (p.shape == sRI16 || p.shape == sRI16T) {
      imms = {-32768, -32767, -1, 0, 1, 32767};
      for (int i = 0; i < 15; ++i) imms.push_back(1 << i);
    }
    if (p.shape == sRI18) {
      imms = {0, 262143};
      for (int i = 0; i < 18; ++i) imms.push_back(1 << i);
    }
    for (int imm : imms) {
      freshen(9, 10, 11, 12);
      if (p.shape == sRI10) {  // slots equal to the immediate and next to it, for the compares
        for (int k = 0; k < 4; ++k) m.spu.reg[10].word[k] = static_cast<u32>(imm + k - 1);
        if (imm % 2 != 0) for (int k = 0; k < 4; ++k) m.spu.reg[10].word[k] = static_cast<u32>(mod(imm, 65536) * 65536 + mod(imm + k - 1, 65536));
      }
      runPlain(p, 9, 10, 11, 12, imm);
    }
    if (p.shape == sRR || p.shape == sRRT) {  // every count a shift can get
      for (u32 n = 0; n < 256; ++n) {
        freshen(9, 10, 11, 12);
        m.spu.reg[11] = Q(n, n << 16 | n, 0xffffff00 | n, n * 0x01010101);
        runPlain(p, 9, 10, 11, 12, 0);
      }
    }
  }
  // shufb: every control byte at every place.
  const std::vector<Plain> list = plainInstructions();
  const Plain& shuffle = *std::find_if(list.begin(), list.end(), [](const Plain& p) { return std::string(p.name) == "shufb"; });
  for (int k = 0; k < 256; ++k) {
    Bytes c{};
    for (int i = 0; i < 16; ++i) c[i] = static_cast<u8>(k + i);
    m.spu.reg[12] = quadOf(c);
    m.spu.reg[10] = Quad{{rnd32(), rnd32(), rnd32(), rnd32()}};
    m.spu.reg[11] = Quad{{rnd32(), rnd32(), rnd32(), rnd32()}};
    runPlain(shuffle, 9, 10, 11, 12, 0);
  }
}

// ---------------------------------------------------------------- worked out by hand
static void hand(const std::string& name, u32 word, const Quad& a, const Quad& b, const Quad& c, const Quad& t, const Quad& expected,
                 Quad statusBefore = {}, Quad statusAfter = {}) {
  Machine& m = *g_machine;
  m.spu.reg[10] = a;
  m.spu.reg[11] = b;
  m.spu.reg[12] = c;
  m.spu.reg[9] = t;
  m.spu.floatStatus = statusBefore;
  m.spu.pc = 64;
  Snapshot want = take(m.spu);
  want.reg[9] = expected;
  want.pc = 68;
  want.status = statusAfter;
  expectRun(name, word, want, {}, "(hand)");
  m.spu.floatStatus = {};
}
static u32 h2(const std::string& n) { return rr(n, 9, 10, 11); }
static u32 h3(const std::string& n) { return rrr(n, 9, 10, 11, 12); }

static void testByHand() {
  const Quad z{};
  const Quad up = Q(0x00010203, 0x04050607, 0x08090a0b, 0x0c0d0e0f);
  hand("sf", h2("sf"), Q(1, 5, 0, 0x80000000), Q(5, 1, 0, 0), z, z, Q(4, 0xfffffffc, 0, 0x80000000));
  hand("sfh", h2("sfh"), Q(0x00010005, 0, 0, 0), Q(0x00050001, 0, 0, 0), z, z, Q(0x0004fffc, 0, 0, 0));
  hand("sfi", ri10("sfi", 9, 10, 3), Q(1, 5, 3, 0), z, z, z, Q(2, 0xfffffffe, 0, 3));
  hand("sfx", h2("sfx"), Q(1, 1, 0, 0), Q(5, 5, 0, 0), z, Q(1, 0, 1, 0xfffffffe), Q(4, 3, 0, 0xffffffff));
  hand("addx", h2("addx"), Q(1, 0xffffffff, 1, 1), Q(1, 0, 1, 1), z, Q(1, 1, 0, 2), Q(3, 0, 2, 2));
  hand("cg", h2("cg"), Q(0xffffffff, 0xffffffff, 0x80000000, 1), Q(1, 0, 0x80000000, 1), z, z, Q(1, 0, 1, 0));
  hand("cgx", h2("cgx"), Q(0xffffffff, 0xffffffff, 0, 1), Q(0, 0, 0, 1), z, Q(1, 0, 1, 2), Q(1, 0, 0, 0));
  hand("bg", h2("bg"), Q(5, 4, 0xffffffff, 0), Q(5, 5, 0, 0), z, z, Q(1, 1, 0, 1));
  hand("bg", h2("bg"), Q(6, 1, 0x7fffffff, 2), Q(5, 0, 0x80000000, 0xffffffff), z, z, Q(0, 0, 1, 1));
  hand("bgx", h2("bgx"), Q(5, 5, 4, 6), Q(5, 5, 5, 5), z, Q(1, 0, 0, 1), Q(1, 0, 1, 0));
  hand("mpy", h2("mpy"), Q(0x1234ffff, 3, 0x8000, 0x7fff), Q(0x56780002, 0xffff0004, 0x8000, 0x8000), z, z, Q(0xfffffffe, 12, 0x40000000, 0xc0008000));
  hand("mpyu", h2("mpyu"), Q(0xffff, 0x10002, 0, 0), Q(0xffff, 0x10003, 0, 0), z, z, Q(0xfffe0001, 6, 0, 0));
  hand("mpyui", ri10("mpyui", 9, 10, -1), Q(2, 0xffff, 0, 0), z, z, z, Q(0x1fffe, 0xfffe0001, 0, 0));
  hand("mpyh", h2("mpyh"), Q(0x00020003, 0xffff0000, 0, 0), Q(0x00040005, 0x0000ffff, 0, 0), z, z, Q(0x000a0000, 0x00010000, 0, 0));
  hand("mpys", h2("mpys"), Q(0x4000, 0xffff, 0x8000, 0), Q(0x4000, 1, 0x7fff, 0), z, z, Q(0x1000, 0xffffffff, 0xffffc000, 0));
  hand("mpyhh", h2("mpyhh"), Q(0xffff0009, 0, 0, 0), Q(0x00020009, 0, 0, 0), z, z, Q(0xfffffffe, 0, 0, 0));
  hand("mpyhhu", h2("mpyhhu"), Q(0xffff0009, 0, 0, 0), Q(0x00020009, 0, 0, 0), z, z, Q(0x0001fffe, 0, 0, 0));
  hand("mpya", h3("mpya"), Q(3, 0xffff, 0, 0), Q(4, 1, 0, 0), Q(5, 0, 7, 0xffffffff), z, Q(17, 0xffffffff, 7, 0xffffffff));
  hand("sumb", h2("sumb"), Q(0x01020304, 0xffffffff, 0, 0), Q(0x10000000, 0, 0x01010101, 0), z, z, Q(0x0010000a, 0x000003fc, 0x00040000, 0));
  hand("avgb", h2("avgb"), Q(0x0001ff02, 0, 0, 0), Q(0x0100ff05, 0, 0, 0), z, z, Q(0x0101ff04, 0, 0, 0));
  hand("absdb", h2("absdb"), Q(0x05ff0010, 0, 0, 0), Q(0x0300ff12, 0, 0, 0), z, z, Q(0x02ffff02, 0, 0, 0));
  hand("clz", h2("clz"), Q(0, 1, 0x80000000, 0x00010000), z, z, z, Q(32, 31, 0, 15));
  hand("cntb", h2("cntb"), Q(0x00ff0180, 0x55aa0f07, 0, 0), z, z, z, Q(0x00080101, 0x04040403, 0, 0));
  hand("xsbh", h2("xsbh"), Q(0x7f80ff01, 0, 0, 0), z, z, z, Q(0xff800001, 0, 0, 0));
  hand("xshw", h2("xshw"), Q(0x12348000, 0xffff7fff, 0, 0), z, z, z, Q(0xffff8000, 0x7fff, 0, 0));
  hand("xswd", h2("xswd"), Q(0x12345678, 0x80000000, 0xffffffff, 1), z, z, z, Q(0xffffffff, 0x80000000, 0, 1));
  hand("orx", h2("orx"), Q(1, 2, 4, 0x80000000), z, z, z, Q(0x80000007, 0, 0, 0));
  hand("fsmb", h2("fsmb"), Q(0xffff8001, 0xffffffff, 0, 0), z, z, z, Q(0xff000000, 0, 0, 0x000000ff));
  hand("fsmh", h2("fsmh"), Q(0xffffff81, 0, 0, 0), z, z, z, Q(0xffff0000, 0, 0, 0x0000ffff));
  hand("fsm", h2("fsm"), Q(0xfffffff9, 0, 0, 0), z, z, z, Q(0xffffffff, 0, 0, 0xffffffff));
  hand("fsmbi", ri16("fsmbi", 9, 0x4002), z, z, z, z, Q(0x00ff0000, 0, 0, 0x0000ff00));
  hand("gbb", h2("gbb"), Q(0x01000000, 0, 0, 0x000000ff), z, z, z, Q(0x8001, 0, 0, 0));
  hand("gbh", h2("gbh"), Q(0x00010000, 0, 0, 0x0100ffff), z, z, z, Q(0x81, 0, 0, 0));
  hand("gb", h2("gb"), Q(1, 2, 3, 0xffffffff), z, z, z, Q(0xb, 0, 0, 0));
  hand("selb", h3("selb"), Q(0xaaaaaaaa, 1, 1, 0), Q(0x55555555, 2, 2, 0), Q(0xffff0000, 0, 0xffffffff, 0), z, Q(0x5555aaaa, 1, 2, 0));
  hand("shufb", h3("shufb"), up, Q(0x10111213, 0x14151617, 0x18191a1b, 0x1c1d1e1f), Q(0x001f8fc0, 0xdfe0ff10, 0x7f60403f, 0x0f0e0d0c), z, Q(0x001f00ff, 0xff808010, 0x1f00001f, 0x0f0e0d0c));
  hand("andc", h2("andc"), Q(0xff, 0, 0, 0), Q(0x0f, 0, 0, 0), z, z, Q(0xf0, 0, 0, 0));
  hand("orc", h2("orc"), Q(0x0f, 0, 0, 0), Q(0xffffff00, 0xffffffff, 0xffffffff, 0xffffffff), z, z, Q(0xff, 0, 0, 0));
  hand("andbi", ri10("andbi", 9, 10, 0x10f), Q(0xffffffff, 0x12345678, 0, 0), z, z, z, Q(0x0f0f0f0f, 0x02040608, 0, 0));
  hand("cbd", ri7("cbd", 9, 10, -1), Q(0, 0, 0, 0), z, z, z, Q(0x10111213, 0x14151617, 0x18191a1b, 0x1c1d1e03));
  hand("chd", ri7("chd", 9, 10, 3), Q(4, 0, 0, 0), z, z, z, Q(0x10111213, 0x14150203, 0x18191a1b, 0x1c1d1e1f));
  hand("cwx", h2("cwx"), Q(0x3fff8, 0, 0, 0), Q(3, 0, 0, 0), z, z, Q(0x10111213, 0x14151617, 0x00010203, 0x1c1d1e1f));
  hand("cdx", h2("cdx"), Q(7, 0, 0, 0), Q(0, 0, 0, 0), z, z, Q(0x00010203, 0x04050607, 0x18191a1b, 0x1c1d1e1f));
  hand("shlhi", ri7("shlhi", 9, 10, 15), Q(0x0001ffff, 0, 0, 0), z, z, z, Q(0x80008000, 0, 0, 0));
  hand("shl", h2("shl"), Q(1, 1, 1, 1), Q(31, 32, 63, 64), z, z, Q(0x80000000, 0, 0, 1));
  hand("rotm", h2("rotm"), Q(0x80000000, 0x80000000, 0x80000000, 0x80000000), Q(0xffffffff, 0, 0xffffffe1, 0xffffffe0), z, z, Q(0x40000000, 0x80000000, 1, 0));
  hand("rotmai", ri7("rotmai", 9, 10, -4), Q(0x80000000, 0x70000000, 0, 0), z, z, z, Q(0xf8000000, 0x07000000, 0, 0));
  hand("rotmai", ri7("rotmai", 9, 10, -40), Q(0x80000000, 0x70000000, 0, 0), z, z, z, Q(0xffffffff, 0, 0, 0));
  hand("rothmi", ri7("rothmi", 9, 10, -8), Q(0xff001234, 0, 0, 0), z, z, z, Q(0x00ff0012, 0, 0, 0));
  hand("roti", ri7("roti", 9, 10, 8), Q(0x12345678, 0, 0, 0), z, z, z, Q(0x34567812, 0, 0, 0));
  hand("shlqbyi", ri7("shlqbyi", 9, 10, 5), up, z, z, z, Q(0x05060708, 0x090a0b0c, 0x0d0e0f00, 0));
  hand("shlqbyi", ri7("shlqbyi", 9, 10, 16), up, z, z, z, z);
  hand("rotqbyi", ri7("rotqbyi", 9, 10, 5), up, z, z, z, Q(0x05060708, 0x090a0b0c, 0x0d0e0f00, 0x01020304));
  hand("rotqmbyi", ri7("rotqmbyi", 9, 10, -5), up, z, z, z, Q(0, 0x00000102, 0x03040506, 0x0708090a));
  hand("rotqmbybi", h2("rotqmbybi"), up, Q(0xffffffd8, 0, 0, 0), z, z, Q(0, 0x00000102, 0x03040506, 0x0708090a));
  hand("shlqbybi", h2("shlqbybi"), up, Q(0x2f, 0, 0, 0), z, z, Q(0x05060708, 0x090a0b0c, 0x0d0e0f00, 0));
  hand("rotqbii", ri7("rotqbii", 9, 10, 4), up, z, z, z, Q(0x00102030, 0x40506070, 0x8090a0b0, 0xc0d0e0f0));
  hand("rotqmbii", ri7("rotqmbii", 9, 10, -4), up, z, z, z, Q(0x00001020, 0x30405060, 0x708090a0, 0xb0c0d0e0));
  hand("cgtbi", ri10("cgtbi", 9, 10, 0x80), Q(0x807f0081, 0, 0, 0), z, z, z, Q(0x00ffffff, 0xffffffff, 0xffffffff, 0xffffffff));
  hand("clgti", ri10("clgti", 9, 10, -2), Q(0xffffffff, 0xfffffffe, 0, 5), z, z, z, Q(0xffffffff, 0, 0, 0));
  hand("cgti", ri10("cgti", 9, 10, -2), Q(0xffffffff, 0xfffffffe, 0, 0x80000000), z, z, z, Q(0xffffffff, 0, 0xffffffff, 0));
  hand("ilhu", ri16("ilhu", 9, 0x8001), z, z, z, z, Q(0x80010000, 0x80010000, 0x80010000, 0x80010000));
  hand("ila", ri18("ila", 9, 0x3ffff), z, z, z, z, Q(0x3ffff, 0x3ffff, 0x3ffff, 0x3ffff));

  // Single precision. One = 3f800000, two = 40000000. 7f800000 is 2^128 here, not infinity.
  hand("fa", h2("fa"), Q(0x3f800000, 0x7fffffff, 0x00400000, 0x80000000), Q(0x3f800000, 0x7fffffff, 0x3f800000, 0x80000000), z, z,
       Q(0x40000000, 0x7fffffff, 0x3f800000, 0), {}, Q(0, 5, 1, 0));
  // 1 - 2^-30 cut off is the number just below 1; the same for -1; 2^128 + 2^128 = 2^129 is too large; Smax - 1 is cut off to the number below.
  hand("fs", h2("fs"), Q(0x3f800000, 0xbf800000, 0x7f800000, 0x7fffffff), Q(0x30800000, 0xb0800000, 0xff800000, 0x3f800000), z, z,
       Q(0x3f7fffff, 0xbf7fffff, 0x7fffffff, 0x7ffffffe), {}, Q(0, 0, 5, 1));
  // Smax + 1: above Smax, so an overflow although cutting off gives the same number.
  hand("fa", h2("fa"), Q(0x7fffffff, 0xffffffff, 0x7fffffff, 0x7f800000), Q(0x3f800000, 0xbf800000, 0, 0x7f000000), z, z,
       Q(0x7fffffff, 0xffffffff, 0x7fffffff, 0x7fc00000), {}, Q(5, 5, 1, 1));
  // 2^-126 * 1 stays, 2^-126 / 2 is too small: +0 even for a negative product; -1 * 0 = +0 without a flag.
  hand("fm", h2("fm"), Q(0x00800000, 0x80800000, 0xbf800000, 0x7f800000), Q(0x3f800000, 0x3f000000, 0, 0x40000000), z, z,
       Q(0x00800000, 0, 0, 0x7fffffff), {}, Q(0, 3, 0, 5));
  // 2^64 * 2^64 - 2^128 = 0; and the product alone may pass the largest number:
  // 2^65 * 2^65 - Smax = 2^130 - (2^129 - 2^105) = 2^129 + 2^105: too large.
  hand("fms", h3("fms"), Q(0x5f800000, 0x60000000, 0x40400000, 0), Q(0x5f800000, 0x60000000, 0x40800000, 0), Q(0x7f800000, 0x7fffffff, 0x3f800000, 0x3f800000), z,
       Q(0, 0x7fffffff, 0x41300000, 0xbf800000), {}, Q(1, 5, 0, 0));
  hand("fma", h3("fma"), Q(0x40400000, 0x60000000, 0, 0), Q(0x40800000, 0xdf800000, 0, 0), Q(0x3f800000, 0x7f800000, 0x80000000, 0x3f800000), z,
       Q(0x41500000, 0xff800000, 0, 0x3f800000), {}, Q(0, 1, 0, 0));
  hand("fnms", h3("fnms"), Q(0x40400000, 0, 0, 0), Q(0x40800000, 0, 0, 0), Q(0x3f800000, 0, 0xbf800000, 0), z, Q(0xc1300000, 0, 0xbf800000, 0));
  // Flags are kept until fscrwr.
  hand("fm", h2("fm"), z, z, z, z, z, Q(7, 0x3f07, 0x3f07, 0xf07), Q(7, 0x3f07, 0x3f07, 0xf07));
  hand("csflt", ri8("csflt", 9, 10, 155), Q(1, 0xffffffff, 0x80000000, 0x7fffffff), z, z, z, Q(0x3f800000, 0xbf800000, 0xcf000000, 0x4effffff));
  hand("cuflt", ri8("cuflt", 9, 10, 155), Q(1, 0xffffffff, 0x80000000, 0), z, z, z, Q(0x3f800000, 0x4f7fffff, 0x4f000000, 0));
  hand("csflt", ri8("csflt", 9, 10, 28), Q(1, 2, 0xffffffff, 0), z, z, z, Q(0, 0x00800000, 0, 0), {}, Q(3, 0, 3, 0));  // / 2^127
  hand("cflts", ri8("cflts", 9, 10, 173), Q(0x3fffffff, 0xbfffffff, 0x4f000000, 0xcf000000), z, z, z, Q(1, 0xffffffff, 0x7fffffff, 0x80000000));
  hand("cflts", ri8("cflts", 9, 10, 173), Q(0x7f800000, 0xffffffff, 0x4effffff, 0x00400000), z, z, z, Q(0x7fffffff, 0x80000000, 0x7fffff80, 0));
  hand("cfltu", ri8("cfltu", 9, 10, 173), Q(0x4f7fffff, 0x4f800000, 0xbf800000, 0x3f7fffff), z, z, z, Q(0xffffff00, 0xffffffff, 0, 0));
  hand("cflts", ri8("cflts", 9, 10, 157), Q(0x3f000000, 0xbf000000, 0x37800000, 0x37000000), z, z, z, Q(0x8000, 0xffff8000, 1, 0));  // * 2^16
  hand("fceq", h2("fceq"), Q(0, 0x7f800001, 0x00000001, 0x3f800000), Q(0x80000000, 0x7f800001, 0x807fffff, 0xbf800000), z, z, Q(~0u, ~0u, ~0u, 0));
  hand("fcmeq", h2("fcmeq"), Q(0, 0x7f800001, 0x00000001, 0x3f800000), Q(0x80000000, 0xff800001, 0x3f800000, 0xbf800000), z, z, Q(~0u, ~0u, 0, ~0u));
  hand("fcgt", h2("fcgt"), Q(0, 0x7fffffff, 0xbf800000, 0x3f800000), Q(0x80000000, 0x7f800000, 0xc0000000, 0xffffffff), z, z, Q(0, ~0u, ~0u, ~0u));
  hand("fcmgt", h2("fcmgt"), Q(0x00800000, 0x3f800000, 0xc0000000, 0x007fffff), Q(0x007fffff, 0xffffffff, 0x3f800000, 0), z, z, Q(~0u, 0, ~0u, 0));
  // fi: base 1.5, step 0.000 1111111111 (1023 / 2^13), exponent 127; y = 0 and y = 2^18 / 2^19 = 1/2:
  // 1.5 - 1023 / 2^14 = 23553 / 2^14 = 1.43756103515625 = 3fb80200; negative with exponent 128: twice that.
  hand("fi", h2("fi"), Q(0x3f800000, 0x3f840000, 0x3f840000, 0), Q(0x3fc003ff, 0x3fc003ff, 0xc04003ff, 0x3f800000), z, z, Q(0x3fc00000, 0x3fb80200, 0xc0380200, 0x3f800000));
  // Base 1.0 with a step: below 1. 1 - 1/2 * 512 / 2^13 = 1 - 2^-5 = 3f780000.
  hand("fi", h2("fi"), Q(0x3f840000, 0, 0, 0), Q(0x3f800200, 0x3f800200, 0x7fc00000, 0x3f800000), z, z, Q(0x3f780000, 0x3f800000, 0x7fc00000, 0x3f800000), {}, Q(0, 0, 1, 0));

  // Double precision: 1 = 3ff0..., 2 = 4000...
  const u32 one = 0x3ff00000, inf = 0x7ff00000;
  hand("dfa", h2("dfa"), Q(one, 0, one, 0), Q(one, 0, 0xbff00000, 0), z, z, Q(0x40000000, 0, 0, 0));
  // 1 + 2^-53: a tie, to even; 1 + 2^-52 + 2^-53: a tie, up.
  hand("dfa", h2("dfa"), Q(one, 0, one, 1), Q(0x3ca00000, 0, 0x3ca00000, 0), z, z, Q(one, 0, one, 2), {}, Q(0, 0x800, 0x800, 0));
  // Rounding up in slot 0 (RN0 = 2, bits 20-21), towards zero in slot 1 (RN1 = 1, bits 22-23).
  hand("dfa", h2("dfa"), Q(one, 0, one, 1), Q(0x3ca00000, 0, 0x3ca00000, 0), z, z, Q(one, 1, one, 1), Q(0x900, 0, 0, 0), Q(0x900, 0x800, 0x800, 0));
  hand("dfs", h2("dfs"), Q(one, 0, inf, 0), Q(one, 0, inf, 0), z, z, Q(0x80000000, 0, 0x7ff80000, 0), Q(0xc00, 0, 0, 0), Q(0xc00, 0, 0x400, 0));  // down: -0
  hand("dfm", h2("dfm"), Q(inf, 0, 0x7fe00000, 0), Q(0, 0, 0x40000000, 0), z, z, Q(0x7ff80000, 0, inf, 0), {}, Q(0, 0x400, 0x2800, 0));
  hand("dfm", h2("dfm"), Q(0x00100000, 0, 0x00100000, 1), Q(0x3fe00000, 0, 0x3fe00000, 0), z, z, Q(0x00080000, 0, 0x00080000, 0), {}, Q(0, 0, 0x1800, 0));
  hand("dfma", h2("dfma"), Q(0x40080000, 0, one, 0), Q(0x40100000, 0, 0x80000000, 0), z, Q(one, 0, 0x80000000, 0), Q(0x402a0000, 0, 0x80000000, 0));
  hand("dfms", h2("dfms"), Q(0x40080000, 0, one, 0), Q(0x40100000, 0, 0, 0), z, Q(one, 0, 0, 0), Q(0x40260000, 0, 0, 0));
  hand("dfnms", h2("dfnms"), Q(0x40080000, 0, inf, 0), Q(0x40100000, 0, one, 0), z, Q(one, 0, inf, 0), Q(0xc0260000, 0, 0x7ff80000, 0), {}, Q(0, 0, 0x400, 0));
  hand("dfnma", h2("dfnma"), Q(0x40080000, 0, one, 0), Q(0x40100000, 0, 0, 0), z, Q(one, 0, 0, 0), Q(0xc02a0000, 0, 0x80000000, 0));
  hand("frds", h2("frds"), Q(one, 0x10000000, 0x47f00000, 0), z, z, z, Q(0x3f800000, 0, 0x7f800000, 0), {}, Q(0, 0x800, 0x2800, 0));
  hand("frds", h2("frds"), Q(0x36a00000, 0, 0xfff00000, 0), z, z, z, Q(1, 0, 0xff800000, 0));  // 2^-149, the smallest denormal; exact
  hand("fesd", h2("fesd"), Q(0x3fc00000, 0x7fffffff, 0xff800000, 5), z, z, z, Q(0x3ff80000, 0, 0xfff00000, 0));
  hand("fesd", h2("fesd"), Q(0x80000000, 1, 0x7f7fffff, 0), z, z, z, Q(0x80000000, 0, 0x47efffff, 0xe0000000));
}

// ---------------------------------------------------------------- exact numbers for floating point
template <int kLimbs, int kUnit>  // in units of 2^-kUnit
struct Big {
  bool negative = false;
  std::array<u64, kLimbs> limb{};

  void addAt(u64 v, int place) {  // size += v * 2^place units
    const int at = place / 64, shift = place % 64;
    addLimb(v << shift, at);
    if (shift != 0) addLimb(v >> (64 - shift), at + 1);
  }
  void addLimb(u64 v, int at) {
    for (; v != 0 && at < kLimbs; ++at) {
      const u64 before = limb[at];
      limb[at] += v;
      v = limb[at] < before ? 1 : 0;
    }
  }
  bool zero() const {
    for (u64 l : limb) if (l != 0) return false;
    return true;
  }
};
template <class B>
static int compareSize(const B& a, const B& b) {
  for (int i = static_cast<int>(a.limb.size()) - 1; i >= 0; --i)
    if (a.limb[i] != b.limb[i]) return a.limb[i] < b.limb[i] ? -1 : 1;
  return 0;
}
template <class B>
static B plus(const B& a, const B& b) {
  B r = a;
  if (a.negative == b.negative) {
    for (int i = 0; i < static_cast<int>(b.limb.size()); ++i) r.addLimb(b.limb[i], i);
    return r;
  }
  const bool swap = compareSize(a, b) < 0;
  const B& x = swap ? b : a;
  const B& y = swap ? a : b;
  r = x;
  u64 borrow = 0;
  for (std::size_t i = 0; i < x.limb.size(); ++i) {
    const u64 s = x.limb[i] - y.limb[i], next = (x.limb[i] < y.limb[i] ? 1 : 0) + (s < borrow ? 1 : 0);
    r.limb[i] = s - borrow;
    borrow = next;
  }
  return r;
}
// v * 2^exponent
template <class B, int kUnit>
static B bigOf(bool negative, u64 v, int exponent) {
  B b;
  b.negative = negative;
  if (v != 0) b.addAt(v, exponent + kUnit);
  return b;
}
using Small = Big<10, 320>;
using Large = Big<68, 2176>;

static Small smallOf(bool n, u64 v, int e) { return bigOf<Small, 320>(n, v, e); }
static Large largeOf(bool n, u64 v, int e) { return bigOf<Large, 2176>(n, v, e); }
static Small oneSingle(u32 v) {
  const int e = static_cast<int>(v / 8388608 % 256);
  return smallOf(v >= 0x80000000u, e == 0 ? 0 : v % 8388608 + 8388608, e - 150);
}
static Small timesSingle(u32 a, u32 b) {
  const int e = static_cast<int>(a / 8388608 % 256), g = static_cast<int>(b / 8388608 % 256);
  const u64 p = e == 0 || g == 0 ? 0 : u64{a % 8388608 + 8388608} * (b % 8388608 + 8388608);
  return smallOf((a >= 0x80000000u) != (b >= 0x80000000u), p, e + g - 300);
}
static Small turned(Small s) {
  s.negative = !s.negative;
  return s;
}

static bool odd(u32 v) {
  const u32 e = v / 8388608 % 256;
  return e == 255 || (e == 0 && v % 8388608 != 0);
}
// 9.1, literally: above Smax, below Smin, or the largest number that is not above the exact size (found by halving the interval).
static u32 singleFrom(const Small& x, bool oddInput, u32& flags) {
  static const Small smax = smallOf(false, 0xffffff, 105), smin = smallOf(false, 1, -126);
  flags = oddInput ? 1 : 0;
  if (x.zero()) return 0;
  const u32 sign = x.negative ? 0x80000000u : 0;
  if (compareSize(x, smax) > 0) {
    flags |= 5;
    return sign + 0x7fffffff;
  }
  if (compareSize(x, smin) < 0) {
    flags |= 3;
    return 0;
  }
  u32 low = 0x00800000, high = 0x80000000u;  // low <= x < high, as patterns
  while (high - low > 1) {
    const u32 middle = low + (high - low) / 2;
    (compareSize(oneSingle(middle), x) <= 0 ? low : high) = middle;
  }
  if (low >= 0x7f800000) flags |= 1;
  return sign + low;
}

static u32 awkwardSingle() {
  static const u32 v[] = {0x00000000, 0x80000000, 0x00000001, 0x807fffff, 0x00800000, 0x80800001, 0x3f800000, 0xbf800000, 0x3f7fffff, 0x3f800001, 0x7f7fffff, 0x7f800000, 0xff800001, 0x7fffffff, 0xffffffff, 0x7fc00000, 0x4b800000, 0x33800000, 0x00ffffff};
  const u32 kind = below(6), any = rnd32(), sign = any & 0x80000000, f = any & 0x7fffff, small = f % 4, n = below(256), bit = below(23);
  switch (kind) {
    case 0: return v[n % 19];
    case 1: return any;
    case 2: return sign + (127 - 26 + n % 53) * 8388608 + f;
    case 3: return sign + (127 + n % 4) * 8388608 + (bit % 2 ? small : 0x7fffff - small);
    case 4: return sign + (bit % 2 ? n % 30 : 226 + n % 30) * 8388608 + f;
    default: return sign + n * 8388608 + (1u << bit);
  }
}

using Calc3 = std::function<Small(u32, u32, u32)>;
static void testSingle(int rounds) {
  struct Op {
    const char* name;
    int sources;
    Calc3 exact;
  };
  const Op ops[] = {
      {"fa", 2, [](u32 a, u32 b, u32) { return plus(oneSingle(a), oneSingle(b)); }},
      {"fs", 2, [](u32 a, u32 b, u32) { return plus(oneSingle(a), turned(oneSingle(b))); }},
      {"fm", 2, [](u32 a, u32 b, u32) { return timesSingle(a, b); }},
      {"fma", 3, [](u32 a, u32 b, u32 c) { return plus(timesSingle(a, b), oneSingle(c)); }},
      {"fnms", 3, [](u32 a, u32 b, u32 c) { return plus(oneSingle(c), turned(timesSingle(a, b))); }},
      {"fms", 3, [](u32 a, u32 b, u32 c) { return plus(timesSingle(a, b), turned(oneSingle(c))); }},
      {"fi", 2, [](u32 a, u32 b, u32) {
         const int e = static_cast<int>(b / 8388608 % 256) - 127;
         if (e == -127) return smallOf(false, 0, 0);  // no exponent: the number is zero
         const Small base = smallOf(false, b / 1024 % 8192 + 8192, e - 13);
         Small r = plus(base, smallOf(true, u64{b % 1024} * (a % 524288), e - 13 - 19));
         r.negative = b >= 0x80000000u;
         return r;
       }},
  };
  Machine& m = *g_machine;
  for (const Op& op : ops) {
    for (int i = 0; i < rounds; ++i) {
      const u32 ra = 20 + below(3), rb = 20 + below(3), rc = 20 + below(3), rt = 20 + below(4);
      for (u32 r = 20; r < 24; ++r)
        for (u32& w : m.spu.reg[r].word) w = awkwardSingle();
      if (below(3) == 0)  // nearly cancelling
        for (int k = 0; k < 4; ++k) {
          const u32 a = m.spu.reg[ra].word[k];
          u32 near = a ^ (below(2) ? 0x80000000u : 0);
          if (op.sources == 3) {
            u32 flags;
            near = singleFrom(timesSingle(a, m.spu.reg[rb].word[k]), false, flags) ^ (below(2) ? 0x80000000u : 0);
          }
          m.spu.reg[op.sources == 3 ? rc : rb].word[k] = near + below(5) - 2;
        }
      m.spu.floatStatus = below(2) ? Quad{} : Quad{{rnd32() & 0xf07, rnd32() & 0x3f07, rnd32() & 0x3f07, rnd32() & 0xf07}};
      m.spu.pc = below(65536) * 4;
      const Quad a = m.spu.reg[ra], b = m.spu.reg[rb], c = m.spu.reg[rc];
      Snapshot want = take(m.spu);
      for (int k = 0; k < 4; ++k) {
        u32 flags;
        const bool unusual = odd(a.word[k]) || odd(b.word[k]) || (op.sources == 3 && odd(c.word[k]));
        want.reg[rt].word[k] = singleFrom(op.exact(a.word[k], b.word[k], c.word[k]), unusual, flags);
        want.status.word[k] |= flags;
      }
      want.pc = (want.pc + 4) % kStore;
      expectRun(op.name, op.sources == 3 ? rrr(op.name, rt, ra, rb, rc) : rr(op.name, rt, ra, rb), want, {}, "a=" + hex(a) + " b=" + hex(b) + " c=" + hex(c));
    }
  }
  // An exponent of 0 in fi's RB: that slot is +0, and the other slots keep their results and flags. (RA = 1.0, so Y = 0)
  const Quad ones = Q(0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000);
  for (int k = 0; k < 4; ++k) {
    Quad b = Q(0x3f800000, 0x40000000, 0x7f800000, 0xbf800000), result = b, flags = Q(0, 0, 1, 0);
    b.word[k] = 0x80000005;  // a fraction without an exponent: "different" (p.196), but nothing too small came out
    result.word[k] = 0;
    flags.word[k] = 1;
    hand("fi", h2("fi"), ones, b, {}, {}, result, {}, flags);
    b.word[k] = 0x80000000;  // a true zero: no flag
    flags.word[k] = 0;
    hand("fi", h2("fi"), ones, b, {}, {}, result, {}, flags);
  }

  // Conversions, every scale; and the scales that are undefined.
  for (const char* name : {"csflt", "cuflt", "cflts", "cfltu"}) {
    const bool toSingle = name[1] != 'f', isSigned = std::strcmp(name, "csflt") == 0 || std::strcmp(name, "cflts") == 0;
    for (int i = 0; i < 256 * std::max(1, rounds / 200); ++i) {
      const int i8 = i % 256, scale = (toSingle ? 155 : 173) - i8;
      const u32 rt = 20 + below(2);
      m.spu.reg[20] = awkward();
      if (!toSingle)
        for (u32& w : m.spu.reg[20].word) {
          const u32 e = static_cast<u32>(std::clamp(127 - scale - 3 + static_cast<int>(below(38)), 0, 255));
          w = below(3) ? (rnd32() & 0x807fffff) + e * 8388608 : awkwardSingle();
        }
      m.spu.floatStatus = {};
      m.spu.pc = 0;
      Snapshot want = take(m.spu);
      const Quad a = m.spu.reg[20];
      if (scale < 0 || scale > 127) {
        expectRun(name, ri8(name, rt, 20, i8), want, {Outcome::NotImplemented});
        continue;
      }
      for (int k = 0; k < 4; ++k) {
        const u32 v = a.word[k];
        if (toSingle) {
          u32 flags;
          const i64 n = isSigned ? i64{static_cast<std::int32_t>(v)} : i64{v};
          want.reg[rt].word[k] = singleFrom(smallOf(n < 0, static_cast<u64>(n < 0 ? -n : n), -scale), false, flags);
          want.status.word[k] = flags;
        } else {
          // The largest whole number not above the size, by halving; then the ends of the range.
          const u32 e = v / 8388608 % 256;
          const Small x = smallOf(v >= 0x80000000u, e == 0 ? 0 : v % 8388608 + 8388608, static_cast<int>(e) - 150 + scale);
          u64 low = 0, high = u64{1} << 33;
          while (high - low > 1) {
            const u64 middle = (low + high) / 2;
            (compareSize(smallOf(false, middle, 0), x) <= 0 ? low : high) = middle;
          }
          i64 n = x.negative ? -static_cast<i64>(low) : static_cast<i64>(low);
          n = isSigned ? std::clamp<i64>(n, -2147483648ll, 2147483647ll) : std::clamp<i64>(n, 0, 4294967295ll);
          want.reg[rt].word[k] = static_cast<u32>(n);
        }
      }
      want.pc = 4;
      expectRun(name, ri8(name, rt, 20, i8), want, {}, "a=" + hex(a) + " scale=" + std::to_string(scale));
    }
  }

  // Compares: by the exact values.
  for (const char* name : {"fceq", "fcmeq", "fcgt", "fcmgt"}) {
    const bool size = name[2] == 'm', equal = std::string(name).find("eq") != std::string::npos;
    for (int i = 0; i < rounds; ++i) {
      const u32 rt = 20 + below(3);
      for (int k = 0; k < 4; ++k) {
        m.spu.reg[20].word[k] = awkwardSingle();
        const u32 other = m.spu.reg[20].word[k] ^ (below(2) << 31);
        m.spu.reg[21].word[k] = below(2) ? awkwardSingle() : other + below(3) - 1;
      }
      m.spu.floatStatus = {};
      m.spu.pc = 0;
      Snapshot want = take(m.spu);
      for (int k = 0; k < 4; ++k) {
        Small x = oneSingle(want.reg[20].word[k]), y = oneSingle(want.reg[21].word[k]);
        if (size) x.negative = y.negative = false;
        const Small d = plus(x, turned(y));
        want.reg[rt].word[k] = (equal ? d.zero() : !d.zero() && !d.negative) ? ~0u : 0;
      }
      want.pc = 4;
      expectRun(name, rr(name, rt, 20, 21), want, {}, "a=" + hex(m.spu.reg[20]) + " b=" + hex(m.spu.reg[21]));
    }
  }
}

// ---------------------------------------------------------------- the estimates
// Their numbers aren't in the document, so what is checked is what it does say (pp.196, 215 to 219): the flags, the sign, the results of
// zeros, and how good they are after fi.
static void testEstimates(int rounds) {
  Machine& m = *g_machine;
  for (const char* name : {"frest", "frsqest"}) {
    const std::string n = name;
    const bool root = n == "frsqest";
    for (int i = 0; i < rounds + 16; ++i) {
      const u32 rt = 20 + below(2);
      m.scramble();
      for (u32& w : m.spu.reg[20].word) w = awkwardSingle();
      if (i < 16)  // for certain: a zero exponent in every combination of slots
        for (int k = 0; k < 4; ++k) m.spu.reg[20].word[k] = i >> k & 1 ? (k % 2 ? 0x80000000u : 0) + below(2) * below(8388608) : 0x40490fdb;
      m.spu.floatStatus = below(2) ? Quad{} : Quad{{rnd32() & 0xf07, rnd32() & 0x3f07, rnd32() & 0x3f07, rnd32() & 0xf07}};
      m.spu.pc = 0x100;
      const Quad a = m.spu.reg[20];
      Snapshot want = take(m.spu);
      Bytes status = bytesOf(want.status);
      for (int k = 0; k < 4; ++k)
        if (a.word[k] / 8388608 % 256 == 0 && !bitOf(status, 116 + k)) setBit(status, 116 + k, true);  // DBZ, and no other flag
      want.status = quadOf(status);
      want.pc = 0x104;
      Spu trial = m.spu;
      execute(trial, rr(n, rt, 20, 99));
      want.reg[rt] = trial.reg[rt];  // (looked at below)
      expectRun(n, rr(n, rt, 20, 99), want, {}, "a=" + hex(a));
      const Quad estimate = m.spu.reg[rt];
      m.spu.reg[30] = a;
      m.spu.reg[31] = estimate;
      execute(m.spu, rr("fi", 32, 30, 31));
      for (int k = 0; k < 4; ++k) {
        const u32 x = a.word[k], e = x / 8388608 % 256, y = m.spu.reg[32].word[k];
        if (e == 0) {
          check(estimate.word[k] % 0x80000000u == 0x7fffffff && (!root || estimate.word[k] == 0x7fffffff), n + " of zero is the largest number");
          continue;
        }
        check(root ? y < 0x80000000u : y == 0 || y / 0x80000000u == x / 0x80000000u, n + ": the sign");
        if (!root && e > 252) continue;  // the result may be too small
        const auto value = [](u32 v) { return std::ldexp(1 + (v % 8388608) / 8388608.0, static_cast<int>(v / 8388608 % 256) - 127); };
        const double one = value(x) * value(y) * (root ? value(y) : 1);
        // One step of Newton's method makes an error d of 1/x into d * d (of the root's into 3/2 * d * d), and that has to be below 1 ulp.
        check(std::fabs(one - 1) < (root ? 2 : 1) / 3500.0, n + " is good enough for one step: " + hex(a));
      }
    }
  }
  const Quad none{};
  hand("frest", h2("frest"), none, none, {}, {}, Q(0x7fffffff, 0x7fffffff, 0x7fffffff, 0x7fffffff), {}, Q(0, 0, 0, 0xf00));
  hand("frsqest", h2("frsqest"), none, none, {}, {}, Q(0x7fffffff, 0x7fffffff, 0x7fffffff, 0x7fffffff), {}, Q(0, 0, 0, 0xf00));
}

// ---------------------------------------------------------------- double precision
struct Kind {
  bool negative, nan, infinite, denormal, zero;
  u64 size;
  int exponent;
};
static Kind kindOf(u64 v) {
  const u64 f = v % (u64{1} << 52), e = v / (u64{1} << 52) % 2048;
  return {v >= u64{1} << 63, e == 2047 && f != 0, e == 2047 && f == 0, e == 0 && f != 0, e == 0 && f == 0, e == 0 ? f : f + (u64{1} << 52), static_cast<int>(e == 0 ? 1 : e) - 1075};
}
static Large oneDouble(u64 v) {
  const Kind k = kindOf(v);
  return largeOf(k.negative, k.size, k.exponent);
}
static Large timesDouble(u64 a, u64 b) {  // in four partial products
  const Kind x = kindOf(a), y = kindOf(b);
  Large r;
  r.negative = x.negative != y.negative;
  const u64 half = u64{1} << 27;
  const int e = x.exponent + y.exponent + 2176;
  const u64 parts[2][2] = {{x.size % half, x.size / half}, {y.size % half, y.size / half}};
  for (int i = 0; i < 2; ++i)
    for (int j = 0; j < 2; ++j)
      if (parts[0][i] * parts[1][j] != 0) r.addAt(parts[0][i] * parts[1][j], e + 27 * (i + j));
  return r;
}
struct Rounded {
  u64 bits;
  u32 flags;
};
enum { fOvf = 0x2000, fUnf = 0x1000, fInx = 0x800, fInv = 0x400, fNan = 0x200, fDenorm = 0x100 };  // bits 50 to 55 (p.200)
// IEEE rounding by definition: the two neighbours of the exact size, and which of them the mode wants.
static Rounded roundLarge(const Large& x, int mode, bool toSingle) {
  const int fraction = toSingle ? 23 : 52, bias = toSingle ? 127 : 1023;
  const u64 one = u64{1} << fraction, infinity = static_cast<u64>(2 * bias + 1) * one, sign = x.negative ? infinity + one : 0;
  const auto valueOf = [&](u64 pattern) {  // the pattern after the largest number stands for 2^(bias + 1)
    const u64 e = pattern / one, f = pattern % one;
    return largeOf(false, e == 0 ? f : f + one, static_cast<int>(e == 0 ? 1 : e) - bias - fraction);
  };
  u64 low = 0, high = infinity;
  if (compareSize(x, valueOf(infinity)) >= 0) {
    low = infinity;
  } else {
    while (high - low > 1) {
      const u64 middle = low + (high - low) / 2;
      (compareSize(valueOf(middle), x) <= 0 ? low : high) = middle;
    }
  }
  const bool exact = low != infinity && compareSize(valueOf(low), x) == 0;
  if (exact) return {sign + low, 0};
  const bool awayWanted = (mode == 2 && !x.negative) || (mode == 3 && x.negative);
  if (low == infinity) return {sign + (mode == 0 || awayWanted ? infinity : infinity - 1), fOvf | fInx};
  bool away = awayWanted;
  if (mode == 0) {
    const Large twice = plus(x, x);
    Large both = plus(valueOf(low), valueOf(low + 1));
    both.negative = twice.negative;
    const int c = compareSize(twice, both);
    away = c > 0 || (c == 0 && low % 2 == 1);
  }
  const u64 bits = away ? low + 1 : low;
  u32 flags = fInx;
  if (bits == infinity) flags |= fOvf;
  if (compareSize(x, valueOf(one)) < 0) flags |= fUnf;  // below the smallest normal number before rounding
  return {sign + bits, flags};
}
static Rounded sumOfDoubles(const Kind& p, const Large& x, const Kind& q, const Large& y, int mode) {
  const u64 inf = u64{2047} << 52, top = u64{1} << 63;
  if (p.infinite && q.infinite && p.negative != q.negative) return {inf + (u64{1} << 51), fInv};
  if (p.infinite) return {(p.negative ? top : 0) + inf, 0};
  if (q.infinite) return {(q.negative ? top : 0) + inf, 0};
  const Large s = plus(x, y);
  if (s.zero()) {
    const bool negative = p.negative == q.negative ? p.negative : mode == 3;
    return {negative ? top : 0, 0};
  }
  return roundLarge(s, mode, false);
}

static u64 awkwardDouble() {
  static const u64 v[] = {0, 1ull << 63, 0x3ff0000000000000, 0xbff0000000000000, 0x7ff0000000000000, 0xfff0000000000000, 0x7fefffffffffffff, 0x0010000000000000, 0x800fffffffffffff, 0x0000000000000001, 0x7ff8000000000000, 0xfff0000000000001, 0x3fefffffffffffff, 0x3ff0000000000001, 0x3ca0000000000000, 0x8010000000000001};
  const u64 any = rnd(), sign = any & (1ull << 63), f = rnd() >> 12;
  const u32 kind = below(7), n = below(2046), bit = below(52);
  switch (kind) {
    case 0: return v[n % 16];
    case 1: return any;
    case 2: return sign | u64{1023 - 55 + n % 110} << 52 | f;
    case 3: return sign | u64{1023 + n % 3} << 52 | (bit % 2 ? f % 4 : (1ull << 52) - 1 - f % 4);
    case 4: return sign | u64{(bit % 2 ? 1 : 1987) + n % 60} << 52 | f;
    case 5: return sign | u64{1 + n} << 52 | 1ull << bit;
    default: return sign | u64{480 + n % 80} << 52 | f;  // products near the smallest numbers
  }
}
static u64 dw(const Quad& q, int i) { return u64{q.word[2 * i]} * 4294967296u + q.word[2 * i + 1]; }
static void setDw(Quad& q, int i, u64 v) {
  q.word[2 * i] = static_cast<u32>(v / 4294967296u);
  q.word[2 * i + 1] = static_cast<u32>(v % 4294967296u);
}

// What the instruction calculates with in place of an operand, and the flags for it (pp.197 to 199): a denormal is a zero of its sign.
static u64 operandOf(u64 v, u32& flags) {
  const Kind k = kindOf(v);
  if (k.nan) flags |= k.size % (u64{1} << 52) < u64{1} << 51 ? fNan | fInv : fNan;
  if (!k.denormal) return v;
  flags |= fDenorm;
  return k.negative ? u64{1} << 63 : 0;
}

// Cases worked out by hand from pp.197 to 199, one for each kind of operand. The other half always holds something ordinary, or
// waste, to see that the halves don't touch each other.
static void testDoubleByHand() {
  const u64 one = 0x3ff0000000000000, two = 0x4000000000000000, minus = 1ull << 63, inf = 0x7ff0000000000000, nan = 0x7ff8000000000000;
  const u64 quiet = 0x7ff8000000001234, signaling = 0x7ff0000000001234, tiny = 1, tinier = 0x000fffffffffffff;
  struct Row {
    const char* name;
    u64 a, b, t, result;
    u32 flags;
  };
  const Row rows[] = {
      {"dfa", tiny, one, 0, one, fDenorm},
      {"dfa", tiny, tiny, 0, 0, fDenorm},
      {"dfa", minus | tiny, 0, 0, 0, fDenorm},
      {"dfa", minus | tiny, minus, 0, minus, fDenorm},
      {"dfa", quiet, one, 0, nan, fNan},
      {"dfa", one, minus | quiet, 0, nan, fNan},
      {"dfa", signaling, one, 0, nan, fNan | fInv},
      {"dfa", quiet, tiny, 0, nan, fNan | fDenorm},
      {"dfa", inf, minus | inf, 0, nan, fInv},
      {"dfs", 0x0010000000000000, tinier, 0, 0x0010000000000000, fDenorm},
      {"dfs", one, signaling, 0, nan, fNan | fInv},
      {"dfm", tinier, two, 0, 0, fDenorm},
      {"dfm", minus | tinier, two, 0, minus, fDenorm},
      {"dfm", inf, tiny, 0, nan, fInv | fDenorm},
      {"dfm", quiet, two, 0, nan, fNan},
      {"dfma", tiny, one, minus | tiny, 0, fDenorm},
      {"dfma", one, one, tiny, one, fDenorm},
      {"dfma", inf, 0, quiet, nan, fNan | fInv},
      {"dfma", signaling, one, quiet, nan, fNan | fInv},
      {"dfms", one, quiet, one, nan, fNan},
      {"dfms", two, one, tiny, two, fDenorm},
      {"dfnms", one, minus | quiet, one, nan, fNan},  // no sign: a NaN isn't turned (p.211)
      {"dfnms", one, one, tiny, minus | one, fDenorm},
      {"dfnma", tiny, one, 0, minus, fDenorm},
      {"dfnma", one, one, signaling, nan, fNan | fInv},
      {"frds", tiny, 0, 0, 0, fDenorm},
      {"frds", minus | tinier, 0, 0, minus, fDenorm},
      {"frds", quiet, 0, 0, 0x7fc0000000000000, fNan},
      {"frds", minus | signaling, 0, 0, 0x7fc0000000000000, fNan | fInv},
      {"fesd", 0x00000001ffffffff, 0, 0, 0, fDenorm},
      {"fesd", 0x807fffff00000000, 0, 0, minus, fDenorm},
      {"fesd", 0x7fc0123400000001, 0, 0, nan, fNan},
      {"fesd", 0xff80123400000001, 0, 0, nan, fNan | fInv},
  };
  const auto pair = [](u64 left, u64 right) {
    Quad q{};
    setDw(q, 0, left);
    setDw(q, 1, right);
    return q;
  };
  for (const Row& r : rows)
    for (const Row& other : rows) {
      if (std::string(r.name) != other.name) continue;
      hand(r.name, h2(r.name), pair(r.a, other.a), pair(r.b, other.b), {}, pair(r.t, other.t), pair(r.result, other.result), {}, Q(0, r.flags, other.flags, 0));
    }
  // The compiler's division multiplies like this: the right half is waste, and the left one must come out.
  hand("dfm", h2("dfm"), Q(0x43f77b79, 0x2c185c8e, 0x43f00000, 0), Q(0x3d500000, 0, ~0u, ~0u), {}, {}, Q(0x41577b79, 0x2c185c8e, 0x7ff80000, 0), {}, Q(0, 0, fNan, 0));
  // A flag stays until it is taken back.
  hand("dfa", h2("dfa"), pair(one, one), pair(one, tiny), {}, {}, pair(two, one), Q(0, fNan, fInv, 0), Q(0, fNan, fInv | fDenorm, 0));
}

static void testDouble(int rounds) {
  testDoubleByHand();
  Machine& m = *g_machine;
  for (const char* name : {"dfa", "dfs", "dfm", "dfma", "dfms", "dfnms", "dfnma", "frds", "fesd"}) {
    const std::string n = name;
    const bool addition = n == "dfa" || n == "dfs", product = n[2] == 'm' || n[2] == 'n', withT = product && n != "dfm";
    int unusual = 0, plain = 0;
    for (int i = 0; i < rounds; ++i) {
      const u32 ra = 20 + below(3), rb = 20 + below(3), rt = 20 + below(3);
      for (u32 r = 20; r < 23; ++r)
        for (int k = 0; k < 2; ++k) setDw(m.spu.reg[r], k, awkwardDouble());
      if (i % 8 != 0)  // mostly without not-a-numbers and denormals
        for (u32 r = 20; r < 23; ++r)
          for (int k = 0; k < 2; ++k)
            for (Kind d = kindOf(dw(m.spu.reg[r], k)); d.nan || d.denormal; d = kindOf(dw(m.spu.reg[r], k))) setDw(m.spu.reg[r], k, awkwardDouble());
      if (below(3) == 0 && n != "fesd" && n != "frds")  // nearly cancelling
        for (int k = 0; k < 2; ++k) {
          const u64 a = dw(m.spu.reg[ra], k);
          const Kind d = kindOf(a), e = kindOf(dw(m.spu.reg[rb], k));
          if (d.nan || d.infinite || d.denormal || d.zero) continue;
          if (addition) {
            const u64 other = a ^ u64{below(2)} << 63;
            setDw(m.spu.reg[rb], k, other + below(3));
          }
          else if (withT && !e.nan && !e.infinite && !e.denormal && !e.zero && rt != ra && rt != rb) {
            const u64 t = roundLarge(timesDouble(a, dw(m.spu.reg[rb], k)), 1, false).bits;
            if (!kindOf(t).denormal && !kindOf(t).zero) {
              const u64 other = t ^ u64{below(2)} << 63;
              setDw(m.spu.reg[rt], k, other + below(2));
            }
          }
        }
      if (n == "frds")
        for (int k = 0; k < 2; ++k)
          if (i % 8 != 0 && below(4) != 0) {  // near a single's range and halfway cases
            const u64 e = 1023 - 152 + below(282), sign = u64{below(2)} << 63;
            u64 v = sign | e << 52 | rnd() >> 12;
            if (below(2)) v = v / (1ull << 28) * (1ull << 28) + below(3);
            setDw(m.spu.reg[ra], k, v);
          }
      if (n == "fesd")
        for (int k = 0; k < 4; ++k) {
          u32 v = awkwardSingle();
          const u32 e = v / 8388608 % 256;
          if (i % 8 != 0 && (e == 255 || e == 0)) v &= below(2) ? 0xff800000 : 0xbfffffff, v = v / 8388608 % 256 == 0 ? v & 0x80000000 : v;
          m.spu.reg[ra].word[k] = v;
        }
      if (i % 16 == 0) {  // for certain: each operand, in each half, as one of the kinds that need a flag
        static const u64 kinds[] = {0x7ff8000000000001, 0xfff0000000000001, 0x0000000000000001, 0x800fffffffffffff};
        static const u32 singles[] = {0x7fc00001, 0xff800001, 0x00000001, 0x807fffff};
        const int turn = i / 16, operand = !product && !addition ? 0 : withT ? turn / 8 % 3 : turn / 8 % 2;
        const u32 r = operand == 0 ? ra : operand == 1 ? rb : rt;
        if (n == "fesd") m.spu.reg[r].word[turn % 2 * 2] = singles[turn / 2 % 4];
        else setDw(m.spu.reg[r], turn % 2, kinds[turn / 2 % 4]);
      }
      const int modes[2] = {static_cast<int>(below(4)), static_cast<int>(below(4))};
      m.spu.floatStatus = Quad{{static_cast<u32>(modes[0] * 1024 + modes[1] * 256), below(2) ? 0 : rnd32() & 0x3f07, below(2) ? 0 : rnd32() & 0x3f07, 0}};
      m.spu.pc = below(65536) * 4;
      Snapshot want = take(m.spu);
      const Quad a = m.spu.reg[ra], b = m.spu.reg[rb], t = m.spu.reg[rt];
      bool met = false;
      Quad result{};
      for (int k = 0; k < 2; ++k) {
        Rounded r{0, 0};
        u32 operands = 0;
        const bool one = n == "fesd" || n == "frds";
        const u64 x = n == "fesd" ? 0 : operandOf(dw(a, k), operands), y = one ? 0 : operandOf(dw(b, k), operands), z = withT ? operandOf(dw(t, k), operands) : 0;
        if (n == "fesd") {
          const u32 v = a.word[2 * k], e = v / 8388608 % 256, f = v % 8388608;
          if (e == 0 && f != 0) operands = fDenorm;
          if (e == 255 && f != 0) operands = f < 4194304 ? fNan | fInv : fNan;
          if (e == 255) r.bits = u64{2047} << 52;
          else if (e != 0) r.bits = roundLarge(largeOf(false, f + 8388608, static_cast<int>(e) - 150), 1, false).bits;
          r.bits += u64{v / 0x80000000u} << 63;
        } else if (n == "frds") {
          const Kind d = kindOf(x);
          if (d.infinite) r.bits = 0x7f800000 + (d.negative ? 0x80000000u : 0);
          else if (d.zero) r.bits = d.negative ? 0x80000000u : 0;
          else if (!d.nan) r = roundLarge(oneDouble(x), modes[k], true);
          r.bits *= 4294967296u;
        } else if (addition) {
          const u64 y2 = n == "dfs" ? y ^ (1ull << 63) : y;
          if (!(operands & fNan)) r = sumOfDoubles(kindOf(x), oneDouble(x), kindOf(y2), oneDouble(y2), modes[k]);
        } else {
          const Kind p = kindOf(x), q = kindOf(y);
          if ((p.infinite && q.zero) || (p.zero && q.infinite)) {
            r = {0x7ff8000000000000, fInv};  // (also when RT is not a number)
          } else if (!(operands & fNan)) {
            {
              Kind w{p.negative != q.negative, false, p.infinite || q.infinite, false, p.zero || q.zero, 0, 0};
              const Large pq = w.infinite ? Large{} : timesDouble(x, y);
              if (!withT) {
                if (w.infinite) r.bits = (w.negative ? 1ull << 63 : 0) + (u64{2047} << 52);
                else if (w.zero) r.bits = w.negative ? 1ull << 63 : 0;
                else r = roundLarge(pq, modes[k], false);
              } else {
                const u64 z2 = n == "dfms" || n == "dfnms" ? z ^ (1ull << 63) : z;
                r = sumOfDoubles(w, pq, kindOf(z2), oneDouble(z2), modes[k]);
                if (n[2] == 'n' && !kindOf(r.bits).nan) r.bits ^= 1ull << 63;
              }
            }
          }
        }
        if (operands & fNan) r.bits = n == "frds" ? 0x7fc0000000000000 : 0x7ff8000000000000;
        setDw(result, k, r.bits);
        want.status.word[1 + k] |= r.flags | operands;
        met = met || operands != 0;
      }
      const std::string note = "a=" + hex(a) + " b=" + hex(b) + " t=" + hex(t) + " modes " + std::to_string(modes[0]) + std::to_string(modes[1]);
      ++(met ? unusual : plain);
      want.reg[rt] = result;
      want.pc = (want.pc + 4) % kStore;
      expectRun(n, rr(n, rt, ra, rb), want, {}, note);
    }
    check(unusual > 0 && plain > rounds / 2, n + ": the test met both unusual and ordinary operands");
  }

  // The optional instructions: switched off by the list's functions, and checked behind the switch.
  struct Optional {
    const char* name;
    Operation behind;
  };
  for (const Optional& o : {Optional{"dfceq", detail::doubleEqual}, Optional{"dfcmeq", detail::doubleSizeEqual}, Optional{"dfcgt", detail::doubleGreater}, Optional{"dfcmgt", detail::doubleSizeGreater}}) {
    const std::string n = o.name;
    for (int i = 0; i < rounds; ++i) {
      for (int k = 0; k < 2; ++k) {
        setDw(m.spu.reg[20], k, awkwardDouble());
        setDw(m.spu.reg[21], k, below(2) ? awkwardDouble() : dw(m.spu.reg[20], k) ^ u64{below(2)} << 63);
      }
      m.spu.floatStatus = {};
      m.spu.pc = 0;
      Snapshot want = take(m.spu);
      const u32 word = rr(n, 22, 20, 21);
      if (!kHasDoubleCompare) expectRun(n, word, want, {Outcome::NotAnInstruction});
      bool isOpen = false;
      for (int k = 0; k < 2; ++k) {
        const u64 x = dw(m.spu.reg[20], k), y = dw(m.spu.reg[21], k);
        const Kind p = kindOf(x), q = kindOf(y);
        isOpen = isOpen || p.denormal || q.denormal;
        bool yes = false;
        if (p.nan || q.nan) {
          want.status.word[1 + k] |= fInv;
        } else {
          Large u = p.infinite ? largeOf(p.negative, 1, 1500) : oneDouble(x), v = q.infinite ? largeOf(q.negative, 1, 1500) : oneDouble(y);
          if (n[3] == 'm') u.negative = v.negative = false;
          v.negative = !v.negative;
          const Large d = plus(u, v);
          yes = n.find("eq") != std::string::npos ? d.zero() : !d.zero() && !d.negative;
        }
        setDw(want.reg[22], k, yes ? ~u64{0} : 0);
      }
      if (isOpen) want = take(m.spu);
      const Answer got = o.behind(m.spu, word);
      check(got.outcome == (isOpen ? Outcome::NotImplemented : Outcome::Done) && same(want, m.spu), n + " behind its switch" + difference(want, m.spu));
      if (kHasDoubleCompare) ++g_runs[n];
    }
  }
  const u64 special[8] = {0x7ff0000000000001, 0x7ff0000000000000, 0xfff0000000000000, 0, 1ull << 63, 1, 0x800fffffffffffff, 0x3ff0000000000000};
  for (int i7 = 0; i7 < 128; ++i7)
    for (int s = 0; s < 8; ++s) {
      setDw(m.spu.reg[20], 0, special[s]);
      setDw(m.spu.reg[20], 1, special[7 - s]);
      m.spu.floatStatus = {};
      Snapshot want = take(m.spu);
      const u32 word = ri7("dftsv", 22, 20, i7);
      if (!kHasDoubleCompare) expectRun("dftsv", word, want, {Outcome::NotAnInstruction});
      else ++g_runs["dftsv"];
      setDw(want.reg[22], 0, s < 7 && i7 / (64 >> s) % 2 == 1 ? ~u64{0} : 0);
      setDw(want.reg[22], 1, s > 0 && i7 / (64 >> (7 - s)) % 2 == 1 ? ~u64{0} : 0);
      const Answer got = detail::doubleIsSpecial(m.spu, word);
      check(got == Answer{} && same(want, m.spu), "dftsv behind its switch" + difference(want, m.spu));
    }
}

// ---------------------------------------------------------------- status register and what is left open
static void testStatusAndOpen() {
  Machine& m = *g_machine;
  m.scramble();
  m.spu.pc = 400;
  m.spu.floatStatus = {};
  m.spu.reg[30] = Q(~0u, ~0u, ~0u, ~0u);
  Snapshot want = take(m.spu);
  want.pc = 404;
  // Used: 20-23, 29-31; 50-55, 61-63; 82-87, 93-95; 116-119, 125-127 (p.200).
  Bytes used{};
  for (int b : {20, 21, 22, 23, 29, 30, 31, 50, 51, 52, 53, 54, 55, 61, 62, 63, 82, 83, 84, 85, 86, 87, 93, 94, 95, 116, 117, 118, 119, 125, 126, 127}) setBit(used, b, true);
  want.status = quadOf(used);
  expectRun("fscrwr", rr("fscrwr", 5, 30, 6), want);  // RT and RB are not used
  want.reg[31] = want.status;
  want.pc = 408;
  expectRun("fscrrd", rr("fscrrd", 31, 1, 2), want);
  m.spu.reg[30] = Q(0x100, 0x2000, 0x400, 0x800);
  want = take(m.spu);
  want.pc += 4;
  want.status = Q(0x100, 0x2000, 0x400, 0x800);
  expectRun("fscrwr", rr("fscrwr", 0, 30, 0), want);
  // No special register is defined: zeros, and nothing (pp.244, 245). For every number of one.
  for (u32 sa = 0; sa < 128; ++sa) {
    m.spu.reg[40] = Q(1, 2, 3, 4);
    want = take(m.spu);
    want.pc += 4;
    expectRun("mtspr", rr("mtspr", 40, sa, 127), want);
    want.pc += 4;
    want.reg[40] = Quad{};
    expectRun("mfspr", rr("mfspr", 40, sa, 127), want);
  }
  for (const char* n : {"nop", "lnop", "sync", "dsync", "hbr", "hbra", "hbrr"})
    for (u32 fields : {0u, 0x1fffffu}) {
      want = take(m.spu);
      want.pc += 4;
      const u32 room = n[0] == 'h' && n[3] != 0 ? 0x1ffffffu : 0x1fffffu;
      expectRun(n, opcodeOf(n) + (fields & room), want);
    }
  m.spu.floatStatus = {};
}

// ---------------------------------------------------------------- memory
static void testMemory(int rounds) {
  Machine& m = *g_machine;
  std::vector<u8> copy(m.store, m.store + kStore);
  const auto wanted = [](i64 address) { return static_cast<u32>(mod(address, kStore) / 16 * 16); };
  const auto one = [&](const std::string& n, u32 word, u32 rt, i64 address) {
    const u32 at = wanted(address);
    Snapshot want = take(m.spu);
    want.pc = (want.pc + 4) % kStore;
    if (n[0] == 'l') {
      Bytes b;
      std::copy(copy.begin() + at, copy.begin() + at + 16, b.begin());
      want.reg[rt] = quadOf(b);
    } else {
      const Bytes b = bytesOf(want.reg[rt]);
      std::copy(b.begin(), b.end(), copy.begin() + at);
    }
    expectRun(n, word, want, {}, "address " + std::to_string(at));
    // The place itself and both neighbours, also around the end.
    for (int d = -16; d < 32; ++d) {
      const u32 p = static_cast<u32>(mod(i64{at} + d, kStore));
      if (m.store[p] != copy[p]) {
        check(false, n + " left wrong bytes at " + std::to_string(p));
        std::copy(copy.begin(), copy.end(), m.store);
        return;
      }
    }
    check(true, "");
  };
  static const u32 bases[] = {0, 15, 16, 0x3fff0, 0x3ffff, 0x40000, 0x40008, 0xffffffff, 0xfffffff0, 0x80000000, 0x7fffffff, 0x3e000};
  for (int i = 0; i < rounds; ++i) {
    m.scramble();
    const u32 ra = 50 + below(3), rb = 50 + below(3), rt = 50 + below(3);
    if (below(2)) m.spu.reg[ra].word[0] = bases[below(12)];
    if (below(2)) m.spu.reg[rb].word[0] = bases[below(12)];
    m.spu.pc = below(3) ? below(65536) * 4 : below(2) ? 0 : kStore - 4;
    const i64 a = m.spu.reg[ra].word[0], b = m.spu.reg[rb].word[0], pc = m.spu.pc;
    static const int tens[] = {-512, -1, 0, 1, 511}, sixteens[] = {-32768, -1, 0, 1, 3, 4, 32767};
    const int i10 = below(2) ? tens[below(5)] : static_cast<int>(below(1024)) - 512;
    const int i16 = below(2) ? sixteens[below(7)] : static_cast<int>(below(65536)) - 32768;
    switch (i % 8) {
      case 0: one("lqd", ri10("lqd", rt, ra, i10), rt, a + i10 * 16); break;
      case 1: one("stqd", ri10("stqd", rt, ra, i10), rt, a + i10 * 16); break;
      case 2: one("lqx", rr("lqx", rt, ra, rb), rt, a + b); break;
      case 3: one("stqx", rr("stqx", rt, ra, rb), rt, a + b); break;
      case 4: one("lqa", ri16("lqa", rt, i16), rt, i64{i16} * 4); break;
      case 5: one("stqa", ri16("stqa", rt, i16), rt, i64{i16} * 4); break;
      case 6: one("lqr", ri16("lqr", rt, i16), rt, pc + i64{i16} * 4); break;
      default: one("stqr", ri16("stqr", rt, i16), rt, pc + i64{i16} * 4); break;
    }
  }
  check(std::equal(copy.begin(), copy.end(), m.store), "local store as a whole after all stores");
}

// ---------------------------------------------------------------- branches, halts, stop, interrupts
static void testBranches() {
  Machine& m = *g_machine;
  static const int offsets[] = {0, 1, 2, -1, 32767, -32768, 100, -100};
  static const u32 places[] = {0, 4, 0x100, 0x3fffc, 0x20000};
  static const u32 tests[] = {0, 1, 0x10000, 0xffff0000, 0x80000000, 0xffffffff, 0x8000};
  for (u32 pc : places)
    for (int o : offsets) {
      const u32 there = static_cast<u32>(mod(i64{pc} + 4 * o, kStore)), fixed = static_cast<u32>(mod(4 * o, kStore)), next = (pc + 4) % kStore;
      const auto go = [&](const std::string& n, u32 rt, u32 target, bool link) {
        m.spu.pc = pc;
        Snapshot want = take(m.spu);
        want.pc = target;
        if (link) want.reg[rt] = Q(next, 0, 0, 0);
        expectRun(n, ri16(n, rt, o), want, {}, "from " + std::to_string(pc) + " by " + std::to_string(o));
      };
      m.scramble();
      go("br", 7, there, false);
      go("bra", 7, fixed, false);
      go("brsl", 7, there, true);
      go("brasl", 7, fixed, true);
      for (u32 t : tests) {
        m.spu.reg[8] = Quad{{t, rnd32(), rnd32(), rnd32()}};
        go("brnz", 8, t != 0 ? there : next, false);
        go("brz", 8, t == 0 ? there : next, false);
        go("brhnz", 8, t % 65536 != 0 ? there : next, false);
        go("brhz", 8, t % 65536 == 0 ? there : next, false);
      }
    }

  // Through a register. D is bit 12, E is bit 13.
  const u32 kD = 1u << 19, kE = 1u << 18;
  for (u32 pc : places)
    for (u32 target : {0u, 0x1003u, 0x3ffffu, 0x40004u, 0xfffffffdu})
      for (u32 t : tests)
        for (int de = 0; de < 4; ++de)
          for (int on = 0; on < 2; ++on)
            for (int event = 0; event < 2; ++event) {
              const u32 bits = (de & 2 ? kD : 0) + (de & 1 ? kE : 0), there = target % kStore / 4 * 4, next = (pc + 4) % kStore;
              const auto go = [&](const std::string& n, u32 rt, bool taken, bool link, u32 where) {
                m.spu.pc = pc;
                m.spu.interruptsOn = on != 0;
                Snapshot want = take(m.spu);
                const u32 word = rr(n, rt, 12, 0) + bits;
                if (de == 3 && taken) {  // reserved (pp.178 to 189); not taken, they mean nothing
                  expectRun(n, word, want, {Outcome::NotImplemented});
                  return;
                }
                want.pc = taken ? where : next;
                if (taken && de != 0) want.ints = de == 1;
                if (link) want.reg[rt] = Q(next, 0, 0, 0);
                expectRun(n, word, want, {}, "to " + std::to_string(target));
              };
              m.door.event = event != 0;
              m.spu.reg[12] = Q(target, 1, 2, 3);
              m.spu.reg[13] = Q(t, 9, 9, 9);
              m.spu.interruptReturn = target;
              go("biz", 13, t == 0, false, there);
              go("binz", 13, t != 0, false, there);
              go("bihz", 13, t % 65536 == 0, false, there);
              go("bihnz", 13, t % 65536 != 0, false, there);
              if (t != 0) continue;
              go("bi", 13, true, false, there);
              m.spu.reg[12] = Q(target ^ 0x40, 0, 0, 0);  // iret doesn't use RA
              go("iret", 13, true, false, there);
              for (u32 rt : {13u, 12u}) {  // 12: the link goes over the target's register
                m.spu.reg[12] = Q(target, 1, 2, 3);
                go("bisl", rt, true, true, there);
                m.spu.reg[12] = Q(target, 1, 2, 3);
                go("bisled", rt, event != 0, true, there);
              }
            }
  m.door.event = false;
  m.spu.interruptsOn = false;

  // Halts. The condition is about the preferred slot only.
  static const i64 values[] = {0, 1, -1, 511, 512, -512, -513, 2147483647, -2147483648ll, 5, 6};
  m.scramble();
  for (i64 x : values)
    for (i64 y : values) {
      const u32 ux = static_cast<u32>(x), uy = static_cast<u32>(y);
      const auto halt = [&](const std::string& n, u32 word, bool yes) {
        m.spu.pc = 0x3fffc;
        Snapshot want = take(m.spu);
        want.pc = 0;
        expectRun(n, word, want, {yes ? Outcome::Halted : Outcome::Done}, std::to_string(x) + " " + std::to_string(y));
      };
      m.spu.reg[14] = Q(ux, uy, uy, uy);
      m.spu.reg[15] = Q(uy, ux, ux, ux);
      halt("heq", rr("heq", 16, 14, 15), x == y);
      halt("hgt", rr("hgt", 16, 14, 15), x > y);
      halt("hlgt", rr("hlgt", 16, 14, 15), i64{ux} > i64{uy});
      if (y < -512 || y > 511) continue;
      halt("heqi", ri10("heqi", 16, 14, static_cast<int>(y)), x == y);
      halt("hgti", ri10("hgti", 16, 14, static_cast<int>(y)), x > y);
      halt("hlgti", ri10("hlgti", 16, 14, static_cast<int>(y)), i64{ux} > i64{uy});
    }
  for (u32 code : {0u, 1u, 0x2000u, 0x3fffu, 0x1234u})
    for (u32 reserved : {0u, 0x7fu}) {
      m.spu.pc = 0x3fffc;
      Snapshot want = take(m.spu);
      want.pc = 0;
      expectRun("stop", opcodeOf("stop") + reserved * 16384 + code, want, {Outcome::Stopped, static_cast<std::uint16_t>(code)});
    }
}

// Stops as stop does, wherever it is, and its registers are no code (p.239).
static void testStopd() {
  Machine& m = *g_machine;
  for (u32 pc : {0u, 0x100u, 0x3fffcu})
    for (u32 fields : {0u, 0x1fffffu, 0x102u, 0x0b89ccu}) {
      m.spu.pc = pc;
      Snapshot want = take(m.spu);
      want.pc = (pc + 4) % kStore;
      expectRun("stopd", opcodeOf("stopd") + fields, want, {Outcome::Stopped, 0xffff});
    }
}

// The way translated code runs an instruction: the word is a constant, so the compiler works most of it out. It has to come out like
// the interpreter's, to the last bit.
template <Operation kOperation, PcUse kPc, u32 kWord>
[[gnu::noinline]] static Answer translated(Spu& spu) {
  return detail::runAndGoOn<kOperation, kPc>(spu, kWord);
}
static void testTranslated(int rounds) {
  Machine& m = *g_machine;
  struct Piece {
    const char* name;
    u32 word;
    Answer (*run)(Spu&);
  };
  constexpr u32 k2 = 11u << 14 | 10u << 7 | 9u, kSame = 9u << 14 | 9u << 7 | 9u, kBoth = 3u << 18 | 10u << 7 | 9u;
#define PIECE(name, pc, opcode, fields) {#name, u32{opcode} << 21 | (fields), translated<op_##name, PcUse::pc, u32{opcode} << 21 | (fields)>}
#define PIECES(name, opcode) PIECE(name, NEXT, opcode, k2), PIECE(name, NEXT, opcode, kSame)
  const Piece pieces[] = {
      PIECES(frest, 0b00110111000), PIECES(frsqest, 0b00110111001), PIECES(fi, 0b01111010100),
      PIECES(dfa, 0b01011001100), PIECES(dfs, 0b01011001101), PIECES(dfm, 0b01011001110),
      PIECES(dfma, 0b01101011100), PIECES(dfms, 0b01101011101), PIECES(dfnms, 0b01101011110), PIECES(dfnma, 0b01101011111),
      PIECES(fesd, 0b01110111000), PIECES(frds, 0b01110111001), PIECES(mfspr, 0b00000001100), PIECES(mtspr, 0b00100001100),
      PIECE(stopd, SETS, 0b00101000000, k2),
      PIECE(biz, SETS, 0b00100101000, kBoth), PIECE(binz, SETS, 0b00100101001, kBoth), PIECE(bihz, SETS, 0b00100101010, kBoth),
      PIECE(bihnz, SETS, 0b00100101011, kBoth), PIECE(bisled, SETS, 0b00110101011, kBoth), PIECE(bi, SETS, 0b00110101000, kBoth),
  };
#undef PIECES
#undef PIECE
  for (const Piece& p : pieces) {
    check(p.word >> 21 == opcodeOf(p.name) >> 21, std::string("the opcode of ") + p.name);
    for (int i = 0; i < rounds / 4; ++i) {
      for (u32 r = 9; r < 12; ++r) {
        if (p.name[0] == 'd' || std::strcmp(p.name, "frds") == 0)
          for (int k = 0; k < 2; ++k) setDw(m.spu.reg[r], k, awkwardDouble());
        else
          for (u32& w : m.spu.reg[r].word) w = below(3) ? awkwardSingle() : 0;
      }
      m.spu.floatStatus = Quad{{rnd32() & 0xf07, rnd32() & 0x3f07, rnd32() & 0x3f07, rnd32() & 0xf07}};
      m.spu.pc = below(65536) * 4;
      m.spu.interruptsOn = below(2) != 0;
      m.door.event = below(2) != 0;
      Spu other = m.spu;
      const Answer mine = execute(m.spu, p.word), theirs = p.run(other);
      check(mine == theirs && same(take(m.spu), other), std::string(p.name) + " with a constant word differs:" + difference(take(m.spu), other));
    }
  }
  m.door.event = false;
  m.spu.interruptsOn = false;
  m.spu.floatStatus = {};
}

static void testChannels() {
  Machine& m = *g_machine;
  TestDoor& d = m.door;
  for (u32 channel : {0u, 1u, 14u, 64u, 127u})
    for (ChannelReply reply : {ChannelReply::Taken, ChannelReply::NotNow, ChannelReply::NoSuchChannel}) {
      m.scramble();
      m.spu.pc = 0x3fffc;
      d = TestDoor{};
      d.reply = reply;
      d.toRead = awkward();
      d.leftover = Q(1, 2, 3, 4);
      d.count = rnd32();
      const Answer answer{reply == ChannelReply::Taken ? Outcome::Done : reply == ChannelReply::NotNow ? Outcome::WaitingForChannel : Outcome::NotImplemented};
      Snapshot want = take(m.spu);
      if (reply == ChannelReply::Taken) {
        want.reg[33] = d.toRead;
        want.pc = 0;
      }
      expectRun("rdch", rr("rdch", 33, channel, 0), want, answer);
      check(d.reads == 1 && d.writes == 0 && d.channel == static_cast<int>(channel), "rdch asks the door once, for its channel");
      m.spu.pc = 8;
      want = take(m.spu);
      if (reply == ChannelReply::Taken) {
        want.pc = 12;
        if (channel == 14) want.srr0 = want.reg[34].word[0];
      }
      expectRun("wrch", rr("wrch", 34, channel, 0), want, answer);
      check(d.reads == 1 && d.writes == 1 && d.channel == static_cast<int>(channel) && (reply != ChannelReply::Taken || d.written == m.spu.reg[34]), "wrch gives the door the whole register");
      m.spu.pc = 16;
      want = take(m.spu);
      want.reg[35] = Q(d.count, 0, 0, 0);
      want.pc = 20;
      expectRun("rchcnt", rr("rchcnt", 35, channel, 0), want);
      check(d.reads == 1 && d.writes == 1 && d.counts == 1 && d.channel == static_cast<int>(channel), "rchcnt only asks for the count");
    }
  d = TestDoor{};
}

// ---------------------------------------------------------------- whole programs in local store
static void putWord(u32 address, u32 word) {
  for (int i = 0; i < 4; ++i) g_machine->store[address + i] = static_cast<u8>(word >> (24 - 8 * i));
}
static void testPrograms() {
  Machine& m = *g_machine;
  Spu& s = m.spu;
  // 1 + 2 + ... + 100 = 5050
  s.pc = 0x100;
  putWord(0x100, ri16("il", 3, 100));
  putWord(0x104, ri16("il", 4, 0));
  putWord(0x108, rr("a", 4, 4, 3));
  putWord(0x10c, ri10("ai", 3, 3, -1));
  putWord(0x110, ri16("brnz", 3, -2));
  putWord(0x114, opcodeOf("stop") + 0x2abc);
  u64 done = 0;
  Answer a = run(s, 1000, &done);
  check(a == Answer{Outcome::Stopped, 0x2abc} && s.reg[4] == Q(5050, 5050, 5050, 5050) && s.pc == 0x118 && done == 2 + 300 + 1, "a loop that adds 1 to 100");
  s.pc = 0x100;
  a = run(s, 7, &done);
  check(a == Answer{} && done == 7 && s.pc == 0x110 && s.reg[4].word[0] == 199, "run stops after the number asked for");
  a = run(s, 0, &done);
  check(a == Answer{} && done == 0 && s.pc == 0x110, "run with 0 does nothing");

  // Waiting: nothing changes, and the same instruction runs once the door is ready.
  m.door.reply = ChannelReply::NotNow;
  s.pc = 0x200;
  putWord(0x200, rr("nop", 0, 0, 0));
  putWord(0x204, rr("rdch", 5, 29, 0));
  putWord(0x208, rr("heq", 0, 5, 5));
  a = run(s, 10, &done);
  check(a.outcome == Outcome::WaitingForChannel && done == 1 && s.pc == 0x204, "run waits at a channel");
  m.door.reply = ChannelReply::Taken;
  m.door.toRead = Q(1, 2, 3, 4);
  a = run(s, 10, &done);
  check(a.outcome == Outcome::Halted && done == 2 && s.pc == 0x20c && s.reg[5] == Q(1, 2, 3, 4), "and goes on when it is ready");

  // Code that changes itself: the stored instruction is the one that runs. Around the end of local store too.
  Bytes code{};
  put(code, 4, 0, ri16("il", 6, 77));
  put(code, 4, 1, opcodeOf("stop") + 1);
  s.reg[7] = quadOf(code);
  putWord(0x3fff8, ri16("stqa", 7, 0));
  putWord(0x3fffc, opcodeOf("sync"));
  s.pc = 0x3fff8;
  a = run(s, 10, &done);
  check(a == Answer{Outcome::Stopped, 1} && s.reg[6].word[0] == 77 && done == 4 && s.pc == 8, "changed code runs, across the end of local store");

  // Interrupts: off, then on with no event, then on with one; the handler at 0 returns with iret and switches them on again.
  putWord(0, ri10("ai", 8, 8, 1));
  putWord(4, rr("iret", 0, 0, 0) + (1u << 18));
  for (u32 p = 0x300; p < 0x320; p += 4) putWord(p, ri10("ai", 9, 9, 1));
  s.reg[8] = s.reg[9] = Quad{};
  s.pc = 0x300;
  s.interruptsOn = false;
  m.door.event = true;
  run(s, 2);
  check(s.pc == 0x308 && s.reg[8].word[0] == 0, "no interrupt while they are off");
  s.interruptsOn = true;
  m.door.event = false;
  run(s, 2);
  check(s.pc == 0x310 && s.reg[8].word[0] == 0 && s.interruptsOn, "no interrupt without an event");
  m.door.event = true;
  a = step(s);
  check(a == Answer{} && s.pc == 4 && s.interruptReturn == 0x310 && !s.interruptsOn && s.reg[8].word[0] == 1, "an event goes to address 0 with interrupts off");
  a = step(s);
  check(a == Answer{} && s.pc == 0x310 && s.interruptsOn && s.reg[9].word[0] == 4, "iret goes back and switches interrupts on");
  // A waiting channel instruction is interrupted and runs again afterwards.
  putWord(0x310, rr("rdch", 5, 29, 0));
  m.door.reply = ChannelReply::NotNow;
  m.door.event = false;
  check(step(s).outcome == Outcome::WaitingForChannel && s.pc == 0x310, "waiting with interrupts on");
  m.door.event = true;
  step(s);
  m.door.event = false;
  step(s);
  check(s.pc == 0x310 && s.reg[8].word[0] == 2, "back at the waiting instruction");
  m.door = TestDoor{};
  s.interruptsOn = false;

  // Words that are no instruction: every value of the first 11 bits.
  int missing = 0, found = 0;
  for (u32 v = 0; v < 2048; ++v) {
    const char* name = nullptr;
    for (const Code& c : kCodes) {
      const u32 n = static_cast<u32>(std::strlen(c.bits));
      if ((opcodeOf(c.name) >> (32 - n)) == v >> (11 - n)) name = c.name;
    }
    const u32 word = v << 21 | (rnd32() & 0x1fffff);
    const Instruction* known = identify(word);
    if (name != nullptr) {
      ++found;
      check(known != nullptr && std::string(known->name) == name, std::string("the list knows ") + name);
    } else {
      ++missing;
      check(known == nullptr, "the list has nothing for " + std::to_string(v));
      const Snapshot want = take(s);
      check(execute(s, word) == Answer{Outcome::NotAnInstruction} && same(want, s), "a word that is no instruction changes nothing");
    }
  }
  check(missing > 0 && found > 0, "both kinds of words were tried");
}

// ---------------------------------------------------------------- the list
static void testList() {
  const std::size_t count = sizeof kInstructions / sizeof kInstructions[0], own = sizeof kCodes / sizeof kCodes[0];
  check(count == own && own == 199, "199 instructions, as in appendix A");
  for (const Code& c : kCodes) {
    const Instruction* found = nullptr;
    for (const Instruction& i : kInstructions)
      if (std::string(i.name) == c.name) found = &i;
    const u32 bits = static_cast<u32>(std::strlen(c.bits));
    if (!check(found != nullptr, std::string("in the list: ") + c.name)) continue;
    check(found->opcodeBits == bits && u32{found->opcode} == opcodeOf(c.name) >> (32 - bits), std::string("opcode of ") + c.name);
    // The length of the opcode follows from the format (2.3).
    static const std::map<Format, u32> lengths = {{Format::RR, 11}, {Format::RRR, 4}, {Format::RI7, 11}, {Format::RI8, 10}, {Format::RI10, 8}, {Format::RI16, 9}, {Format::RI18, 7}, {Format::CHANNEL, 11}, {Format::STOP, 11}};
    if (found->format != Format::HINT) check(lengths.at(found->format) == bits, std::string("format of ") + c.name);
  }
  // What the list says about pc is what the functions do.
  Machine& m = *g_machine;
  for (const Instruction& i : kInstructions) {
    if (!kHasDoubleCompare && std::string(i.name).rfind("dfc", 0) == 0) continue;
    m.scramble();
    m.spu.reg[1] = Q(0x3f800000, 0x3f800000, 0x3f800000, 0x3f800000);
    m.spu.pc = 0x1000;
    const Spu before = m.spu;
    const u32 word = u32{i.opcode} << (32 - i.opcodeBits) | (i.format == Format::RI8 ? 150u << 14 : 1u << 14) | 1u << 7 | 1u;
    const Answer answer = functions().at(i.name).run(m.spu, word);
    if (answer.outcome == Outcome::NotImplemented || answer.outcome == Outcome::NotAnInstruction) continue;
    check((i.pc == PcUse::SETS) == (m.spu.pc != 0x1000), std::string("use of pc: ") + i.name);
    if (i.pc == PcUse::NEXT) {  // the same result from any address
      const Quad first = m.spu.reg[1];
      const Quad stored = loadQuad(m.spu, 0x2000);
      m.spu = before;
      m.spu.pc = 0x2000;
      functions().at(i.name).run(m.spu, word);
      check(m.spu.reg[1] == first && loadQuad(m.spu, 0x2000) == stored && m.spu.pc == 0x2000, std::string("doesn't need pc: ") + i.name);
    }
    m.spu.floatStatus = {};
  }
}

// ---------------------------------------------------------------- the host's own settings must not matter
static u64 floatFingerprint() {
  Machine& m = *g_machine;
  g_seed = 12345;
  u64 h = 1469598103934665603ull;
  for (Quad& r : m.spu.reg) r = Quad{};  // an instruction that isn't implemented leaves its target as it was
  m.spu.floatStatus = {};
  for (int i = 0; i < 4000; ++i) {
    for (u32 r = 1; r < 5; ++r)
      for (u32& w : m.spu.reg[r].word) w = awkwardSingle();
    for (int k = 0; k < 2; ++k) {
      setDw(m.spu.reg[5], k, awkwardDouble());
      setDw(m.spu.reg[6], k, awkwardDouble());
    }
    // (every line of the estimates' two tables comes by: the first 6 bits of the fraction and of the exponent's end)
    m.spu.reg[1].word[0] = 0x3f800000 + static_cast<u32>(i % 128) * 0x20000 + static_cast<u32>(i / 128 % 2) * 0x800000;
    for (const char* n : {"frest", "frsqest"}) {
      execute(m.spu, rr(n, 9, 1, 0));
      for (u32 w : m.spu.reg[9].word) h = (h ^ w) * 1099511628211ull;
    }
    for (const char* n : {"fa", "fm", "fi", "dfa", "dfm", "dfma", "frds"}) execute(m.spu, rr(n, 7, n[0] == 'f' && n[1] != 'r' ? 1 : 5, n[0] == 'f' ? 2 : 6));
    execute(m.spu, rrr("fma", 8, 1, 2, 3));
    for (u32 r : {7u, 8u})
      for (u32 w : m.spu.reg[r].word) h = (h ^ w) * 1099511628211ull;
    for (u32 w : m.spu.floatStatus.word) h = (h ^ w) * 1099511628211ull;
  }
  m.spu.floatStatus = {};
  return h;
}
static u64 g_endOfInputs = 0;
static void testHostSettings() {
  g_endOfInputs = g_seed;
  const u64 normal = floatFingerprint();
  std::printf("fingerprint of the floating-point results: %016llx\n", static_cast<unsigned long long>(normal));
  for (int mode : {FE_UPWARD, FE_DOWNWARD, FE_TOWARDZERO}) {
    std::fesetround(mode);
    const u64 other = floatFingerprint();
    std::fesetround(FE_TONEAREST);
    check(other == normal, "the host's rounding mode doesn't matter");
  }
#if defined(__x86_64__) || defined(_M_X64)
  const unsigned saved = _mm_getcsr();
  _mm_setcsr(saved | 0x8040);  // tiny numbers become zero, in and out
  const u64 other = floatFingerprint();
  _mm_setcsr(saved);
  check(other == normal, "the host's handling of tiny numbers doesn't matter");
#endif
}

// ---------------------------------------------------------------- other threads
static void testThreads() {
  // The SPU stores registers whose halves each hold one number twice, and loads what the other thread stores the same way in single 8-byte
  // pieces. Neither may ever see a half made of two different numbers.
  Machine& m = *g_machine;
  auto* shared = reinterpret_cast<detail::SharedDword*>(m.store + 0x8000);
  for (int i = 0; i < 4; ++i) __atomic_store_n(shared + i, u64{0}, __ATOMIC_RELAXED);
  std::atomic<bool> stop{false}, torn{false};
  std::thread other([&] {
    for (u32 n = 1; !stop.load(); ++n) {
      const u64 seen = __atomic_load_n(shared + n % 2, __ATOMIC_RELAXED);
      if (static_cast<u32>(seen >> 32) != static_cast<u32>(seen)) torn = true;
      __atomic_store_n(shared + 2 + n % 2, u64{__builtin_bswap32(n)} << 32 | __builtin_bswap32(n), __ATOMIC_RELAXED);
    }
  });
  bool spuTorn = false;
  for (u32 n = 0; n < 200000; ++n) {
    m.spu.reg[60] = Q(n, n, ~n, ~n);
    execute(m.spu, ri16("stqa", 60, 0x2000));
    execute(m.spu, ri16("lqa", 61, 0x2004));
    const Quad& q = m.spu.reg[61];
    if (q.word[0] != q.word[1] || q.word[2] != q.word[3]) spuTorn = true;
  }
  stop = true;
  other.join();
  check(!torn, "another thread never sees half of an 8-byte piece");
  check(!spuTorn, "the SPU never sees half of an 8-byte piece");
}

int main(int argc, char** argv) {
  const int rounds = argc > 1 ? std::max(300, std::atoi(argv[1])) : 2000;
  g_machine = std::make_unique<Machine>();
  testList();
  testByHand();
  testPlain(rounds);
  testSingle(rounds);
  testEstimates(rounds);
  testDouble(rounds);
  testStatusAndOpen();
  testMemory(rounds * 8);
  testBranches();
  testStopd();
  testTranslated(rounds);
  testChannels();
  testPrograms();
  testHostSettings();
  testThreads();
  std::size_t covered = 0;
  for (const Instruction& i : kInstructions) covered += check(g_runs[i.name] > 0, std::string("never run: ") + i.name) ? 1 : 0;
  std::printf("end of the random numbers: %016llx (the same everywhere means the same inputs everywhere)\n", static_cast<unsigned long long>(g_endOfInputs));
  std::printf("%zu of %zu instructions run\n", covered, sizeof kInstructions / sizeof kInstructions[0]);
  std::printf("%llu checks, %llu failed\n", static_cast<unsigned long long>(g_checks), static_cast<unsigned long long>(g_failed));
  return g_failed == 0 ? 0 : 1;
}
