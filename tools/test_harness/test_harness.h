// SPDX-License-Identifier: GPL-3.0-or-later
// A tiny test harness for console test programs that link runtime files.
// Include it from exactly one .cpp: it defines Log_Write (the runtime's logging hook) and keeps
// its state in plain inline variables.
//
//   CHECK(cond);                       count a check; on failure print the line and the condition
//   LogContains("text") / LogClear()   search / forget what the runtime logged
//   WriteHostFile(path, bytes)         make a file (and its folders) holding exactly `bytes`
//   ReadHostFile(path)                 a file's bytes, "" when unreadable
//   FreshTestRoot("name")              an emptied folder under the temp folder
//   CheckGoldenLines("what", want, got)  compare recorded text with produced text, line by line
//   return TestSummary();              print totals; 0 when nothing failed, else 1
#pragma once
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace test_harness_detail
{
inline std::vector<std::string> g_logLines;   // every line the runtime logged since the last clear
inline std::mutex g_logLock;                  // (a test may run the runtime on more than one thread)
inline int g_checks = 0;                      // CHECKs run
inline int g_failures = 0;                    // CHECKs that were false

// Counts one check; prints where and what when it failed
inline void Check(bool ok, int line, const char* text)
{
    g_checks++;
    if (ok) return;
    g_failures++;
    std::printf("FAILED (line %d): %s\n", line, text);
}
} // namespace test_harness_detail

// The runtime's log hook: keep the line, and echo it indented with its level in words
void Log_Write(int level, const std::string& line)
{
    static const char* const names[] = {"debug", "info", "warning"};
    const char* word = (level >= 0 && level <= 2) ? names[level] : "error";
    std::lock_guard<std::mutex> lock(test_harness_detail::g_logLock);
    test_harness_detail::g_logLines.push_back(line);
    std::printf("    [%s] %s\n", word, line.c_str());
}

// Whether any kept log line contains `text`
inline bool LogContains(std::string_view text)
{
    std::lock_guard<std::mutex> lock(test_harness_detail::g_logLock);
    for (const std::string& l : test_harness_detail::g_logLines)
        if (l.find(text) != std::string::npos) return true;
    return false;
}

// Forget the kept log lines
inline void LogClear()
{
    std::lock_guard<std::mutex> lock(test_harness_detail::g_logLock);
    test_harness_detail::g_logLines.clear();
}

// A statement: counts one check, reports a false condition with its line and text
#define CHECK(cond) test_harness_detail::Check(static_cast<bool>(cond), __LINE__, #cond)

// Compares recorded text with what a test produced, line by line, ignoring CR (a checkout may have
// turned the recorded text's line ends into CR LF). Counts one check per line pair, and for each pair
// that differs prints the line number with both lines, so a failure names the case that changed.
// `what` names the recording in those messages. A missing line on either side counts as a difference.
inline void CheckGoldenLines(const char* what, std::string_view want, std::string_view got)
{
    auto nextLine = [](std::string_view& rest, std::string& line) {
        if (rest.empty()) return false;
        const size_t end = rest.find('\n');
        line.assign(rest.substr(0, end));
        rest = end == std::string_view::npos ? std::string_view() : rest.substr(end + 1);
        line.erase(std::remove(line.begin(), line.end(), '\r'), line.end());
        return true;
    };
    std::string w, g;
    for (int number = 1;; number++)
    {
        const bool haveW = nextLine(want, w), haveG = nextLine(got, g);
        if (!haveW && !haveG) break;
        if (!haveW) w = "(no more lines)";
        if (!haveG) g = "(no more lines)";
        const bool same = w == g;
        if (!same) std::printf("%s, line %d differs:\n  want: %s\n  got:  %s\n", what, number, w.c_str(), g.c_str());
        test_harness_detail::Check(same, __LINE__, "recorded line equals the produced line");
    }
}

// Prints the totals; the result is the process exit code
inline int TestSummary()
{
    std::printf("%d checks, %d failed\n", test_harness_detail::g_checks, test_harness_detail::g_failures);
    return test_harness_detail::g_failures == 0 ? 0 : 1;
}

// Makes the missing parent folders, then writes exactly `bytes` (binary, replacing the file)
inline void WriteHostFile(const std::filesystem::path& where, std::string_view bytes)
{
    std::error_code ec;
    if (where.has_parent_path()) std::filesystem::create_directories(where.parent_path(), ec);
    std::ofstream f(where, std::ios::binary | std::ios::trunc);
    f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

// The file's bytes, or "" when it can't be read
inline std::string ReadHostFile(const std::filesystem::path& where)
{
    std::ifstream f(where, std::ios::binary);
    if (!f) return {};
    std::string bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return f.bad() ? std::string() : bytes;
}

// A folder `name` under the system temp folder, emptied and (re)created
inline std::filesystem::path FreshTestRoot(std::string_view name)
{
    std::error_code ec;
    const std::filesystem::path root = std::filesystem::temp_directory_path(ec) / std::filesystem::path(name);
    std::filesystem::remove_all(root, ec);   // (whatever an earlier run left there)
    std::filesystem::create_directories(root, ec);
    return root;
}
