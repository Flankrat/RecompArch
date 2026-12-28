// SPDX-License-Identifier: GPL-3.0-or-later
// pica_shader_check: every program in the table tools/n3ds/pica_shader.py compiled, run by Azahar's shader
// interpreter and by the compiled function from the same random state (inputs, temporaries, both output banks,
// address registers, flags, uniforms), compared bit for bit. All instruction and descriptor memory the function
// doesn't list as needed holds random words, inside the program too. Then the match itself: one bit changed in
// any reachable word or used descriptor must lose it (and such a program must run in the interpreter, with the
// interpreter's result); a changed word that can't be reached must not.
//   pica_shader_check [ROUNDS [SEED]]     prints one line per program and entry, then "ALL SAME" or "DIFFERENT"
//   pica_shader_check --speed [RUNS]      also times both on the same state
// Exit code: 0 all same, 1 a difference or a program that didn't match, 2 bad arguments.
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "n3ds/gpu/pica_compiled_shader.h"
#include "video_core/shader/shader_interpreter.h"

using namespace RecompArch::N3ds;
using Pica::f24;

namespace {

struct Rng {
    u64 s;
    u64 next() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; }
    u32 below(u32 n) { return static_cast<u32>(next() % n); }
    bool chance(u32 percent) { return below(100) < percent; }
};

// numbers that find differences: zeros of both signs, infinities, NaN, whole numbers, tiny and huge ones
f24 RandomF24(Rng& r) {
    switch (r.below(8)) {
    case 0: {
        static const float special[] = {0.0f, -0.0f, 1.0f, -1.0f, 0.5f, 2.0f, INFINITY, -INFINITY, NAN, 1e-30f, -1e30f, 3.0f};
        return f24::FromFloat32(special[r.below(12)]);
    }
    case 1: case 2: return f24::FromFloat32(static_cast<float>(static_cast<int>(r.below(17)) - 8));
    case 3: return f24::FromRaw(static_cast<u32>(r.next() & 0xFFFFFF));
    default: return f24::FromFloat32((static_cast<float>(r.below(2000001)) - 1000000.0f) / 7919.0f);
    }
}

void RandomVec(Rng& r, Common::Vec4<f24>& v) {
    v.x = RandomF24(r); v.y = RandomF24(r); v.z = RandomF24(r); v.w = RandomF24(r);
}

void RandomUniforms(Rng& r, Pica::Uniforms& u) {
    for (auto& f : u.f) RandomVec(r, f);
    for (auto& b : u.b) b = r.chance(50);
    for (auto& i : u.i) {
        // loop count (x + 1 rounds), start of aL, step: mostly small so nested loops end soon
        i.x = static_cast<u8>(r.chance(90) ? r.below(4) : r.below(12));
        i.y = static_cast<u8>(r.below(256));
        i.z = static_cast<u8>(r.chance(80) ? r.below(4) : r.below(256));
        i.w = static_cast<u8>(r.below(256));
    }
}

void RandomUnit(Rng& r, Pica::ShaderUnit& s) {
    for (auto& v : s.input) RandomVec(r, v);
    for (int i = 0; i < 4; i++) {           // some inputs hold small whole numbers: MOVA from them gives real offsets
        if (r.chance(60)) {
            s.input[i] = Common::Vec4<f24>::AssignToAll(f24::FromFloat32(static_cast<float>(static_cast<int>(r.below(200)) - 100)));
        }
    }
    for (auto& v : s.temporary) RandomVec(r, v);
    for (auto& bank : s.output) for (auto& v : bank) RandomVec(r, v);
    for (auto& a : s.address_registers) a = r.chance(70) ? static_cast<s32>(r.below(300)) - 150 : static_cast<s32>(r.next());
    s.conditional_code[0] = r.chance(50);
    s.conditional_code[1] = r.chance(50);
    s.output_bank = r.chance(20);
}

