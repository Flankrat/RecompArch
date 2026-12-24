// SPDX-License-Identifier: GPL-3.0-or-later
#include "player_key_named.h"
#include <cctype>
#include <string_view>

// (views: no copy of a digit is made that nobody overwrites)
static std::string_view Trim(std::string_view s)
{
    size_t a = 0, b = s.size();
    while (a < b && std::isspace((unsigned char)s[a])) a++;
    while (b > a && std::isspace((unsigned char)s[b - 1])) b--;
    return s.substr(a, b - a);
}

bool PlayerKey_ParseNamed(const std::string& text, NamedKeys& out, std::string& error)
{
    // the value being read: its room is made once, so growing leaves no copy behind, and what isn't moved into keys is overwritten
    struct Value
    {
        std::vector<uint8_t> bytes;
        ~Value()
        {
            volatile uint8_t* p = bytes.data();
            for (size_t i = 0; i < bytes.size(); i++) p[i] = 0;
        }
    };
    NamedKeys keys;
    size_t pos = 0;
    int line_no = 0;
    if (text.compare(0, 3, "\xEF\xBB\xBF") == 0) pos = 3;   // skip a UTF-8 byte-order mark (Notepad on older Windows writes one)
    while (pos <= text.size())
    {
        size_t end = text.find('\n', pos);
        if (end == std::string::npos) end = text.size();
        const std::string_view line = Trim(std::string_view(text).substr(pos, end - pos));
        pos = end + 1;
        line_no++;
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) { error = "Line " + std::to_string(line_no) + " of the key file isn't \"name = hex digits\"."; PlayerKey_WipeNamed(keys); return false; }
        const std::string name(Trim(line.substr(0, eq)));
        const std::string_view hex = Trim(line.substr(eq + 1));
        Value value;
        std::vector<uint8_t>& bytes = value.bytes;
        bytes.reserve(hex.size() / 2);
        int digits = 0, high = -1;
        bool ok = !name.empty();
        for (char c : hex)
        {
            if (c == ' ' || c == '-' || c == ':') continue;            // spaces and dashes between bytes are allowed
            int v = std::isdigit((unsigned char)c) ? c - '0' : (std::isxdigit((unsigned char)c) ? (std::tolower((unsigned char)c) - 'a' + 10) : -1);
            if (v < 0) { ok = false; break; }
            digits++;
            if (high < 0) high = v; else { bytes.push_back((uint8_t)(high * 16 + v)); high = -1; }
        }
        if (!ok || digits == 0) { error = "Line " + std::to_string(line_no) + " of the key file isn't \"name = hex digits\"."; PlayerKey_WipeNamed(keys); return false; }
        if (high >= 0) { error = "The value " + name + " has an odd number of hex digits (" + std::to_string(digits) + ")."; PlayerKey_WipeNamed(keys); return false; }
        auto it = keys.find(name);
        if (it != keys.end() && it->second != bytes) { error = "The value " + name + " is in the file twice, with different digits."; PlayerKey_WipeNamed(keys); return false; }
        if (it == keys.end()) keys[name] = std::move(bytes);
    }
    if (keys.empty()) { error = "That file doesn't hold keys. It needs a line for each: name = hex digits."; return false; }
    PlayerKey_WipeNamed(out);
    out = std::move(keys);
    return true;
}

bool PlayerKey_CheckNamedSize(const NamedKeys& keys, const std::string& name, size_t bytes, std::string& error)
{
    auto it = keys.find(name);
    if (it == keys.end() || it->second.size() == bytes) return true;
    error = "The value " + name + " has " + std::to_string(it->second.size() * 2) + " hex digits; it needs " + std::to_string(bytes * 2) + ".";
    return false;
}

void PlayerKey_WipeNamed(NamedKeys& keys)
{
    for (auto& kv : keys)
    {
        volatile uint8_t* p = kv.second.data();                   // volatile: the compiler may not drop the overwrite
        for (size_t i = 0; i < kv.second.size(); i++) p[i] = 0;
    }
    keys.clear();
}
