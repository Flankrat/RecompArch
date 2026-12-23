// SPDX-License-Identifier: GPL-3.0-or-later
// The hub's game list: a sortable table or a grid of tiles (game_list.h).
#include "game_list.h"
#include "game.h"
#include "../consoles.h"
#include "../cpu/game_dll.h"
#include "../external.h"
#include "../install/releases.h"
#include "../install/install.h"
#include "../install/local_games.h"
#include "../install/rom_games.h"
#include "../install/title_db.h"
#include "ui_image.h"
#include "library.h"
#include "game_art.h"
#include "covers.h"
#include "../config.h"

#include <imgui.h>
#include <imgui_internal.h>   // (GetCurrentWindow, GetFocusID: where the keyboard's cursor is)

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>

// a file name as UTF-8 for the list (path::string() can throw on Windows for a name the
// system's code page can't hold)
static std::string Utf8Name(const std::filesystem::path& p)
{
    std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}


// The picture a game shows: its case cover (box art, covers.h) when that is on and here, else
// its banner / icon (game_art.h, or the one made next to its code)
static std::string PictureOf(const GameListEntry& e)
{
    const ConsoleInfo* console = Console_ByName(e.console);
    if (g_config.gameCovers && console && *console->covers)
    {
        // as Dolphin's game list: a custom cover first, then GameTDB's under the disc's own ID
        if (!e.customCover.empty()) return "file:" + Utf8Name(e.customCover);
        if (std::string c = Covers_Url(e.coverId); !c.empty()) return c;
    }
    return e.icon;
}

// The disc's own game ID (Dolphin's GetGameTDBID: the header's first six characters), from the
// header the installer keeps (install.cpp: disc/header.bin), else sys/boot.bin (the same
// header's start, in every GameCube and Wii install); "" if neither is there
static std::string DiscIdOf(const std::filesystem::path& install)
{
    for (const char* file : { "disc/header.bin", "sys/boot.bin" })
    {
        char id[6] = {};
        std::ifstream f(install / file, std::ios::binary);
        if (!f.read(id, 6)) continue;
        if (std::all_of(id, id + 6, [](char c) { return std::isalnum((unsigned char)c) != 0; })) return std::string(id, 6);
    }
    return {};
}

// A cover the player put next to the disc image, as Dolphin's GameFile::CustomCoverChanged:
// "<image name without its extension>.cover.png", else "cover.png" in the image's folder
static std::filesystem::path CustomCoverOf(const std::filesystem::path& image)
{
    if (image.empty()) return {};
    std::error_code ec;
    std::filesystem::path own = image.parent_path() / (image.stem().native() + std::filesystem::path(".cover.png").native());
    if (std::filesystem::is_regular_file(own, ec)) return own;
    std::filesystem::path folder = image.parent_path() / "cover.png";
    if (std::filesystem::is_regular_file(folder, ec)) return folder;
    return {};
}

namespace fs = std::filesystem;

namespace
{
// The name players know a game's console by (consoles.h)
std::string ConsoleName(const GameInfo* g)
{
    return g ? Console_Name(g->console) : std::string();
}

// Discs without a recipe (experimental games, local_games.h) that we have built and run in
// our test runs: the list calls them Functional rather than Experimental (README.md, Games)
bool TestedFunctional(const std::string& id)
{
    return GameList_TestedFunctional(id);
}
}   // namespace

bool GameList_TestedFunctional(const std::string& id)
{
    const TestedGame* t = TestedGames_Find(id);
    return t && t->status == TestedStatus::Plays;
}

namespace
{

// A colour per console for its badge, so a long list is easy to scan
ImVec4 ConsoleColor(const std::string& console)
{
    if (const ConsoleInfo* c = Console_ByName(console)) return ImVec4(c->color[0], c->color[1], c->color[2], 1);
    return ImVec4(0.7f, 0.7f, 0.7f, 1);
}

const ImVec4 kGreen(0.45f, 0.80f, 0.40f, 1), kAmber(0.95f, 0.75f, 0.30f, 1), kGrey(0.65f, 0.65f, 0.65f, 1);

// What can be done with the game now: plays (green), plays but should be built again (amber),
// anything else (grey)
ImVec4 StatusColor(const GameListEntry& e)
{
    if (!e.ready) return kGrey;
    return e.status == "Ready" ? kGreen : kAmber;
}
}   // namespace

