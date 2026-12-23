// SPDX-License-Identifier: GPL-3.0-or-later
#include "credits.h"

#include <utility>

namespace
{
// Markdown to plain text: links become their text (the first one's address goes to url), ** and ` go
std::string Plain(const std::string& s, std::string* url, std::vector<std::pair<std::string, std::string>>* links = nullptr)
{
    std::string out;
    for (size_t i = 0; i < s.size(); i++)
    {
        if (s[i] == '`' || (s[i] == '*' && i + 1 < s.size() && s[i + 1] == '*'))
        {
            if (s[i] == '*') i++;
            continue;
        }
        size_t mid, end;
        if (s[i] == '[' && (mid = s.find("](", i)) != std::string::npos && (end = s.find(')', mid)) != std::string::npos)
        {
            out += Plain(s.substr(i + 1, mid - i - 1), nullptr);
            const std::string link = s.substr(mid + 2, end - mid - 2);
            if (links && link.compare(0, 4, "http") == 0) links->emplace_back(Plain(s.substr(i + 1, mid - i - 1), nullptr), link);
            if (url && url->empty() && link.compare(0, 4, "http") == 0) *url = link;
            i = end;
            continue;
        }
        out += s[i];
    }
    const size_t a = out.find_first_not_of(' ');
    return a == std::string::npos ? "" : out.substr(a, out.find_last_not_of(' ') - a + 1);
}

std::vector<std::string> Cells(const std::string& row)
{
    std::vector<std::string> cells;
    for (size_t at = 1; at < row.size();)
    {
        size_t end = row.find('|', at);
        if (end == std::string::npos) end = row.size();
        cells.push_back(row.substr(at, end - at));
        at = end + 1;
    }
    return cells;
}
}   // namespace

std::vector<CreditEntry> Credits_Parse(const std::string& markdown)
{
    std::vector<CreditEntry> out;
    std::string section, item;   // item: a list item's text so far
    bool licenceColumn = false;
    std::vector<std::pair<std::string, std::string>> links;   // every project the section links
    std::string paragraph;                                    // a link can go over two lines
    // the section's end: the linked projects without an entry of their own, by name
    auto endSection = [&] {
        Plain(paragraph, nullptr, &links);
        paragraph.clear();
        for (const auto& [name, url] : links)
        {
            bool have = false;
            for (const CreditEntry& e : out) have |= e.url == url;
            if (!have) out.push_back({ section, name, url, "Named in this section of CREDITS.md.", "" });
        }
        links.clear();
    };
    auto finish = [&] {
        if (item.empty()) return;
        CreditEntry e;
        e.section = section;
        // its name: the bold part or the first link, else what stands before the first ":"
        size_t end = std::string::npos;
        if (item.compare(0, 2, "**") == 0) end = item.find("**", 2);
        if (end != std::string::npos) end += 2;
        else if (item[0] == '[' && (end = item.find(')')) != std::string::npos) end++;
        else end = item.find(':');
        if (end == std::string::npos) end = item.size();
        e.name = Plain(item.substr(0, end), &e.url);
        std::string rest = Plain(item.substr(end), e.url.empty() ? &e.url : nullptr);
        if (!rest.empty() && rest[0] == ':') rest = Plain(rest.substr(1), nullptr);
        e.text = rest;
        out.push_back(e);
        Plain(item, nullptr, &links);
        item.clear();
    };
    for (size_t pos = 0; pos < markdown.size();)
    {
        size_t end = markdown.find('\n', pos);
        if (end == std::string::npos) end = markdown.size();
        std::string line = markdown.substr(pos, end - pos);
        pos = end + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t indent = line.find_first_not_of(' ');
        if (indent == std::string::npos) continue;   // (an item may go on after an empty line; its table doesn't count)
        if (line.compare(0, 3, "## ") == 0)
        {
            finish();
            endSection();
            section = line.substr(3);
        }
        else if (section.empty()) continue;
        else if (line[indent] == '|')
        {
            finish();
            const std::vector<std::string> cells = Cells(line.substr(indent));
            if (cells.size() < 2) continue;
            const std::string first = Plain(cells[0], nullptr);
            if (first.find_first_not_of("-: ") == std::string::npos) continue;   // (the line under the heading)
            const std::string last = Plain(cells.back(), nullptr);
            // a table's heading says whether it is one of projects ("... | Licence |")
            if (last == "Licence") { licenceColumn = true; continue; }
            if (last == "How" || cells[0].find('`') == 1) { licenceColumn = false; continue; }
            if (!licenceColumn || cells.size() < 3) continue;
            CreditEntry e;
            e.section = section;
            e.name = Plain(cells[0], &e.url);
            e.text = Plain(cells[1], nullptr);
            e.licence = last;
            out.push_back(e);
        }
        else if (indent == 0 && line.compare(0, 2, "- ") == 0)
        {
            finish();
            item = line.substr(2);
        }
        else if (indent >= 2 && !item.empty()) item += " " + line.substr(indent);
        else
        {
            finish();   // (a paragraph of its own)
            paragraph += " " + line;
        }
    }
    finish();
    endSection();
    return out;
}
