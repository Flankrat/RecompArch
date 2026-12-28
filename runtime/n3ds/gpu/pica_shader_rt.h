// SPDX-License-Identifier: GPL-3.0-or-later
// What the C++ that tools/n3ds/pica_shader.py writes needs: the shader unit's three stacks, the uniform read
// through an address register and the checks after an instruction, each exactly as Azahar's shader interpreter
// (video_core/shader/shader_interpreter.cpp) does them, quirks included. Built against the clean Azahar copy.
#pragma once

#include <array>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <limits>

#include "common/common_types.h"
#include "video_core/pica/shader_setup.h"
#include "video_core/pica/shader_unit.h"
#include "video_core/pica_types.h"

namespace RecompArch::N3ds {

// One compiled program, as the generated file's table lists it (pica_compiled_shader.cpp matches it).
struct CompiledPicaShader {
    const char* where;              // file and offset it was found at
    const u32* code;                // its instruction words, from address 0
    u32 code_words;
    const u32* desc;                // its operand descriptors (zeros past the program's own table)
    u32 desc_words;
    const u16* pcs;                 // the addresses the function can run: the words that must match
    u32 num_pcs;
    const u16* used_desc;           // the descriptors those use: they must match too
    u32 num_used_desc;
    const u32* entries;             // the entry points compiled
    u32 num_entries;
    // false: that entry isn't compiled and nothing was changed. Once it has begun it always finishes.
    bool (*run)(const Pica::ShaderSetup& setup, Pica::ShaderUnit& state, u32 entry);
};

namespace PicaGen {
extern const CompiledPicaShader kShaders[];   // made by tools/n3ds/pica_shader.py compile
extern const std::size_t kShaderCount;
}  // namespace PicaGen

namespace PicaRt {

// boost::circular_buffer's push_back/back/pop_back as the interpreter uses them: a push onto a full stack
// drops the oldest entry, so a fifth nested CALL forgets the first one.
template <typename T, std::size_t N>
struct Ring {
    std::array<T, N> items{};
    std::size_t first = 0;
    std::size_t count = 0;

    bool empty() const { return count == 0; }
    std::size_t size() const { return count; }
    T& back() { return items[(first + count - 1) % N]; }
    void pop_back() { --count; }
    void push_back(const T& item) {
        if (count == N) {           // full: the oldest goes, the new one becomes the last
            items[first] = item;
            first = (first + 1) % N;
        } else {
            items[(first + count) % N] = item;
            ++count;
        }
    }
};

// An address explore() (pica_shader.py) didn't find, reached all the same: a fault of the tool. The registers have
// changed by then and vertices may be out, so running the program again elsewhere would give wrong pictures
// that nobody could explain: stop with the address instead.
[[noreturn]] inline void NotReachable(u32 pc) {
    std::fprintf(stderr, "compiled 3DS shader: reached address %u, which pica_shader.py did not follow\n", pc);
    std::fflush(stderr);
    std::abort();
}

// MOVA's float to whole number. In range as the interpreter's cast; NaN and what doesn't fit (undefined in C++)
// give what that cast gives on x86. UniformRel counts every such value as 0, so it reaches no other register.
inline s32 ToAddress(float value) {
    if (value >= -2147483648.0f && value < 2147483648.0f) {
        return static_cast<s32>(value);
    }
    return std::numeric_limits<s32>::min();
}

struct IfEntry { u32 else_address; u32 end_address; };
struct CallEntry { u32 end_address; u32 return_address; };
struct LoopEntry { u32 entry_address; u32 end_address; u8 downcounter; u8 increment; u8 previous_aL; };

struct Stacks {
    Ring<IfEntry, 8> ifs;
    Ring<CallEntry, 4> calls;
    Ring<LoopEntry, 4> loops;
};

// A float uniform read through a0.x, a0.y or aL (which = 0, 1, 2): offsets outside -128..127 count as 0,
// the index wraps at 128, and from 96 on all four components read 1.0.
inline const Pica::f24* UniformRel(const Pica::Uniforms& u, const Pica::ShaderUnit& state, int index, int which) {
    static const Pica::f24 ones[4] = {Pica::f24::One(), Pica::f24::One(), Pica::f24::One(), Pica::f24::One()};
    int offset = state.address_registers[which];
    if (offset < std::numeric_limits<s8>::min() || offset > std::numeric_limits<s8>::max()) {
        offset = 0;
    }
    index = (index + offset) & 0x7F;
    if (index >= 96) {
        return ones;
    }
    return u.f[index].AsArray();
}

// The checks after the instruction at `old` (pc: where it went). CALL scopes first, up to four at once (the
// fourth pop leaves the address alone), then one IF scope, then one LOOP scope, each against old + 1.
// Returns the next address.
inline u32 After(Stacks& st, Pica::ShaderUnit& state, u32 old, u32 pc, bool is_break) {
    u32 next = old + 1;
    for (u32 i = 0; i < 4; i++) {
        if (st.calls.empty() || st.calls.back().end_address != next) {
            break;
        }
        if (i < 3) {
            pc = st.calls.back().return_address;
            next = pc;
        }
        st.calls.pop_back();
    }
    if (!st.ifs.empty() && st.ifs.back().else_address == old + 1) {
        pc = st.ifs.back().end_address;
        st.ifs.pop_back();
    }
    if (!st.loops.empty() && (st.loops.back().end_address == old + 1 || is_break)) {
        LoopEntry& loop = st.loops.back();
        state.address_registers[2] += loop.increment;
        if (!is_break && loop.downcounter--) {
            pc = loop.entry_address;
        } else {
            pc = loop.end_address;
            if (st.loops.size() > 1) {      // aL comes back only inside another LOOP
                state.address_registers[2] = loop.previous_aL;
            }
            st.loops.pop_back();
        }
    }
    return pc;
}

}  // namespace PicaRt
}  // namespace RecompArch::N3ds
