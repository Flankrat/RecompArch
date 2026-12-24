// SPDX-License-Identifier: GPL-3.0-or-later
// view_test.cpp: runtime/nds/library/nds_view_<target>.h, melonDS's objects as a game's library sees them
// (nds_code.h, NDS_VIEW_FIELDS), written from this program's own headers. A library is built on the player's
// PC without melonDS or any C++ library, so it can't take the places of the fields from melonDS's headers;
// the view holds them for one target. "recomparch_nds_test --write-view" writes it; the part "library view"
// fails while the one in the repository isn't the same.
#include "nds/nds_code.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <type_traits>
#include <vector>

namespace fs = std::filesystem;

namespace
{
using namespace melonDS;

struct Field { std::string cls, type, name, dims; size_t offset, size; };
struct Class { std::string name; size_t size; };

// (a reference is a pointer in the object)
template <class T> constexpr size_t SizeInObject() { return std::is_reference_v<T> ? sizeof(void*) : sizeof(T); }

std::vector<Field> Fields()
{
    std::vector<Field> out;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Winvalid-offsetof"
#define NDS_VIEW_FIELD(cls, real, view, name, dims)                                                          \
    static_assert(std::is_same_v<decltype(cls::name), real dims>, #cls "::" #name ": NDS_VIEW_FIELDS has another type"); \
    out.push_back({ #cls, #view, #name, #dims, offsetof(cls, name), SizeInObject<real dims>() });
    NDS_VIEW_FIELDS(NDS_VIEW_FIELD)
#undef NDS_VIEW_FIELD
#pragma clang diagnostic pop
    return out;
}

std::vector<Class> Classes()
{
    std::vector<Class> out;
#define NDS_VIEW_CLASS(cls) out.push_back({ #cls, sizeof(cls) });
    NDS_VIEW_CLASSES(NDS_VIEW_CLASS)
#undef NDS_VIEW_CLASS
    return out;
}

// One class: its fields at their places, the bytes between them unnamed, and checks that the compiler agrees
std::string Struct(const Class& c, std::vector<Field> fields)
{
    std::sort(fields.begin(), fields.end(), [](const Field& a, const Field& b) { return a.offset < b.offset; });
    std::string s = "struct " + c.name + "\n{\n", checks;
    size_t at = 0;
    int gap = 0;
    for (const Field& f : fields)
    {
        if (f.offset > at) s += "    unsigned char gap" + std::to_string(gap++) + "_[" + std::to_string(f.offset - at) + "];\n";
        s += "    " + f.type + " " + f.name + f.dims + ";\n";
        checks += "static_assert(offsetof(" + c.name + ", " + f.name + ") == " + std::to_string(f.offset) + ");\n";
        at = f.offset + f.size;
    }
    if (c.size > at) s += "    unsigned char gap" + std::to_string(gap) + "_[" + std::to_string(c.size - at) + "];\n";
    return s + "};\nstatic_assert(sizeof(" + c.name + ") == " + std::to_string(c.size) + ");\n" + checks;
}
}   // namespace

const char* NdsViewTarget()
{
#if defined(_WIN32)
    return "windows";
#elif defined(__ANDROID__)
    return "android";
#else
    return "linux";
#endif
}

std::string NdsViewText()
{
    char layout[32];
    std::snprintf(layout, sizeof(layout), "0x%016llxull", (unsigned long long)nds_code::Layout());
    std::string melon, code;
    const std::vector<Field> fields = Fields();
    for (const Class& c : Classes())
    {
        std::vector<Field> own;
        std::copy_if(fields.begin(), fields.end(), std::back_inserter(own), [&](const Field& f) { return f.cls == c.name; });
        (c.name == "NdsCode" ? code : melon) += "\n" + Struct(c, own);
    }
    return std::string("// SPDX-License-Identifier: GPL-3.0-or-later\n"
                       "// Written by recomparch_nds_test --write-view (tools/nds_test/view_test.cpp) on ") + NdsViewTarget() +
           ": melonDS's objects as a game's\n"
           "// library sees them (runtime/nds/nds_code.h, NDS_VIEW_FIELDS). Not to be changed by hand.\n"
           "#pragma once\n"
           "#pragma clang diagnostic push\n"
           "#pragma clang diagnostic ignored \"-Winvalid-offsetof\"\n"
           "#define NDS_VIEW_LAYOUT " + layout + "\n"
           "struct NdsCode;\n"
           "namespace melonDS\n{\n"
           "typedef uint8_t u8;\ntypedef uint16_t u16;\ntypedef uint32_t u32;\ntypedef uint64_t u64;\n"
           "typedef int8_t s8;\ntypedef int16_t s16;\ntypedef int32_t s32;\ntypedef int64_t s64;\n"
           "struct NDS;\n" + melon + "}   // namespace melonDS\n" + code +
           "#pragma clang diagnostic pop\n";
}

fs::path NdsViewFile()
{
    // (CMake says where the repository is, as an absolute path: the test may be started from any folder)
    return fs::path(RECOMPARCH_SOURCE_DIR) / "runtime" / "nds" / "library" / (std::string("nds_view_") + NdsViewTarget() + ".h");
}

// "" when the repository's view is this program's, else what is wrong
std::string NdsViewCheck()
{
    std::ifstream in(NdsViewFile(), std::ios::binary);
    if (!in) return "there is no " + NdsViewFile().string() + ": recomparch_nds_test --write-view";
    std::string have{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
    have.erase(std::remove(have.begin(), have.end(), '\r'), have.end());
    return have == NdsViewText() ? "" : NdsViewFile().string() + " isn't this program's: recomparch_nds_test --write-view";
}

bool NdsViewWrite(const fs::path& file)
{
    std::ofstream out(file, std::ios::binary);
    const std::string text = NdsViewText();
    out.write(text.data(), (std::streamsize)text.size());
    return (bool)out;
}
