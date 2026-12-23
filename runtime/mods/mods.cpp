// SPDX-License-Identifier: GPL-3.0-or-later
#include "mods.h"
#include "../game.h"
#include "../install/releases.h"
#include "../log.h"
#include "../game_folder.h"
#include "../platform/platform.h"
#include "patch_apply.h"

#include <algorithm>
#include <format>
#include <fstream>
#include <iterator>
#include <array>
#include <optional>
#include <set>
#include <sstream>
#include <string_view>

namespace fs = std::filesystem;

namespace
{

std::vector<ModInfo> s_loadedMods;
std::string s_modsDirOverride;
fs::path s_cacheDir;

// Section 0 case rules: only A-Z and a-z are touched
std::string FoldCase(std::string text)
{
    for (char& character : text)
        if (character >= 'A' && character <= 'Z') character = static_cast<char>(character + ('a' - 'A'));
    return text;
}

std::string UpperCase(std::string text)
{
    for (char& character : text)
        if (character >= 'a' && character <= 'z') character = static_cast<char>(character - ('a' - 'A'));
    return text;
}

bool EqualIgnoringCase(const std::string& left, const std::string& right)
{
    return left.size() == right.size() && FoldCase(left) == FoldCase(right);
}

bool StartsWithIgnoringCase(const std::string& text, std::string_view prefix)
{
    return text.size() >= prefix.size() && FoldCase(text.substr(0, prefix.size())) == prefix;
}

std::string Utf8(const fs::path& path)
{
    const std::u8string nativeUtf8Text = path.u8string();
    return std::string(nativeUtf8Text.begin(), nativeUtf8Text.end());
}

constexpr std::string_view byteOrderMark = "\xEF\xBB\xBF";
constexpr std::string_view releaseSeparators = " ,;";

std::string TrimWhitespace(const std::string& text)
{
    constexpr std::string_view whitespace = " \t\r\n";
    const size_t first = text.find_first_not_of(whitespace);
    if (first == std::string::npos) return std::string();
    const size_t last = text.find_last_not_of(whitespace);
    return text.substr(first, last - first + 1);
}

std::string RemoveEnclosingQuotes(const std::string& value)
{
    if (value.size() >= 2 && value.front() == '"' && value.back() == '"') return value.substr(1, value.size() - 2);
    return value;
}

void AppendReleaseTokens(const std::string& value, std::vector<std::string>& releases)
{
    size_t tokenStart = 0;
    while (tokenStart < value.size())
    {
        size_t tokenEnd = value.find_first_of(releaseSeparators, tokenStart);
        if (tokenEnd == std::string::npos) tokenEnd = value.size();
        if (tokenEnd > tokenStart) releases.push_back(UpperCase(value.substr(tokenStart, tokenEnd - tokenStart)));
        tokenStart = tokenEnd + 1;
    }
}

// One recognised key of mod.ini lands in its field; anything else is dropped
void ApplyModIniKey(const std::string& key, const std::string& value, ModInfo& modInfo)
{
    if (key == "author") modInfo.author = value;
    else if (key == "description") modInfo.description = value;
    else if (key == "name" || key == "title") modInfo.title = value;
    else if (key == "releases") AppendReleaseTokens(value, modInfo.releases);
    else if (key == "version") modInfo.version = value;
}

void ReadModIniKeys(const fs::path& iniPath, ModInfo& modInfo)
{
    // Ordinary path and text mode on purpose: an unopenable path simply yields no keys, and on Windows
    // the C runtime stops the text at a 0x1A byte.
    std::ifstream iniStream(iniPath);
    if (!iniStream) return;
    std::string iniText((std::istreambuf_iterator<char>(iniStream)), std::istreambuf_iterator<char>());
    if (iniText.starts_with(byteOrderMark)) iniText.erase(0, byteOrderMark.size());
    std::istringstream lineSource(iniText);
    std::string iniLine;
    while (std::getline(lineSource, iniLine))
    {
        const std::string lineText = TrimWhitespace(iniLine);
        if (lineText.empty() || lineText.front() == ';' || lineText.front() == '#' || lineText.front() == '[') continue;
        const size_t equalsPosition = lineText.find('=');
        if (equalsPosition == std::string::npos) continue;
        const std::string key = FoldCase(TrimWhitespace(lineText.substr(0, equalsPosition)));
        const std::string value = RemoveEnclosingQuotes(TrimWhitespace(lineText.substr(equalsPosition + 1)));
        if (!value.empty()) ApplyModIniKey(key, value, modInfo);
    }
}

constexpr int contentRootLookLimit = 3;

bool HasFilesSubfolder(const fs::path& folder)
{
    std::error_code statusError;
    return fs::is_directory(folder / "files", statusError);
}

bool HasModIni(const fs::path& folder)
{
    std::error_code statusError;
    return fs::exists(folder / "mod.ini", statusError);
}

// The one entry of a folder, when there is exactly one and it is a folder that looks like a mod
std::optional<fs::path> SoleInnerModFolder(const fs::path& folder)
{
    std::error_code iterationError;
    fs::directory_iterator entry(folder, iterationError);
    if (iterationError || entry == fs::directory_iterator()) return std::nullopt;
    const fs::path soleEntry = entry->path();
    entry.increment(iterationError);
    if (iterationError || entry != fs::directory_iterator()) return std::nullopt;
    std::error_code statusError;
    if (!fs::is_directory(soleEntry, statusError)) return std::nullopt;
    if (!HasFilesSubfolder(soleEntry) && !HasModIni(soleEntry)) return std::nullopt;
    return soleEntry;
}

fs::path FindContentRoot(const fs::path& modFolder)
{
    fs::path examinedFolder = modFolder;
    for (int lookCount = 0; lookCount < contentRootLookLimit; ++lookCount)
    {
        if (HasFilesSubfolder(examinedFolder)) return examinedFolder / "files";
        if (HasModIni(examinedFolder)) return examinedFolder;
        const std::optional<fs::path> innerFolder = SoleInnerModFolder(examinedFolder);
        if (!innerFolder) return examinedFolder;
        examinedFolder = *innerFolder;
    }
    return examinedFolder;   // reached by the last descent: taken as it is
}

struct FileOfFolder
{
    std::string relativePath;   // '/'-separated, UTF-8
    fs::path ownPath;           // long-path form on Windows
};

std::vector<FileOfFolder> FilesOfFolder(const fs::path& folder)
{
    std::vector<FileOfFolder> files;
    const fs::path listedFolder = Mods_LongPath(folder);
    std::error_code iterationError;
    fs::recursive_directory_iterator entry(listedFolder, fs::directory_options::skip_permission_denied, iterationError);
    for (; !iterationError && entry != fs::recursive_directory_iterator(); entry.increment(iterationError))
    {
        std::error_code statusError;
        if (!entry->is_regular_file(statusError)) continue;
        const std::u8string relativeText = entry->path().lexically_relative(listedFolder).generic_u8string();
        files.push_back({ std::string(relativeText.begin(), relativeText.end()), entry->path() });
        // A backslash always counts as a folder separator, also inside a Linux file name
        std::replace(files.back().relativePath.begin(), files.back().relativePath.end(), '\\', '/');
    }
    std::sort(files.begin(), files.end(),
              [](const FileOfFolder& left, const FileOfFolder& right)
              {
                  if (left.relativePath != right.relativePath) return left.relativePath < right.relativePath;
                  return left.ownPath < right.ownPath;   // same relative path: the real nested file sorts first
              });
    return files;
}

// A token naming a region of the release's game whose paired ID is gameId
bool IsRegionNameOfRelease(const std::string& token, const std::string& gameId, const GameRelease* release)
{
    if (!release || !release->gameInfo || !release->gameInfo->modRegions) return false;
    for (size_t regionIndex = 0; regionIndex < release->gameInfo->modRegionCount; ++regionIndex)
    {
        const auto& regionPair = release->gameInfo->modRegions[regionIndex];
        if (regionPair.first && regionPair.second && token == regionPair.first && gameId == regionPair.second) return true;
    }
    return false;
}

bool IsForRelease(const std::vector<std::string>& releases, const std::string& gameId)
{
    if (releases.empty() || gameId.empty()) return true;
    const GameRelease* release = Release_Find(gameId);
    return std::any_of(releases.begin(), releases.end(), [&](const std::string& token) {
        return token == gameId || IsRegionNameOfRelease(token, gameId, release);
    });
}

fs::path FindModIniFile(const ModInfo& modInfo)
{
    const std::array<fs::path, 3> candidates = { modInfo.dir / "mod.ini", modInfo.root / "mod.ini",
                                                 modInfo.root.parent_path() / "mod.ini" };
    for (const fs::path& candidate : candidates)
    {
        std::error_code statusError;
        if (fs::is_regular_file(candidate, statusError)) return candidate;
    }
    return fs::path();
}

ModInfo DescribeModFolder(const fs::path& modFolder, const std::string& gameId)
{
    ModInfo modInfo;
    const std::u8string folderName = modFolder.filename().u8string();
    modInfo.folder.assign(folderName.begin(), folderName.end());
    modInfo.dir = modFolder;
    modInfo.root = FindContentRoot(modFolder);
    const fs::path iniPath = FindModIniFile(modInfo);
    if (!iniPath.empty()) ReadModIniKeys(iniPath, modInfo);
    if (modInfo.title.empty()) modInfo.title = modInfo.folder;
    modInfo.forRelease = IsForRelease(modInfo.releases, gameId);
    modInfo.fileCount = FilesOfFolder(modInfo.root).size();
    return modInfo;
}

// Sub-folders of the roots that count as mods, first spelling of a name wins
std::vector<fs::path> DiscoverModFolders(const std::vector<fs::path>& roots)
{
    std::vector<fs::path> discovered;
    std::set<std::string> takenNames;
    for (const fs::path& root : roots)
    {
        std::error_code statusError;
        if (!fs::is_directory(root, statusError)) continue;
        std::vector<fs::path> subfolders;
        std::error_code iterationError;
        for (fs::directory_iterator entry(root, iterationError); !iterationError && entry != fs::directory_iterator();
             entry.increment(iterationError))
        {
            std::error_code entryError;
            if (entry->is_directory(entryError)) subfolders.push_back(entry->path());
        }
        std::sort(subfolders.begin(), subfolders.end());
        for (const fs::path& subfolder : subfolders)
        {
            const std::u8string folderName = subfolder.filename().u8string();
            if (folderName.empty() || folderName.front() == u8'.') continue;
            if (takenNames.insert(FoldCase(std::string(folderName.begin(), folderName.end()))).second)
                discovered.push_back(subfolder);
        }
    }
    return discovered;
}

std::vector<ModInfo> ApplyLoadOrder(std::vector<ModInfo> discovered, const std::vector<ModSetting>& settings)
{
    std::vector<ModInfo> ordered;
    std::vector<bool> alreadyOrdered(discovered.size(), false);
    for (const ModSetting& setting : settings)
    {
        for (size_t position = 0; position < discovered.size(); ++position)
        {
            if (alreadyOrdered[position] || !EqualIgnoringCase(discovered[position].folder, setting.folder)) continue;
            alreadyOrdered[position] = true;
            discovered[position].enabled = setting.enabled;
            ordered.push_back(std::move(discovered[position]));
            break;
        }
    }
    for (size_t position = 0; position < discovered.size(); ++position)
        if (!alreadyOrdered[position]) ordered.push_back(std::move(discovered[position]));
    return ordered;
}

// Folded disc path -> its spelling in the caller's list (the first one given)
using DiscPathIndex = std::map<std::string, std::string>;

DiscPathIndex BuildDiscPathIndex(const std::vector<std::string>& discFiles)
{
    DiscPathIndex discPathIndex;
    for (const std::string& discPathSpelling : discFiles) discPathIndex.emplace(FoldCase(discPathSpelling), discPathSpelling);
    return discPathIndex;
}

bool LookUpDiscPath(const DiscPathIndex& discPathIndex, const std::string& relativePath, std::string& discPath)
{
    const auto found = discPathIndex.find(FoldCase(relativePath));
    if (found == discPathIndex.end()) return false;
    discPath = found->second;
    return true;
}

constexpr std::string_view patchesPrefix = "patches/";
constexpr std::array<std::string_view, 8> metadataExtensions = { ".gct", ".gif", ".jpeg", ".jpg", ".json", ".md", ".png", ".webp" };
constexpr std::array<std::string_view, 2> metadataNames = { "mod.ini", "packed_files.bin" };
constexpr std::array<std::string_view, 2> metadataPaths = { "main.dol", "sys/main.dol" };
constexpr std::array<std::string_view, 3> metadataPrefixes = { "gecko/", "hooks/", "patches/" };

std::string LastComponent(const std::string& relativePath)
{
    const size_t slashPosition = relativePath.rfind('/');
    return slashPosition == std::string::npos ? relativePath : relativePath.substr(slashPosition + 1);
}

std::string ExtensionOf(const std::string& name)
{
    const size_t dotPosition = name.rfind('.');
    return dotPosition == std::string::npos ? std::string() : name.substr(dotPosition);
}

bool IsMetadata(const std::string& relativePath)
{
    const std::string lowerPath = FoldCase(relativePath);
    const std::string name = LastComponent(lowerPath);
    const std::string extension = ExtensionOf(name);
    const auto listed = [](const auto& table, const std::string& text) {
        return std::find(table.begin(), table.end(), text) != table.end();
    };
    if (listed(metadataExtensions, extension) || listed(metadataNames, name) || listed(metadataPaths, lowerPath)) return true;
    if (std::any_of(metadataPrefixes.begin(), metadataPrefixes.end(),
                    [&](std::string_view prefix) { return lowerPath.starts_with(prefix); }))
        return true;
    return name.starts_with("readme") || Patch_FormatOf(name) != PatchFormat::None;
}

enum class OfferedFileKind { Replacement, Patch, Metadata, Unknown };

struct OfferedFileClassification
{
    OfferedFileKind kind = OfferedFileKind::Unknown;
    std::string discPath;   // for replacements and patches
};

OfferedFileClassification ClassifyOfferedFile(const std::string& relativePath, const DiscPathIndex& discPathIndex)
{
    OfferedFileClassification classification;
    if (LookUpDiscPath(discPathIndex, relativePath, classification.discPath))
    {
        classification.kind = OfferedFileKind::Replacement;
        return classification;
    }
    std::string target = Patch_TargetName(relativePath);
    if (!target.empty())
    {
        if (StartsWithIgnoringCase(target, patchesPrefix)) target.erase(0, patchesPrefix.size());
        if (LookUpDiscPath(discPathIndex, target, classification.discPath))
        {
            classification.kind = OfferedFileKind::Patch;
            return classification;
        }
    }
    classification.kind = IsMetadata(relativePath) ? OfferedFileKind::Metadata : OfferedFileKind::Unknown;
    return classification;
}

constexpr uint64_t maximumReplacementSize = 0xFFFFFFFFull;
constexpr size_t unknownListLimit = 5;

struct ReplacementOffer
{
    std::string discPath;
    fs::path ownPath;
    uint64_t size = 0;
    bool usable = true;   // false: size unreadable or past the limit (warned about, never used)
};

struct PatchOffer
{
    std::string discPath;
    fs::path ownPath;
    std::string relativePath;   // as offered; names the patch format
};

struct ModOffers
{
    std::vector<ReplacementOffer> replacements;   // in offer order, unusable ones included
    std::vector<PatchOffer> patches;
    std::vector<std::string> unknownRelativePaths;
};

// Sorts what one participating mod brings; replacements keep their order and a usability mark
ModOffers OffersOfMod(const ModInfo& modInfo, const DiscPathIndex& discPathIndex)
{
    std::vector<FileOfFolder> offeredFiles = FilesOfFolder(modInfo.root);
    if (modInfo.root != modInfo.dir)
    {
        const fs::path extraPatchesFolder = modInfo.dir / "patches";
        std::error_code statusError;
        if (fs::is_directory(extraPatchesFolder, statusError))
            for (FileOfFolder& patchFile : FilesOfFolder(extraPatchesFolder))
                offeredFiles.push_back({ std::string(patchesPrefix) + patchFile.relativePath, std::move(patchFile.ownPath) });
    }
    ModOffers offers;
    for (const FileOfFolder& offeredFile : offeredFiles)
    {
        const OfferedFileClassification classification = ClassifyOfferedFile(offeredFile.relativePath, discPathIndex);
        switch (classification.kind)
        {
        case OfferedFileKind::Replacement:
        {
            std::error_code sizeError;
            const uint64_t replacementSize = fs::file_size(offeredFile.ownPath, sizeError);
            const bool usable = !sizeError && replacementSize <= maximumReplacementSize;
            offers.replacements.push_back({ classification.discPath, offeredFile.ownPath, usable ? replacementSize : 0, usable });
            break;
        }
        case OfferedFileKind::Patch:
            offers.patches.push_back({ classification.discPath, offeredFile.ownPath, offeredFile.relativePath });
            break;
        case OfferedFileKind::Unknown:
            offers.unknownRelativePaths.push_back(offeredFile.relativePath);
            break;
        case OfferedFileKind::Metadata:
            break;
        }
    }
    return offers;
}

std::string JoinWithCommas(const std::vector<std::string>& items)
{
    std::string joined;
    for (const std::string& item : items)
    {
        if (!joined.empty()) joined += ", ";
        joined += item;
    }
    return joined;
}

std::string SummariseUnknownFiles(const std::vector<std::string>& unknownPaths)
{
    const size_t shownCount = std::min(unknownPaths.size(), unknownListLimit);
    std::string summary = JoinWithCommas(std::vector<std::string>(unknownPaths.begin(), unknownPaths.begin() + shownCount));
    if (unknownPaths.size() > shownCount) summary += ", ...";
    return summary;
}

fs::path PathFromUtf8(const std::string& text)
{
    return fs::path(std::u8string(text.begin(), text.end()));
}

// Drops cache files that no overlay entry points at (only for a cache folder set by the caller)
void PruneCache(const std::map<std::string, ModOverride>& overlay)
{
    if (s_cacheDir.empty()) return;
    std::set<fs::path> hostNames;
    for (const auto& overlayEntry : overlay) hostNames.insert(overlayEntry.second.host.filename());
    std::vector<fs::path> unusedFiles;
    std::error_code iterationError;
    for (fs::directory_iterator cacheEntry(s_cacheDir, iterationError); !iterationError && cacheEntry != fs::directory_iterator();
         cacheEntry.increment(iterationError))
    {
        std::error_code statusError;
        if (cacheEntry->is_regular_file(statusError) && !hostNames.count(cacheEntry->path().filename()))
            unusedFiles.push_back(cacheEntry->path());
    }
    for (const fs::path& unusedFile : unusedFiles)
    {
        std::error_code removeError;
        fs::remove(unusedFile, removeError);
    }
}

bool ReadAll(const fs::path& p, std::vector<uint8_t>& out)
{
    std::ifstream f(Mods_LongPath(p), std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

// FNV-1a 64 over a file's path, size and modification time: what a patched file was made
// from, so the cache never hands out a result of older inputs
uint64_t InputsHash(uint64_t h, const fs::path& p)
{
    std::error_code ec;
    std::string s = Utf8(p) + "|" + std::to_string(fs::file_size(p, ec)) + "|" +
                    std::to_string((long long)fs::last_write_time(p, ec).time_since_epoch().count()) + ";";   // (libc++: a 128-bit count)
    for (unsigned char c : s) h = (h ^ c) * 0x100000001B3ull;
    return h;
}

struct FilePatch
{
    size_t mod;
    fs::path host;
    std::string rel;   // as named in the mod
};

// Applies the patches for one disc file to the file the game would otherwise read (base)
// and writes the result to the cache; false (and the overlay keeps base) if none applied.
bool PatchFile(const std::vector<ModInfo>& mods, const std::string& discPath, const fs::path& base,
               const std::vector<FilePatch>& patches, ModOverride& out)
{
    uint64_t key = InputsHash(0xCBF29CE484222325ull, base);
    for (auto& p : patches) key = InputsHash(key, p.host);
    fs::path dir = s_cacheDir.empty() ? fs::temp_directory_path() / "recomparch_mod_cache" : s_cacheDir;
    std::string leaf = discPath.substr(discPath.rfind('/') + 1);
    fs::path cached = dir / std::format("{:016x}_{}", key, leaf);
    std::error_code ec;
    if (fs::exists(cached, ec))   // made before from the same inputs
    {
        out = { cached, fs::file_size(cached, ec), patches.front().mod };
        LOG_INFO("mods: {} patched by {} patch(es) (cached)", discPath, patches.size());
        return true;
    }
    std::vector<uint8_t> data, patch, next;
    if (!ReadAll(base, data))
    {
        LOG_WARN("mods: cannot read {} to patch it", Utf8(base));
        return false;
    }
    int applied = 0;
    for (auto& p : patches)
    {
        std::string err;
        if (!ReadAll(p.host, patch) || !Patch_Apply(Patch_FormatOf(p.rel), patch, data, next, err))
        {
            LOG_WARN("mods: {}: {} not applied: {}", mods[p.mod].title, p.rel, err.empty() ? "cannot read it" : err);
            continue;
        }
        data.swap(next);
        applied++;
        LOG_INFO("mods: {} patches {} ({})", mods[p.mod].title, discPath, p.rel);
    }
    if (!applied || data.size() > 0xFFFFFFFFull) return false;
    fs::create_directories(dir, ec);
    // written under another name first, so a run stopped halfway never leaves a file the
    // next run would take as finished
    fs::path part = cached;
    part += ".part";
    {
        std::ofstream f(Mods_LongPath(part), std::ios::binary);
        f.write((const char*)data.data(), (std::streamsize)data.size());
        if (!f)
        {
            LOG_WARN("mods: cannot write the patched {} to {}", discPath, Utf8(dir));
            return false;
        }
    }
    fs::rename(Mods_LongPath(part), Mods_LongPath(cached), ec);
    if (ec)
    {
        LOG_WARN("mods: cannot write the patched {} to {}", discPath, Utf8(dir));
        return false;
    }
    out = { cached, data.size(), patches.front().mod };
    return true;
}

}

void Mods_SetCacheDir(const fs::path& dir) { s_cacheDir = dir; }

void Mods_SetDirOverride(const std::string& dir)
{
    s_modsDirOverride = dir;
}

std::vector<fs::path> Mods_Roots(const std::string& configuredDir)
{
    if (!s_modsDirOverride.empty()) return { fs::path(s_modsDirOverride) };
    if (!configuredDir.empty()) return { fs::path(configuredDir) };
    std::vector<fs::path> roots;
    if (GameFolder_PerGame() && Game_Current()) roots.push_back(GameFolder_Current() / "mods");
    const fs::path userDir = Platform_UserDir();
    roots.push_back(userDir / "mods");
    roots.push_back(userDir / "game" / "mods");
    roots.push_back(userDir / ".." / "game" / "mods");
    return roots;
}

fs::path Mods_MainDir(const std::string& configuredDir)
{
    if (s_modsDirOverride.empty() && configuredDir.empty() && GameFolder_PerGame() && Game_Current())
        return GameFolder_Current() / "mods";
    const std::vector<fs::path> roots = Mods_Roots(configuredDir);
    for (const fs::path& mainCandidate : roots)
    {
        std::error_code existenceError;
        if (!fs::is_directory(mainCandidate, existenceError)) continue;
        std::error_code canonicalError;
        const fs::path canonicalFolder = fs::weakly_canonical(mainCandidate, canonicalError);
        return canonicalError ? fs::path() : canonicalFolder;
    }
    return roots.front();
}

std::vector<ModInfo> Mods_Scan(const std::vector<fs::path>& roots, const std::vector<ModSetting>& settings, const std::string& gameId)
{
    std::vector<ModInfo> discovered;
    for (const fs::path& modFolder : DiscoverModFolders(roots)) discovered.push_back(DescribeModFolder(modFolder, gameId));
    return ApplyLoadOrder(std::move(discovered), settings);
}

std::vector<ModSetting> Mods_Settings(const std::vector<ModInfo>& mods)
{
    std::vector<ModSetting> settings;
    settings.reserve(mods.size());
    for (const ModInfo& modInfo : mods) settings.push_back({ modInfo.folder, modInfo.enabled });
    return settings;
}

void Mods_PlaceInstalledVariants(std::vector<ModSetting>& settings, const std::vector<std::string>& variantFolders)
{
    if (variantFolders.size() < 2) return;
    // A folder missing from the settings would be placed after every listed one by the next scan,
    // so behind its own switched-off siblings; listing the first variant here keeps it ahead of
    // them. One already listed keeps its place: the siblings go after it anyway.
    const std::string& firstVariant = variantFolders.front();
    const bool firstAlreadyListed = std::any_of(settings.begin(), settings.end(), [&](const ModSetting& setting) {
        return EqualIgnoringCase(setting.folder, firstVariant);
    });
    if (!firstAlreadyListed) settings.push_back(ModSetting{ firstVariant, true });
    for (size_t variantIndex = 1; variantIndex < variantFolders.size(); ++variantIndex)
    {
        const std::string& variantFolder = variantFolders[variantIndex];
        std::erase_if(settings, [&](const ModSetting& setting) { return EqualIgnoringCase(setting.folder, variantFolder); });
        settings.push_back(ModSetting{ variantFolder, false });
    }
    // Every later variant is off now, so a first variant that an earlier install left switched off
    // (an update of a mod whose variants were all off) would leave no variant on at all: switch it
    // on, so the updated mod works again.
    for (ModSetting& setting : settings)
        if (EqualIgnoringCase(setting.folder, firstVariant)) setting.enabled = true;
}

std::map<std::string, ModOverride> Mods_BuildOverlay(const std::vector<ModInfo>& modList, const std::vector<std::string>& gameFilePaths, const fs::path& installedFilesDir)
{
    std::map<std::string, ModOverride> overlay;
    const DiscPathIndex discPathIndex = BuildDiscPathIndex(gameFilePaths);
    std::map<std::string, std::vector<size_t>> contenders;   // disc path -> mod of each usable replacement offer
    std::map<std::string, std::vector<FilePatch>> patchQueues;

    // Per mod: offers, winners (first mod in list order), summary lines
    for (size_t modPosition = 0; modPosition < modList.size(); ++modPosition)
    {
        const ModInfo& modInfo = modList[modPosition];
        if (!modInfo.enabled) continue;
        if (!modInfo.forRelease)
        {
            LOG_INFO("mods: {} is made for another release; left out", modInfo.title);
            continue;
        }
        const ModOffers offers = OffersOfMod(modInfo, discPathIndex);
        size_t usableCount = 0;
        size_t winningCount = 0;
        for (const ReplacementOffer& replacement : offers.replacements)   // L19 and L15 in offer order
        {
            if (!replacement.usable)
            {
                LOG_WARN("mods: {}: ignoring {}, its size is unreadable or over 4 GiB", modInfo.title, Utf8(replacement.ownPath));
                continue;
            }
            ++usableCount;
            contenders[replacement.discPath].push_back(modPosition);   // one entry per offered spelling
            if (!overlay.emplace(replacement.discPath, ModOverride{ replacement.ownPath, replacement.size, modPosition }).second)
                continue;
            ++winningCount;
            LOG_INFO("mods: {} supplies {} ({} bytes)", modInfo.title, replacement.discPath, replacement.size);
        }
        for (const PatchOffer& patch : offers.patches)
            patchQueues[patch.discPath].push_back(FilePatch{ modPosition, patch.ownPath, patch.relativePath });
        const std::string patchCount = offers.patches.empty() ? std::string() : std::format(", {} patch file(s)", offers.patches.size());
        LOG_INFO("mods: {} (content in {}): {} game file(s) offered, {} in use{}", modInfo.title, Utf8(modInfo.root),
                 usableCount, winningCount, patchCount);
        if (!offers.unknownRelativePaths.empty())
            LOG_INFO("mods: {} holds {} file(s) the game never reads: {}", modInfo.title, offers.unknownRelativePaths.size(),
                     SummariseUnknownFiles(offers.unknownRelativePaths));
    }

    // Disc paths several mods replace, in byte order
    for (const auto& [discPath, offeringMods] : contenders)
    {
        if (offeringMods.size() < 2) continue;
        std::vector<std::string> contenderTitles;
        for (size_t position = 1; position < offeringMods.size(); ++position) contenderTitles.push_back(modList[offeringMods[position]].title);
        LOG_WARN("mods: {} comes from several mods; {} is used, not {}", discPath, modList[offeringMods.front()].title,
                 JoinWithCommas(contenderTitles));
    }

    // Patch queues on top of the winning replacement or the installed file
    for (const auto& [discPath, queue] : patchQueues)
    {
        fs::path base;
        const auto replaced = overlay.find(discPath);
        if (replaced != overlay.end()) base = replaced->second.host;
        else if (!installedFilesDir.empty()) base = installedFilesDir / PathFromUtf8(discPath);
        else
        {
            LOG_WARN("mods: patches for {} skipped: the installed game files are not known", discPath);
            continue;
        }
        ModOverride patchedOverride;
        if (PatchFile(modList, discPath, base, queue, patchedOverride)) overlay[discPath] = patchedOverride;
    }

    PruneCache(overlay);
    return overlay;
}

fs::path Mods_LongPath(const fs::path& p)
{
#ifdef _WIN32
    static const std::wstring extendedPrefix = L"\\\\?\\";
    static const std::wstring uncPrefix = L"\\\\?\\UNC\\";
    if (p.native().starts_with(extendedPrefix)) return p;
    std::error_code absoluteError;
    fs::path absolutePath = fs::absolute(p, absoluteError);
    // A failed absolute() leaves nothing usable: carry on with an empty path, which yields the bare prefix.
    if (absoluteError) absolutePath.clear();
    const std::wstring normalisedText = absolutePath.lexically_normal().make_preferred().native();
    if (normalisedText.starts_with(L"\\\\")) return fs::path(uncPrefix + normalisedText.substr(2));
    return fs::path(extendedPrefix + normalisedText);
#else
    return p;
#endif
}

void Mods_SetLoaded(std::vector<ModInfo> mods)
{
    s_loadedMods = std::move(mods);
}

const std::vector<ModInfo>& Mods_Loaded()
{
    return s_loadedMods;
}
