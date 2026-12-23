// SPDX-License-Identifier: GPL-3.0-or-later
// Just enough JSON to read the published one-instruction tests (github.com/SingleStepTests):
// numbers, strings, null, lists, objects. The same reader as in tools/z80_test/main.cpp, for the
// test programs of the 6502 and what follows it.
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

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
        for (size_t i = 0; i < keys.size(); i++)
            if (keys[i] == key)
                return items[i];
        return none;
    }
    uint32_t N(const char* key) const { return (uint32_t)(*this)[key].number; }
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
        if (p < end)
            p++;
        else
            ok = false;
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
            if (p >= end)
                ok = false;
            else
                p++;
        }
        else if (*p == 'n')
            j.null = true, p += 4;
        else if (*p == '-' || (*p >= '0' && *p <= '9'))
        {
            char* q;
            j.number = strtod(p, &q);
            p = q;
        }
        else
            ok = false;
        return j;
    }
};

// The file's list of tests; false if it can't be read, isn't JSON or is cut off.
inline bool ReadTestFile(const char* path, Json& all)
{
    FILE* f = fopen(path, "rb");
    if (!f)
        return false;
    std::string data;
    static char buf[65536];
    for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0;)
        data.append(buf, n);
    fclose(f);
    JsonReader in{data.data(), data.data() + data.size()};
    all = in.Read();
    return in.ok && !all.items.empty();
}
