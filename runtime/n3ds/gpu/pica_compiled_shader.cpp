// SPDX-License-Identifier: GPL-3.0-or-later
// See pica_compiled_shader.h.
#include "n3ds/gpu/pica_compiled_shader.h"

#include <algorithm>
#include <cstdio>

namespace RecompArch::N3ds {

CompiledShaderEngine::CompiledShaderEngine(std::span<const CompiledPicaShader> table_,
                                           std::unique_ptr<Pica::ShaderEngine> fallback_)
    : table(table_), fallback(std::move(fallback_)) {}

bool CompiledShaderEngine::Matches(const CompiledPicaShader& c, const Pica::ShaderSetup& setup, u32 entry_point) {
    if (!c.run || std::find(c.entries, c.entries + c.num_entries, entry_point) == c.entries + c.num_entries) {
        return false;
    }
    // only the words the function was compiled from count: other addresses may hold anything
    const auto& code = setup.GetProgramCode();
    for (u32 i = 0; i < c.num_pcs; i++) {
        if (code[c.pcs[i]] != c.code[c.pcs[i]]) {
            return false;
        }
    }
    const auto& desc = setup.GetSwizzleData();
    for (u32 i = 0; i < c.num_used_desc; i++) {
        if (desc[c.used_desc[i]] != c.desc[c.used_desc[i]]) {
            return false;
        }
    }
    return true;
}

const CompiledPicaShader* CompiledShaderEngine::Find(const Pica::ShaderSetup& setup, u32 entry_point) const {
    for (const auto& c : table) {
        if (Matches(c, setup, entry_point)) {
            return &c;
        }
    }
    return nullptr;
}

const CompiledShaderEngine::Slot* CompiledShaderEngine::SlotFor(const Pica::ShaderSetup& setup) const {
    for (const auto& s : slots) {
        if (s.setup == &setup) {
            return &s;
        }
    }
    return nullptr;
}

void CompiledShaderEngine::SetupBatch(Pica::ShaderSetup& setup, u32 entry_point) {
    // the slot of this setup. Azahar has two setups (vertex, geometry); a third one would take the second slot
    Slot* slot = const_cast<Slot*>(SlotFor(setup));
    if (!slot) {
        slot = slots[0].setup ? &slots[1] : &slots[0];
        slot->setup = &setup;
    }
    // the same program as last time is the usual case: check it first
    if (slot->compiled && Matches(*slot->compiled, setup, entry_point)) {
        setup.entry_point = entry_point;
        return;
    }
    slot->compiled = Find(setup, entry_point);
    if (slot->compiled) {
        setup.entry_point = entry_point;
        return;
    }
    fallback->SetupBatch(setup, entry_point);
    const u64 hash = setup.GetProgramCodeHash() ^ (setup.GetSwizzleDataHash() * 31);
    if (std::find(missed.begin(), missed.end(), hash) == missed.end() && missed.size() < 4096) {
        missed.push_back(hash);
    }
}

void CompiledShaderEngine::Run(const Pica::ShaderSetup& setup, Pica::ShaderUnit& state) const {
    const Slot* slot = SlotFor(setup);
    if (slot && slot->compiled && slot->compiled->run(setup, state, setup.entry_point)) {
        compiled_runs.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    // run() says false only for an entry it doesn't have, before it changes anything (a program that has begun
    // ends or stops the program, PicaRt::NotReachable), so the fallback starts from an untouched state
    other_runs.fetch_add(1, std::memory_order_relaxed);
    fallback->Run(setup, state);
}

std::string CompiledShaderEngine::Report() const {
    std::string out;
    char line[96];
    std::snprintf(line, sizeof(line), "shaders: %llu runs compiled, %llu by the interpreter, %zu programs not compiled\n",
                  static_cast<unsigned long long>(CompiledRuns()), static_cast<unsigned long long>(OtherRuns()),
                  missed.size());
    out += line;
    for (u64 h : missed) {
        std::snprintf(line, sizeof(line), "  not compiled: shader program %016llx\n", static_cast<unsigned long long>(h));
        out += line;
    }
    return out;
}

}  // namespace RecompArch::N3ds
