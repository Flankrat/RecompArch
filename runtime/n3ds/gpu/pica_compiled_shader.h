// SPDX-License-Identifier: GPL-3.0-or-later
// A shader engine for Azahar's graphics chip (Pica::ShaderEngine) that runs the game's shader programs compiled
// ahead of time by tools/n3ds/pica_shader.py, and hands every other program to another engine (the interpreter).
// A program counts as compiled only when every word the compiled function depends on (its reachable
// instructions and their operand descriptors) is the same in what the game uploaded, and the entry point is one
// that was compiled. Like the processor (compiled_cpu.h), it counts what ran compiled and lists what didn't.
#pragma once

#include <atomic>
#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "n3ds/gpu/pica_shader_rt.h"
#include "video_core/shader/shader.h"

namespace RecompArch::N3ds {

class CompiledShaderEngine final : public Pica::ShaderEngine {
public:
    // table: the generated programs (usually PicaGen::kShaders); fallback: the engine for everything else
    CompiledShaderEngine(std::span<const CompiledPicaShader> table, std::unique_ptr<Pica::ShaderEngine> fallback);

    void SetupBatch(Pica::ShaderSetup& setup, u32 entry_point) override;
    void Run(const Pica::ShaderSetup& setup, Pica::ShaderUnit& state) const override;

    // which compiled program matches this setup and entry point (nullptr: none); exposed for tests
    const CompiledPicaShader* Find(const Pica::ShaderSetup& setup, u32 entry_point) const;

    u64 CompiledRuns() const { return compiled_runs.load(std::memory_order_relaxed); }
    u64 OtherRuns() const { return other_runs.load(std::memory_order_relaxed); }
    // one line per program the game ran that wasn't compiled (by its words' hash), for the run's report
    std::string Report() const;

private:
    static bool Matches(const CompiledPicaShader& c, const Pica::ShaderSetup& setup, u32 entry_point);

    // the vertex and the geometry shader have a setup each: what SetupBatch chose for it
    struct Slot {
        const Pica::ShaderSetup* setup = nullptr;
        const CompiledPicaShader* compiled = nullptr;
    };
    const Slot* SlotFor(const Pica::ShaderSetup& setup) const;

    std::span<const CompiledPicaShader> table;
    std::unique_ptr<Pica::ShaderEngine> fallback;
    Slot slots[2];
    std::vector<u64> missed;                     // program hashes reported once each
    mutable std::atomic<u64> compiled_runs{0};
    mutable std::atomic<u64> other_runs{0};
};

}  // namespace RecompArch::N3ds