// How well it runs
ImVec4 GameList_CompatColor(const std::string& compat)
{
    return compat == "Playable" || compat == "Functional" ? kGreen : kAmber;
}

namespace
{

bool ContainsNoCase(const std::string& text, const char* part)
{
    if (!part || !*part) return true;
    auto it = std::search(text.begin(), text.end(), part, part + strlen(part),
                          [](char a, char b) { return std::tolower((unsigned char)a) == std::tolower((unsigned char)b); });
    return it != text.end();
}

// A disc's region from its game ID's 4th character (for discs no recipe knows)
const char* RegionOf(const std::string& id)
{
    if (id.size() < 4) return "";
    switch (id[3])
    {
    case 'E': return "USA";
    case 'J': return "Japan";
    case 'K': return "Korea";
    case 'D': return "Germany";
    case 'F': return "France";
    case 'S': return "Spain";
    case 'I': return "Italy";
    case 'U': return "Australia";
    case 'P': case 'X': case 'Y': case 'Z': return "Europe";
    default: return "";
    }
}

// Text order ignoring case ("spyro06" among the S's, not after Z)
int CompareNoCase(const std::string& a, const std::string& b)
{
    for (size_t i = 0; i < a.size() && i < b.size(); i++)
    {
        int x = std::tolower((unsigned char)a[i]), y = std::tolower((unsigned char)b[i]);
        if (x != y) return x < y ? -1 : 1;
    }
    return a.size() == b.size() ? 0 : a.size() < b.size() ? -1 : 1;
}

// A game without a picture: a plain label with a stripe in a colour made from its title (always the
// same one), so tiles differ at a glance. The title itself stands under or beside it already.
void DrawLabel(ImDrawList* dl, const std::string& title, ImVec2 a, ImVec2 b, float stripe)
{
    static const ImU32 kInks[] = { IM_COL32(178, 58, 38, 255), IM_COL32(176, 122, 18, 255), IM_COL32(42, 117, 73, 255),
                                   IM_COL32(29, 106, 124, 255), IM_COL32(74, 78, 168, 255), IM_COL32(138, 45, 99, 255) };
    uint32_t h = 2166136261u;   // (FNV-1a)
    for (unsigned char c : title) h = (h ^ c) * 16777619u;
    dl->AddRectFilled(a, b, ImGui::GetColorU32(ImGuiCol_FrameBg), 4.0f);
    dl->AddRectFilled(a, ImVec2(a.x + stripe, b.y), kInks[h % IM_ARRAYSIZE(kInks)], 4.0f, ImDrawFlags_RoundCornersLeft);
}

// The right-click menu of a game (both views)
void ContextMenu(int index, GameListAction& act)
{
    if (!ImGui::BeginPopupContextItem()) return;
    act.selected = index;
    if (ImGui::MenuItem("Play")) act.activated = index;
    if (ImGui::MenuItem("Properties")) act.properties = index;
    ImGui::Separator();
    if (ImGui::MenuItem("Open game folder")) act.openFolder = index;
    ImGui::EndPopup();
}
}   // namespace