// one register's 4 components: "" when the same. Bit for bit, except that two NaNs count as the same: which
// NaN comes out of an operation on two different NaNs depends on the order the C++ compiler put the operands in
// (x86 keeps the first one's bits), and Azahar's own builds don't agree on it either.
long nan_pairs = 0;     // how often that rule hid a difference (printed at the end)
std::string VecDiffers(const Common::Vec4<f24>& a, const Common::Vec4<f24>& b) {
    for (int c = 0; c < 4; c++) {
        const float x = a[c].ToFloat32(), y = b[c].ToFloat32();
        if (std::isnan(x) && std::isnan(y)) {
            nan_pairs += std::memcmp(&x, &y, sizeof(float)) != 0;
            continue;
        }
        if (std::memcmp(&x, &y, sizeof(float))) {
            u32 bx, by;
            std::memcpy(&bx, &x, 4);
            std::memcpy(&by, &y, 4);
            char t[64];
            std::snprintf(t, sizeof(t), ".%c %08x vs %08x", "xyzw"[c], bx, by);
            return t;
        }
    }
    return "";
}

// the registers a shader can change
std::string Differs(const Pica::ShaderUnit& a, const Pica::ShaderUnit& b) {
    if (std::memcmp(a.address_registers, b.address_registers, sizeof(a.address_registers))) return "address registers";
    if (a.conditional_code[0] != b.conditional_code[0] || a.conditional_code[1] != b.conditional_code[1]) return "flags";
    if (a.output_bank != b.output_bank) return "output bank";
    for (int i = 0; i < 16; i++) {
        std::string d;
        if (!(d = VecDiffers(a.temporary[i], b.temporary[i])).empty()) return "r" + std::to_string(i) + d;
        if (!(d = VecDiffers(a.input[i], b.input[i])).empty()) return "v" + std::to_string(i) + d;
        for (int k = 0; k < 2; k++)
            if (!(d = VecDiffers(a.output[k][i], b.output[k][i])).empty())
                return "o" + std::to_string(i) + " bank " + std::to_string(k) + d;
    }
    return "";
}

// which words of the program the function says it depends on
std::vector<bool> Needed(const u16* list, u32 count, std::size_t size) {
    std::vector<bool> out(size);
    for (u32 i = 0; i < count; i++) out[list[i]] = true;
    return out;
}

void Load(Rng& r, const CompiledPicaShader& c, Pica::ShaderSetup& setup) {
    auto code = std::make_unique<Pica::ProgramCode>();
    auto desc = std::make_unique<Pica::SwizzleData>();
    const auto pcs = Needed(c.pcs, c.num_pcs, code->size());
    const auto used = Needed(c.used_desc, c.num_used_desc, desc->size());
    for (u32 i = 0; i < code->size(); i++) (*code)[i] = pcs[i] ? c.code[i] : static_cast<u32>(r.next());
    for (u32 i = 0; i < desc->size(); i++) (*desc)[i] = used[i] ? c.desc[i] : static_cast<u32>(r.next());
    setup.UpdateProgramCode(*code);
    setup.UpdateSwizzleData(*desc);
}

struct MatchCounts {
    long needed = 0, unreachable = 0, fallback_runs = 0;
};

// Runs a changed program both ways: the engine must give it to the interpreter and come to the same end.
std::string FallsBack(Rng& r, CompiledShaderEngine& engine, Pica::ShaderSetup& setup, u32 entry, MatchCounts& n) {
    if (engine.Find(setup, entry)) return "";       // by chance another program of the table: nothing to show
    Pica::Shader::InterpreterEngine interp;
    auto a = std::make_unique<Pica::ShaderUnit>();
    RandomUnit(r, *a);
    auto b = std::make_unique<Pica::ShaderUnit>(*a);
    interp.SetupBatch(setup, entry);
    interp.Run(setup, *a);
    const u64 other = engine.OtherRuns(), compiled = engine.CompiledRuns();
    engine.SetupBatch(setup, entry);
    engine.Run(setup, *b);
    if (engine.OtherRuns() != other + 1 || engine.CompiledRuns() != compiled) return "a changed program ran compiled";
    n.fallback_runs++;
    const std::string d = Differs(*a, *b);
    return d.empty() ? "" : "a changed program in the fallback: " + d;
}