std::vector<GameListEntry> GameList_Build(const std::vector<fs::path>& installs, const std::vector<LibraryImage>& images)
{
    std::vector<GameListEntry> out;
    std::error_code ec;
    for (const fs::path& p : installs)
    {
        GameListEntry e;
        e.data = p;
        e.id = Release_InstalledId(p);
        e.release = Release_Find(e.id);
        const GameInfo* g = e.release ? e.release->gameInfo : nullptr;
        e.title = g ? g->title : Utf8Name(p.filename());
        e.region = e.release && (!g->experimental || RomConsole_Of(g)) ? e.release->name : RegionOf(e.id);
        e.console = ConsoleName(g);
        e.experimental = g && g->experimental;
        if (!g)
            e.status = "Unknown release";
        else if (Game_IsExternal(g))
        {
            // another core's game: plays once its game library is built (external.h)
            // (the Xbox and Xbox 360 games are still being brought up: README.md, Games)
            e.ready = External_Built(*g);
            e.status = !e.ready ? "Not built yet" : External_Outdated(*g) ? "Update available" : "Ready";
            e.compat = "In progress";
        }
        else
        {
            // a GameCube/Wii game: plays once its code is built for this program version
            // (whether it was built for this program version shows once it is chosen:
            // launcher.cpp Check loads it and updates the entry)
            e.ready = fs::exists(GameDll_Path(*g), ec);
            e.status = e.ready ? "Ready" : "Not built yet";
            // Functional (every recipe game, and the experimental ones we tested), else
            // Experimental (a disc nobody has tried yet); known before it is built
            if (g->experimental) e.tested = TestedGames_Find(e.id);
            if (e.experimental && TestedFunctional(e.id)) e.experimental = false;
            e.compat = e.experimental ? "Experimental" : "Functional";
            // played through from start to end: Sonic and the Black Knight, which this project
            // started from (it was fully playable there already)
            if (g->id && !strcmp(g->id, "blackknight")) e.compat = "Playable";
        }
        // its picture: the disc banner / channel icon / title image tools/game_icon.py made
        // when its code or program was built (next to the library, as the window icon uses)
        // (test aid: RECOMP_UI_DISC_ART=1 shows every game's disc picture, game_art.h, instead)
        static const bool discArt = getenv("RECOMP_UI_DISC_ART") != nullptr;
        if (g && !discArt)
        {
            fs::path pic = Game_IsExternal(g) ? External_IconPath(*g)
                                              : fs::path(GameDll_Path(*g)).replace_extension(".png");
            if (fs::exists(pic, ec)) { std::u8string u = pic.u8string(); e.icon = "file:" + std::string(u.begin(), u.end()); }
        }
        // not built yet: the disc's own banner (GameCube), made once from the installed files
        if (e.icon.empty() && GameArt_FromInstall(e.id, p)) e.icon = GameArt_Url(e.id);
        // box art: the disc's ID, and a custom cover next to the image it was installed from
        e.coverId = DiscIdOf(p);
        if (e.coverId.empty()) e.coverId = e.id;
        if (DiscHeader h; LocalGames_ReadHeader(p, h)) e.internalName = h.title;
        e.customCover = CustomCoverOf(Install_SourceImage(p));
        out.push_back(std::move(e));
    }
    // the game folders' images of games not installed (one line per game ID: the first image)
    for (const LibraryImage& img : images)
    {
        bool have = std::any_of(out.begin(), out.end(), [&](const GameListEntry& o) { return o.id == img.id; });
        if (have) continue;
        GameListEntry e;
        e.image = img.path;
        e.id = img.id;
        e.release = Release_Find(e.id);
        const GameInfo* g = e.release ? e.release->gameInfo : nullptr;
        // (a disc without a recipe: its name from GameTDB's lists, as Dolphin's game list, else
        // the header's internal name, else the file's)
        e.internalName = img.title;
        e.title = g ? g->title : TitleDb_Name(e.id);
        if (e.title.empty()) e.title = !img.title.empty() ? img.title : Utf8Name(img.path.stem());
        const RomConsole* rom = RomConsole_OfId(e.id);
        e.region = e.release ? e.release->name : rom ? Rom_RegionOf(e.image) : RegionOf(e.id);
        e.console = g ? ConsoleName(g)
                      : rom ? rom->name
                      : e.id.size() == 6 ? Console_Name(e.id[0] == 'R' || e.id[0] == 'S' ? "wii" : "gc")
                      : e.id.size() == 8 ? Console_Name("xbox") : "";
        // a GameCube or Wii disc no recipe knows installs as an experimental game
        // (local_games.h), unless we have tested it; an Xbox one (its ID is the 8-digit title
        // ID, Install_GameId) can't: only the Xbox games with a recipe have a program
        e.unplayable = !g && e.id.size() == 8;
        e.experimental = !g && !e.unplayable && !TestedFunctional(e.id);
        if (!g) e.tested = TestedGames_Find(e.id);
        e.status = e.unplayable ? "Not supported" : "Not installed";
        // (as the installed ones above)
        if (!e.unplayable)
            e.compat = g && Game_IsExternal(g)                      ? "In progress"
                       : g && g->id && !strcmp(g->id, "blackknight") ? "Playable"
                       : e.experimental                              ? "Experimental"
                                                                     : "Functional";
        e.icon = GameArt_Url(e.id);   // (the scan made it from the image: library.cpp)
        e.coverId = e.id;             // (read from the image's header: Install_GameId)
        e.customCover = CustomCoverOf(img.path);
        out.push_back(std::move(e));
    }
    return out;
}

void GameList_AddMadeUp(std::vector<GameListEntry>& list)
{
    static const char* const spec = getenv("RECOMP_UI_MADE_UP");
    int consoles = 0, games = 0;
    if (!spec || sscanf(spec, "%d,%d", &consoles, &games) != 2 || consoles < 1) return;
    static const char* const kFirst[] = { "Kite", "Lantern", "Turnip", "Marble", "Clock", "Harbour", "Copper", "Ferry" };
    static const char* const kSecond[] = { "Office", "Postman", "Regatta", "Orchard", "Railway", "Choir", "Festival" };
    static const char* const kStatus[] = { "Ready", "Not built yet", "Not installed", "Update available" };
    static const char* const kCompat[] = { "Experimental", "In progress", "Functional" };
    for (int i = 0; i < games; i++)
    {
        GameListEntry e;
        e.title = std::string(kFirst[i * 5 % 8]) + " " + kSecond[i * 3 % 7] + " " + std::to_string(i + 1);
        e.console = "Made-up console " + std::to_string(i % consoles + 1);
        e.region = i % 3 ? "Europe" : "USA";
        e.id = "TEST" + std::to_string(i);
        e.status = kStatus[i % 4];
        e.compat = kCompat[i % 3];
        e.ready = i % 4 == 0 || i % 4 == 3;
        e.unplayable = true;   // (nothing to install or build)
        e.image = "made-up/" + e.id;
        list.push_back(std::move(e));
    }
}