// The match of one program, loaded in `setup`: "" when every needed word counts and no other does.
std::string MatchTest(Rng& r, CompiledShaderEngine& engine, const CompiledPicaShader& c, Pica::ShaderSetup& setup, u32 entry,
                      MatchCounts& n) {
    const auto pcs = Needed(c.pcs, c.num_pcs, c.code_words);
    bool ran = false;
    for (u32 pc = 0; pc < c.code_words; pc++) {
        const u32 word = setup.GetProgramCode()[pc];
        setup.UpdateProgramCode(pc, word ^ (1u << r.below(32)));
        const bool match = engine.Find(setup, entry) == &c;
        if (match == pcs[pc]) {
            return (pcs[pc] ? "still matched with word " : "no longer matched with unreachable word ") + std::to_string(pc) + " changed";
        }
        (pcs[pc] ? n.needed : n.unreachable)++;
        // one arithmetic instruction with another destination: the same paths, so it surely ends
        const u32 op = word >> 26;
        if (pcs[pc] && !ran && (op < 0x20 || op >= 0x30)) {
            setup.UpdateProgramCode(pc, word ^ (1u << (op < 0x20 ? 21 : 24)));
            const std::string d = FallsBack(r, engine, setup, entry, n);
            if (!d.empty()) return d;
            ran = true;
        }
        setup.UpdateProgramCode(pc, word);
    }
    for (u32 i = 0; i < c.num_used_desc; i++) {
        const u32 id = c.used_desc[i], word = setup.GetSwizzleData()[id];
        setup.UpdateSwizzleData(id, word ^ (1u << r.below(32)));
        if (engine.Find(setup, entry) == &c) return "still matched with descriptor " + std::to_string(id) + " changed";
        n.needed++;
        if (i == 0) {       // a component more or less written: the same paths again
            setup.UpdateSwizzleData(id, word ^ 1u);
            const std::string d = FallsBack(r, engine, setup, entry, n);
            if (!d.empty()) return d;
        }
        setup.UpdateSwizzleData(id, word);
    }
    return engine.Find(setup, entry) == &c ? "" : "didn't match again with its own words back";
}

}  // namespace

int main(int argc, char** argv) {
    bool speed = false;
    int arg = 1;
    if (arg < argc && !std::strcmp(argv[arg], "--speed")) { speed = true; arg++; }
    if (arg < argc && (!std::strcmp(argv[arg], "-h") || !std::strcmp(argv[arg], "--help"))) {
        std::printf("pica_shader_check [--speed] [ROUNDS [SEED]]\n");
        return 0;
    }
    const long rounds = arg < argc ? std::atol(argv[arg++]) : 200;
    const u64 seed = arg < argc ? std::strtoull(argv[arg++], nullptr, 0) : 1;
    if (rounds <= 0) return 2;

    Pica::Shader::InterpreterEngine interp;
    CompiledShaderEngine engine({PicaGen::kShaders, PicaGen::kShaderCount}, std::make_unique<Pica::Shader::InterpreterEngine>());
    long bad = 0, same = 0;
    MatchCounts counts;
    double t_interp = 0, t_comp = 0;
    for (std::size_t p = 0; p < PicaGen::kShaderCount; p++) {
        const CompiledPicaShader& c = PicaGen::kShaders[p];
        for (u32 e = 0; e < c.num_entries; e++) {
            const u32 entry = c.entries[e];
            Rng r{seed * 0x9E3779B97F4A7C15ull + p * 1315423911ull + entry + 1};
            auto setup = std::make_unique<Pica::ShaderSetup>();
            Load(r, c, *setup);
            long ok = 0;
            std::string first;
            for (long k = 0; k < rounds; k++) {
                RandomUniforms(r, setup->uniforms);
                auto a = std::make_unique<Pica::ShaderUnit>();
                RandomUnit(r, *a);
                auto b = std::make_unique<Pica::ShaderUnit>(*a);
                interp.SetupBatch(*setup, entry);
                interp.Run(*setup, *a);
                engine.SetupBatch(*setup, entry);
                if (engine.Find(*setup, entry) != &c) { first = "the compiled program didn't match its own words"; break; }
                const u64 before = engine.CompiledRuns();
                engine.Run(*setup, *b);
                if (engine.CompiledRuns() != before + 1) { first = "ran by the interpreter"; break; }
                const std::string d = Differs(*a, *b);
                if (!d.empty()) { if (first.empty()) first = "round " + std::to_string(k) + ": " + d; continue; }
                ok++;
            }
            if (first.empty()) first = MatchTest(r, engine, c, *setup, entry, counts);
            const bool good = ok == rounds && first.empty();
            std::printf("%s entry %u: %ld of %ld rounds same%s%s\n", c.where, entry, ok, rounds,
                        first.empty() ? "" : ", first difference: ", first.c_str());
            if (good) same++; else bad++;
            if (speed && good) {      // the same state many times, both ways
                RandomUniforms(r, setup->uniforms);
                Pica::ShaderUnit base;
                RandomUnit(r, base);
                const int runs = 20000;
                auto t0 = std::chrono::steady_clock::now();
                for (int k = 0; k < runs; k++) { Pica::ShaderUnit s = base; interp.Run(*setup, s); }
                auto t1 = std::chrono::steady_clock::now();
                engine.SetupBatch(*setup, entry);
                for (int k = 0; k < runs; k++) { Pica::ShaderUnit s = base; engine.Run(*setup, s); }
                auto t2 = std::chrono::steady_clock::now();
                t_interp += std::chrono::duration<double>(t1 - t0).count();
                t_comp += std::chrono::duration<double>(t2 - t1).count();
            }
        }
    }
    // a program the table doesn't have goes to the interpreter (and is listed)
    {
        Rng r{seed + 77};
        auto setup = std::make_unique<Pica::ShaderSetup>();
        auto code = std::make_unique<Pica::ProgramCode>();
        for (auto& w : *code) w = 0x21u << 26;   // NOP everywhere: no program in the table is all NOPs
        (*code)[3] = 0x22u << 26;                // END
        setup->UpdateProgramCode(*code);
        auto s = std::make_unique<Pica::ShaderUnit>();
        RandomUnit(r, *s);
        const u64 before = engine.OtherRuns();
        engine.SetupBatch(*setup, 0);
        engine.Run(*setup, *s);
        if (engine.OtherRuns() != before + 1) { std::printf("an unknown program wasn't given to the interpreter\n"); bad++; }
    }
    std::printf("match: %ld changed words and descriptors noticed, %ld unreachable ones ignored, %ld changed programs run by the interpreter\n",
                counts.needed, counts.unreachable, counts.fallback_runs);
    if (!counts.needed || !counts.unreachable || !counts.fallback_runs) {
        std::printf("these programs don't test the match (pica_random.py's hand-made ones do)\n");
        bad++;
    }
    std::printf("NaN pairs with different bits taken as the same: %ld\n", nan_pairs);
    std::printf("%llu runs compiled, %llu by the interpreter\n", static_cast<unsigned long long>(engine.CompiledRuns()),
                static_cast<unsigned long long>(engine.OtherRuns()));
    if (speed && t_comp > 0) std::printf("speed: interpreter %.3f s, compiled %.3f s, %.1fx\n", t_interp, t_comp, t_interp / t_comp);
    std::printf("%s: %ld program entries same, %ld not\n", bad ? "DIFFERENT" : "ALL SAME", same, bad);
    return bad ? 1 : 0;
}