GameListAction GameList_Draw(const std::vector<GameListEntry>& entries, int current, GameListView view,
                             const char* filter, const char* console, float width, float height)
{
    GameListAction act;
    // the first frame (and after switching views): the cursor goes to the chosen game
    static GameListView lastView = (GameListView)-1;
    bool focusCurrent = lastView != view;
    lastView = view;
    // which entries the filter lets through
    std::vector<int> shown;
    for (int i = 0; i < (int)entries.size(); i++)
        if ((!*console || entries[i].console == console) &&
            (ContainsNoCase(entries[i].title, filter) || ContainsNoCase(entries[i].id, filter))) shown.push_back(i);

    if (view == GameListView::List)
    {
        ImGuiTableFlags flags = ImGuiTableFlags_Sortable | ImGuiTableFlags_Resizable | ImGuiTableFlags_RowBg |
                                ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersOuter;
        const float room = width > 0 ? width : ImGui::GetContentRegionAvail().x;
        if (!ImGui::BeginTable("games", 7, flags, ImVec2(width, height))) return act;
        ImGui::TableSetupScrollFreeze(0, 1);
        // the title takes what the fixed-width columns leave
        auto fixed = [](const char* widest) { return ImGui::CalcTextSize(widest).x + ImGui::GetStyle().CellPadding.x * 2; };
        // the banner column, as Dolphin's list: 3:1, the GameCube banner's shape
        // (with box art on: taller rows and a cover's portrait cell, about 5:7)
        const float iconSize = ImGui::GetFontSize() * (g_config.gameCovers ? 3.2f : 2.0f);   // row height
        const float iconW = g_config.gameCovers ? iconSize * 0.72f : iconSize * 3.0f;
        ImGui::TableSetupColumn("##icon", ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoSort, iconW);
        ImGui::TableSetupColumn("Title", ImGuiTableColumnFlags_DefaultSort | ImGuiTableColumnFlags_WidthStretch);
        float consoleW = fixed("Xbox 360 ");   // (as wide as the longest name in the list)
        float idW = fixed("RSBEPP ");          // (a Game Boy game's ID is longer)
        for (const GameListEntry& e : entries)
        {
            consoleW = std::max(consoleW, fixed(e.console.c_str()));
            idW = std::max(idW, fixed((e.id + " ").c_str()));
        }
        // In a narrow window the title would be left with next to nothing, so columns are left out until
        // it has room for a name: what a player misses least goes first (all of it is in Properties too)
        const char* const kNames[] = { "Console", "Region", "ID", "Status", "Compatibility" };
        const float widths[] = { consoleW, fixed("Project+ "), idW, fixed("Unsupported version "), fixed("Compatibility ") };
        const float gap = ImGui::GetStyle().CellPadding.x * 2;
        float titleRoom = room - ImGui::GetStyle().ScrollbarSize - iconW - 2 * gap;
        for (float w : widths) titleRoom -= w + gap;
        bool shownColumn[] = { true, true, true, true, true };
        for (int c : { 2, 1, 0, 4 })   // ID, Region, Console, Compatibility; the status always stays
        {
            if (titleRoom >= ImGui::GetFontSize() * 8) break;
            shownColumn[c] = false;
            titleRoom += widths[c] + gap;
        }
        for (int c = 0; c < 5; c++)
            ImGui::TableSetupColumn(kNames[c], ImGuiTableColumnFlags_WidthFixed | (shownColumn[c] ? 0 : ImGuiTableColumnFlags_Disabled), widths[c]);
        ImGui::TableHeadersRow();
        // sort by the clicked column (ties: by title)
        if (ImGuiTableSortSpecs* specs = ImGui::TableGetSortSpecs(); specs && specs->SpecsCount)
        {
            const ImGuiTableColumnSortSpecs& s = specs->Specs[0];
            auto key = [&](const GameListEntry& e) -> const std::string& {
                switch (s.ColumnIndex)
                {
                case 2: return e.console;
                case 3: return e.region;
                case 4: return e.id;
                case 5: return e.status;
                case 6: return e.compat;
                default: return e.title;
                }
            };
            std::stable_sort(shown.begin(), shown.end(), [&](int a, int b) {
                int c = CompareNoCase(key(entries[a]), key(entries[b]));
                if (!c) c = CompareNoCase(entries[a].title, entries[b].title);
                return s.SortDirection == ImGuiSortDirection_Descending ? c > 0 : c < 0;
            });
        }
        auto drawRow = [&](int i) {
            const GameListEntry& e = entries[i];
            ImGui::PushID(i);
            ImGui::TableNextRow(0, iconSize);
            ImGui::TableNextColumn();
            // the whole row is one selectable (from the icon column); double click plays
            float cellX = ImGui::GetCursorPosX();
            if (ImGui::Selectable("##row", i == current,
                                  ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick,
                                  ImVec2(0, iconSize)))
            {
                act.selected = i;
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) act.activated = i;
            }
            // the keyboard/controller cursor starts on the chosen game
            if (i == current && focusCurrent) ImGui::SetKeyboardFocusHere(-1);
            // moving onto a row with the keyboard or a controller shows that game
            if (ImGui::IsItemFocused() && i != current && act.selected < 0 && ImGui::GetIO().NavVisible) act.selected = i;
            ContextMenu(i, act);
            // the icon over the selectable's left end, then the title
            ImGui::SameLine(0, 0);
            ImGui::SetCursorPosX(cellX);
            ImVec2 picSize;
            std::string pic = PictureOf(e);
            if (ImTextureID tex = pic.empty() ? ImTextureID{} : UiImage_Get(pic, &picSize))
            {
                // fitted into the cell (3:1, or a cover's shape), centred, a little inset
                ImVec2 c = ImGui::GetCursorScreenPos();
                float inset = iconSize * 0.06f, bw = iconW - 2 * inset, bh = iconSize - 2 * inset;
                float k = std::min(bw / picSize.x, bh / picSize.y);
                ImVec2 a(c.x + inset + (bw - picSize.x * k) * 0.5f, c.y + inset + (bh - picSize.y * k) * 0.5f);
                ImGui::GetWindowDrawList()->AddImage(tex, a, ImVec2(a.x + picSize.x * k, a.y + picSize.y * k));
            }
            else if (g_config.gameCovers)
            {
                ImVec2 c = ImGui::GetCursorScreenPos();
                float inset = iconSize * 0.06f;
                DrawLabel(ImGui::GetWindowDrawList(), e.title, ImVec2(c.x + inset, c.y + inset),
                          ImVec2(c.x + iconW - inset, c.y + iconSize - inset), ImGui::GetFontSize() * 0.3f);
            }
            ImGui::Dummy(ImVec2(iconW, iconSize));
            auto midText = [&](auto&& draw) {
                // text centred on the taller row
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (iconSize - ImGui::GetTextLineHeight()) * 0.5f);
                draw();
            };
            ImGui::TableNextColumn();
            midText([&] { ImGui::TextUnformatted(e.title.c_str()); });
            ImGui::TableNextColumn();
            midText([&] { ImGui::TextColored(ConsoleColor(e.console), "%s", e.console.c_str()); });
            ImGui::TableNextColumn();
            midText([&] { ImGui::TextUnformatted(e.region.c_str()); });
            ImGui::TableNextColumn();
            midText([&] { ImGui::TextDisabled("%s", e.id.c_str()); });
            ImGui::TableNextColumn();
            midText([&] { ImGui::TextColored(StatusColor(e), "%s", e.status.c_str()); });
            ImGui::TableNextColumn();
            midText([&] { ImGui::TextColored(GameList_CompatColor(e.compat), "%s", e.compat.c_str()); });
            // a disc we have tried: what we saw, on hovering its compatibility (docs/tested-games.md)
            if (e.tested && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", TestedGames_Text(*e.tested).c_str());
            ImGui::PopID();
        };
        // only the rows in view are drawn (and their covers asked for), and the chosen game's, which
        // the cursor may be sent to
        ImGuiListClipper clipper;
        clipper.Begin((int)shown.size());
        if (auto at = std::find(shown.begin(), shown.end(), current); at != shown.end())
            clipper.IncludeItemByIndex((int)(at - shown.begin()));
        while (clipper.Step())
            for (int n = clipper.DisplayStart; n < clipper.DisplayEnd; n++) drawRow(shown[n]);
        act.inside = ImGui::IsWindowFocused();
        // (what the cursor stands on after Escape is the table's own scrolling window; IsItemFocused doesn't
        // know it once the table has ended)
        const ImGuiID frame = ImGui::GetCurrentWindow()->ChildId;
        ImGui::EndTable();
        act.framed = frame && ImGui::GetFocusID() == frame;
        return act;
    }

    // grid, like Dolphin's: the picture with the title under it, tiles sorted by title. As many
    // tiles per row as fit at their smallest width, then widened so the row fills the space.
    std::stable_sort(shown.begin(), shown.end(), [&](int a, int b) { return CompareNoCase(entries[a].title, entries[b].title) < 0; });
    ImGui::BeginChild("grid", ImVec2(width, height), ImGuiChildFlags_NavFlattened);
    const float fs = ImGui::GetFontSize();
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float minW = fs * 9.0f;
    float avail = ImGui::GetContentRegionAvail().x;
    int perRow = std::max(1, (int)((avail + spacing) / (minW + spacing)));
    float tileW = std::max(minW, (avail - spacing * (perRow - 1)) / perRow);
    const float pad = fs * 0.35f;
    // a 2:1 box: banners (3:1) and channel icons (4:3) both fit; with box art on, a cover's
    // portrait box (about 5:7; a banner shows centred in it)
    const float picH = (tileW - 2 * pad) * (g_config.gameCovers ? 1.4f : 0.5f);
    const float tileH = pad + picH + pad + fs * 2.3f + fs * 1.1f + pad;   // picture, 2 title lines, status line
    auto drawTile = [&](int n) {
        int i = shown[n];
        const GameListEntry& e = entries[i];
        ImGui::PushID(i);
        if (n % perRow) ImGui::SameLine();
        ImVec2 pos = ImGui::GetCursorScreenPos();
        if (ImGui::Selectable("##tile", i == current, ImGuiSelectableFlags_AllowDoubleClick, ImVec2(tileW, tileH)))
        {
            act.selected = i;
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) act.activated = i;
        }
        // (the tile has room for the status only)
        if (!e.compat.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
            ImGui::SetTooltip("%s%s%s", e.compat.c_str(), e.tested ? ": " : "", e.tested ? TestedGames_Text(*e.tested).c_str() : "");
        if (i == current && focusCurrent) ImGui::SetKeyboardFocusHere(-1);
        if (ImGui::IsItemFocused() && i != current && act.selected < 0 && ImGui::GetIO().NavVisible) act.selected = i;
        ContextMenu(i, act);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        // the picture, centred in its box (a label when there is none)
        ImVec2 box0(pos.x + pad, pos.y + pad), box1(pos.x + tileW - pad, pos.y + pad + picH);
        ImVec2 picSize;
        std::string pic = PictureOf(e);
        if (ImTextureID tex = pic.empty() ? ImTextureID{} : UiImage_Get(pic, &picSize))
        {
            float s = std::min((box1.x - box0.x) / picSize.x, (box1.y - box0.y) / picSize.y);
            ImVec2 d(picSize.x * s, picSize.y * s);
            ImVec2 a(box0.x + (box1.x - box0.x - d.x) * 0.5f, box0.y + (box1.y - box0.y - d.y) * 0.5f);
            dl->AddImage(tex, a, ImVec2(a.x + d.x, a.y + d.y));
        }
        else
        {
            DrawLabel(dl, e.title, box0, box1, fs * 0.35f);
            // the console's name in its colour, so a picture-less tile still says what it is
            ImVec2 ts = ImGui::CalcTextSize(e.console.c_str());
            dl->AddText(ImVec2((box0.x + box1.x - ts.x) * 0.5f, (box0.y + box1.y - ts.y) * 0.5f),
                        ImGui::GetColorU32(ConsoleColor(e.console)), e.console.c_str());
        }
        // the title under it: up to two lines, centred, cut at the tile's edge
        float textW = tileW - 2 * pad;
        float ty = box1.y + pad;
        ImGui::PushClipRect(ImVec2(pos.x, ty), ImVec2(pos.x + tileW, ty + fs * 2.3f), true);
        const char* t = e.title.c_str();
        const char* end = t + e.title.size();
        ImFont* font = ImGui::GetFont();
        for (int line = 0; line < 2 && t < end; line++)
        {
            const char* lineEnd = font->CalcWordWrapPosition(fs, t, end, textW);
            if (lineEnd == t) lineEnd = t + 1;
            ImVec2 ls = ImGui::CalcTextSize(t, lineEnd);
            dl->AddText(ImVec2(pos.x + (tileW - ls.x) * 0.5f, ty + line * fs * 1.15f), ImGui::GetColorU32(ImGuiCol_Text), t, lineEnd);
            t = lineEnd;
            while (t < end && *t == ' ') t++;
        }
        ImGui::PopClipRect();
        // its status, small and coloured (console colour dot first)
        float sy = ty + fs * 2.3f;
        dl->AddCircleFilled(ImVec2(pos.x + pad + fs * 0.3f, sy + fs * 0.5f), fs * 0.25f, ImGui::GetColorU32(ConsoleColor(e.console)));
        dl->AddText(ImVec2(pos.x + pad + fs * 0.8f, sy), ImGui::GetColorU32(StatusColor(e)), e.status.c_str());
        ImGui::PopID();
    };
    // (a row of tiles at a time, as the list above)
    ImGuiListClipper clipper;
    clipper.Begin(((int)shown.size() + perRow - 1) / perRow, tileH + ImGui::GetStyle().ItemSpacing.y);
    if (auto at = std::find(shown.begin(), shown.end(), current); at != shown.end())
        clipper.IncludeItemByIndex((int)(at - shown.begin()) / perRow);
    while (clipper.Step())
        for (int n = clipper.DisplayStart * perRow; n < std::min(clipper.DisplayEnd * perRow, (int)shown.size()); n++) drawTile(n);
    if (shown.empty()) ImGui::TextDisabled("No games match.");
    act.inside = ImGui::IsWindowFocused();
    ImGui::EndChild();
    return act;
}
