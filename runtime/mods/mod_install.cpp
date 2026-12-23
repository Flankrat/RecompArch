// SPDX-License-Identifier: GPL-3.0-or-later
// Mod installer (see mod_install.h). Rough path of one install: unpack into a private staging
// folder, turn whole-image patches into game files when a converter is given, sort every file,
// refuse what cannot work, then move the parts into modsDir and texturesDir and note them in
// mods/gamebanana.json.
#include "mod_install.h"
#include "mods.h"
#include "patch_apply.h"
#include "../game.h"
#include "../game_folder.h"
#include "../install/file_names.h"
#include "../log.h"
#include "../platform/platform.h"
#include <archive.h>
#include <archive_entry.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <system_error>
#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

namespace
{
using Path = std::filesystem::path;

constexpr uint64_t maximumEntryCount = 100000;
constexpr uint64_t maximumUnpackedBytes = 4ull << 30;
constexpr uint64_t smallPatchSourceLimit = 64ull << 20;
constexpr size_t maximumSafeNameBytes = 100;
constexpr int logLevelInfo = 1;
constexpr int logLevelWarning = 2;
constexpr size_t fstEntrySize = 12;

const char* const acceptedPatchFormats = ".xdelta .bps .ups .ips";
const char* const recordsFileName = "gamebanana.json";
const char* const recordsTemporaryFileName = "gamebanana.json.tmp";
const char* const legacyRecordsFileName = "gamebanana.ini";
const char* const legacyRecordsBackupFileName = "gamebanana.ini.bak";
const char* const stagingFolderName = ".staging";

// lower case, kept sorted
const std::set<std::string> genericFolderNames = {
    "content", "data", "disc", "dvd", "extracted", "files", "game", "install",
    "mod", "mods", "partition", "rene8p", "renj8p", "renp8p", "root",
};
const std::set<std::string> gameIdFolderNames = {
    "ren", "rene", "rene8p", "renj", "renj8p", "renp", "renp8p",
};

// ---- text ----------------------------------------------------------------------------------

std::string LowerCaseAscii(std::string text)
{
    for (char& character : text)
        if (character >= 'A' && character <= 'Z') character = static_cast<char>(character + ('a' - 'A'));
    return text;
}

bool EqualIgnoringCase(const std::string& first, const std::string& second)
{
    return first.size() == second.size() && LowerCaseAscii(first) == LowerCaseAscii(second);
}

bool ContainsIgnoringCase(const std::string& text, const std::string& lowerCasePart)
{
    return LowerCaseAscii(text).find(lowerCasePart) != std::string::npos;
}

bool IsWhitespace(char character)
{
    return character == ' ' || character == '\t' || character == '\r' || character == '\n';
}

std::string TrimWhitespace(const std::string& text)
{
    size_t begin = 0, end = text.size();
    while (begin < end && IsWhitespace(text[begin])) ++begin;
    while (end > begin && IsWhitespace(text[end - 1])) --end;
    return text.substr(begin, end - begin);
}

// Breaks the path apart at every slash; doubled or edge slashes yield no blank entries.
std::vector<std::string> SplitRelativePath(const std::string& relativePath)
{
    std::vector<std::string> components;
    std::string component;
    for (char character : relativePath)
    {
        if (character == '/')
        {
            if (!component.empty()) components.push_back(component);
            component.clear();
        }
        else
            component += character;
    }
    if (!component.empty()) components.push_back(component);
    return components;
}

std::string JoinComponents(const std::vector<std::string>& components, size_t first, size_t last)
{
    std::string joined;
    for (size_t position = first; position < last && position < components.size(); ++position)
    {
        if (position > first) joined += '/';
        joined += components[position];
    }
    return joined;
}

std::string LastComponent(const std::string& relativePath)
{
    const size_t slash = relativePath.rfind('/');
    return slash == std::string::npos ? relativePath : relativePath.substr(slash + 1);
}

// Native separators: under a long-path prefix Windows takes '/' literally.
Path PathFromUtf8(const std::string& text)
{
    return Path(std::u8string(text.begin(), text.end())).make_preferred();
}

// UTF-8 with '/' separators.
std::string Utf8FromPath(const Path& path)
{
    const std::u8string converted = path.generic_u8string();
    return std::string(converted.begin(), converted.end());
}

Path WithoutLongPathPrefix(const Path& path)
{
#ifdef _WIN32
    const std::wstring native = path.native();
    if (native.rfind(L"\\\\?\\UNC\\", 0) == 0) return Path(L"\\\\" + native.substr(8));
    if (native.rfind(L"\\\\?\\", 0) == 0) return Path(native.substr(4));
#endif
    return path;
}

// A path as it appears in messages: native separators, no extended-length prefix.
std::string ShownPath(const Path& path)
{
    const std::u8string converted = WithoutLongPathPrefix(path).u8string();
    return std::string(converted.begin(), converted.end());
}

void WriteLogLine(int level, const std::string& text)
{
    Log_Write(level, "mods: " + text);
}

std::string RecycleBinWording()
{
#ifdef _WIN32
    return "now sitting in the Recycle Bin";
#else
    return "deleted";
#endif
}

// ---- names ---------------------------------------------------------------------------------

std::string ExtensionOf(const std::string& relativePath)
{
    const std::string name = LastComponent(relativePath);
    const size_t dot = name.rfind('.');
    return dot == std::string::npos ? std::string() : LowerCaseAscii(name.substr(dot));
}

std::string WithoutLastExtension(const std::string& name)
{
    const size_t dot = name.rfind('.');
    return dot == std::string::npos ? name : name.substr(0, dot);
}

std::string MakeNameSafe(const std::string& text)
{
    static const std::string forbiddenCharacters = "<>:\"/\\|?*";
    std::string name = text;
    for (char& character : name)
    {
        const unsigned char byte = static_cast<unsigned char>(character);
        if (byte < 0x20 || byte == 0x7F || forbiddenCharacters.find(character) != std::string::npos)
            character = '_';
    }
    name = TrimWhitespace(name);
    while (!name.empty() && (name.back() == '.' || name.back() == ' ')) name.pop_back();
    if (name.empty() || name.front() == '.') name.insert(0, "mod");
    if (name.size() > maximumSafeNameBytes)
    {
        size_t cut = maximumSafeNameBytes;
        // step back while the byte after the cut continues a UTF-8 sequence
        while (cut > 0 && (static_cast<unsigned char>(name[cut]) & 0xC0) == 0x80) --cut;
        name.resize(cut);
    }
    if (FileName_IsDevice(name))
    {
        const size_t dot = name.find('.');
        name.insert(dot == std::string::npos ? name.size() : dot, "_");
    }
    return name;
}

std::string SingleLineText(const std::string& text)
{
    std::string line = text;
    for (char& character : line)
    {
        const unsigned char byte = static_cast<unsigned char>(character);
        if (byte < 0x20 || byte == 0x7F) character = ' ';
    }
    return TrimWhitespace(line);
}

bool IsGenericFolderName(const std::string& name)
{
    return genericFolderNames.count(LowerCaseAscii(name)) != 0;
}

bool IsGameIdFolderName(const std::string& name)
{
    return gameIdFolderNames.count(LowerCaseAscii(name)) != 0;
}

// depth 1: a folder of modsDir; depth 2: "<ID folder>/<pack>" of texturesDir.
bool IsAcceptedRecordFolder(const std::string& text, size_t depth)
{
    if (text.find('\\') != std::string::npos) return false;
    std::vector<std::string> components(1);
    for (char character : text)
    {
        if (character == '/')
            components.emplace_back();
        else
            components.back() += character;
    }
    if (components.size() != depth) return false;
    for (const std::string& component : components)
    {
        if (component.empty() || component == "." || component == "..") return false;
        if (component.find(':') != std::string::npos) return false;
        if (MakeNameSafe(component) != component) return false;
    }
    return true;
}

std::string LabelOf(const Path& archivePath, const InstallSource& source)
{
    if (!source.name.empty()) return source.name;
    return Utf8FromPath(archivePath.filename().stem());
}

// ---- taking folders away, moving -----------------------------------------------------------

// Absolute, normalised, no long-path prefix, no trailing separator.
Path ComparablePath(const Path& path)
{
    std::error_code failureCode;
    Path comparable = std::filesystem::absolute(WithoutLongPathPrefix(path), failureCode).lexically_normal();
    if (!comparable.has_filename() && comparable.has_relative_path()) comparable = comparable.parent_path();
    return comparable;
}

bool IsStrictlyBelow(const Path& folder, const Path& root)
{
    const Path relative = ComparablePath(folder).lexically_relative(ComparablePath(root));
    if (relative.empty() || relative == Path(".")) return false;
    return *relative.begin() != Path("..");
}

#ifdef _WIN32
bool SendToRecycleBin(const Path& folder)
{
    // the shell wants a plain path in a list ended by two NULs
    std::wstring folderList = WithoutLongPathPrefix(folder).make_preferred().wstring();
    folderList.push_back(L'\0');
    SHFILEOPSTRUCTW operation{};
    operation.wFunc = FO_DELETE;
    operation.pFrom = folderList.c_str();
    operation.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
    const int shellStatus = SHFileOperationW(&operation);
    return shellStatus == 0 && !operation.fAnyOperationsAborted;
}
#endif

bool DeleteOrRecycle(const Path& folder, const Path& root, bool recycle)
{
    if (!IsStrictlyBelow(folder, root))
    {
        WriteLogLine(logLevelWarning, std::format("will not delete {}: it is not inside {}", ShownPath(folder),
                                                  ShownPath(root)));
        return false;
    }
    std::error_code failureCode;
    if (!std::filesystem::exists(folder, failureCode)) return true;
#ifdef _WIN32
    if (recycle && SendToRecycleBin(folder) && !std::filesystem::exists(folder, failureCode)) return true;
#else
    (void)recycle;
#endif
    std::filesystem::remove_all(folder, failureCode);
    return !std::filesystem::exists(folder, failureCode);
}

// Rename when possible, else copy over whatever is there; after such a copy the source is
// dropped unless the caller asks to leave it in staging (texture files do).
std::error_code MoveItem(const Path& source, const Path& destination, bool keepSourceAfterCopy = false)
{
    std::error_code failureCode;
    std::filesystem::rename(source, destination, failureCode);
    if (!failureCode) return {};
    failureCode.clear();
    std::filesystem::copy(source, destination,
                          std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing,
                          failureCode);
    if (failureCode || keepSourceAfterCopy) return failureCode;
    std::error_code ignoredFailure;
    std::filesystem::remove_all(source, ignoredFailure);
    return {};
}

std::string ReadFileText(const Path& file)
{
    std::ifstream stream(file, std::ios::binary);
    if (!stream) return {};
    return std::string(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
}

// ---- install records -----------------------------------------------------------------------

uint64_t UnsignedFromJson(const nlohmann::json& value)
{
    if (value.is_number_unsigned()) return value.get<uint64_t>();
    if (value.is_number_integer() && value.get<int64_t>() > 0) return static_cast<uint64_t>(value.get<int64_t>());
    return 0;
}

int64_t SignedFromJson(const nlohmann::json& value)
{
    return value.is_number_integer() ? value.get<int64_t>() : 0;
}

std::string TextFromJson(const nlohmann::json& value)
{
    return value.is_string() ? value.get<std::string>() : std::string();
}

std::string JsonForLog(const nlohmann::json& value)
{
    return value.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

// Fills one folder list of a record, skipping what fails the folder check.
void ReadRecordFolders(const nlohmann::json& element, const char* key, size_t depth, const std::string& shownFile,
                       uint64_t modId, std::vector<std::string>& folders)
{
    const auto found = element.find(key);
    if (found == element.end()) return;
    if (!found->is_array())
    {
        WriteLogLine(logLevelWarning, std::format("{}: mod {}: \"{}\" is not a list, ignored: {}", shownFile, modId, key,
                                                  JsonForLog(*found)));
        return;
    }
    for (const nlohmann::json& folderValue : *found)
    {
        if (folderValue.is_string() && IsAcceptedRecordFolder(folderValue.get<std::string>(), depth))
            folders.push_back(folderValue.get<std::string>());
        else
            WriteLogLine(logLevelWarning, std::format("{}: mod {}: \"{}\" entry ignored: {}", shownFile, modId, key,
                                                      JsonForLog(folderValue)));
    }
}

void LoadRecordsFromJson(const Path& recordsFile, std::vector<InstalledMod>& records)
{
    const std::string shownFile = ShownPath(recordsFile);
    const nlohmann::json document = nlohmann::json::parse(ReadFileText(recordsFile), nullptr, false);
    if (document.is_discarded() || !document.is_object() || !document.contains("records") ||
        !document["records"].is_array())
    {
        WriteLogLine(logLevelWarning, std::format("{} cannot be read as install records; ignoring it", shownFile));
        return;
    }
    for (const nlohmann::json& element : document["records"])
    {
        uint64_t modId = 0;
        if (element.is_object() && element.contains("id") && element["id"].is_number_integer())
            modId = UnsignedFromJson(element["id"]);
        if (modId == 0)
        {
            WriteLogLine(logLevelWarning,
                         std::format("{}: \"records\" entry without a usable id ignored: {}", shownFile, JsonForLog(element)));
            continue;
        }
        InstalledMod record;
        record.modId = modId;
        if (element.contains("file")) record.fileId = UnsignedFromJson(element["file"]);
        if (element.contains("name")) record.name = TextFromJson(element["name"]);
        if (element.contains("file_name")) record.fileName = TextFromJson(element["file_name"]);
        if (element.contains("version")) record.version = TextFromJson(element["version"]);
        if (element.contains("date")) record.date = TextFromJson(element["date"]);
        if (element.contains("file_added")) record.fileAdded = SignedFromJson(element["file_added"]);
        ReadRecordFolders(element, "mods", 1, shownFile, modId, record.mods);
        ReadRecordFolders(element, "textures", 2, shownFile, modId, record.textures);
        records.push_back(std::move(record));
    }
}

nlohmann::json RecordToJson(const InstalledMod& record)
{
    nlohmann::json modFolderList = nlohmann::json::array(), textureFolderList = nlohmann::json::array();
    for (const std::string& folder : record.mods)
        if (IsAcceptedRecordFolder(folder, 1)) modFolderList.push_back(folder);
    for (const std::string& folder : record.textures)
        if (IsAcceptedRecordFolder(folder, 2)) textureFolderList.push_back(folder);
    nlohmann::json element = nlohmann::json::object();
    element["id"] = record.modId;
    element["file"] = record.fileId;
    element["name"] = record.name;
    element["file_name"] = record.fileName;
    element["version"] = record.version;
    element["file_added"] = record.fileAdded;
    element["date"] = record.date;
    element["mods"] = std::move(modFolderList);
    element["textures"] = std::move(textureFolderList);
    return element;
}

bool StoreRecordsFile(const Path& recordsFolder, const std::vector<InstalledMod>& records)
{
    nlohmann::json recordList = nlohmann::json::array();
    for (const InstalledMod& record : records) recordList.push_back(RecordToJson(record));
    nlohmann::json document = nlohmann::json::object();
    document["comment"] = "Mods installed from GameBanana and the folders each one made; the Mods tab uses this "
                          "to update or remove them.";
    document["records"] = std::move(recordList);
    const std::string text = document.dump(2, ' ', false, nlohmann::json::error_handler_t::replace) + "\n";

    std::error_code failureCode;
    std::filesystem::create_directories(recordsFolder, failureCode);
    const Path temporaryFile = recordsFolder / recordsTemporaryFileName;
    {
        std::ofstream stream(temporaryFile, std::ios::binary | std::ios::trunc);
        if (!stream) return false;
        stream.write(text.data(), static_cast<std::streamsize>(text.size()));
        stream.close();
        if (stream.fail()) return false;
    }
    failureCode.clear();
    std::filesystem::rename(temporaryFile, recordsFolder / recordsFileName, failureCode);
    return !failureCode;
}

void LoadRecordsFromLegacyIni(const Path& recordsFolder, std::vector<InstalledMod>& records)
{
    const std::string fileText = ReadFileText(recordsFolder / legacyRecordsFileName);
    std::optional<size_t> currentRecord;
    size_t lineStart = 0;
    while (lineStart <= fileText.size())
    {
        size_t lineEnd = fileText.find('\n', lineStart);
        if (lineEnd == std::string::npos) lineEnd = fileText.size();
        const std::string lineText = TrimWhitespace(fileText.substr(lineStart, lineEnd - lineStart));
        lineStart = lineEnd + 1;
        if (lineText.empty() || lineText[0] == ';' || lineText[0] == '#') continue;
        if (lineText[0] == '[')
        {
            const uint64_t modId = std::strtoull(lineText.c_str() + 1, nullptr, 10);
            if (modId != 0)
            {
                records.emplace_back();
                records.back().modId = modId;
                currentRecord = records.size() - 1;
            }
            continue;
        }
        const size_t equalsSign = lineText.find('=');
        if (!currentRecord || equalsSign == std::string::npos) continue;
        const std::string keyText = LowerCaseAscii(TrimWhitespace(lineText.substr(0, equalsSign)));
        const std::string valueText = TrimWhitespace(lineText.substr(equalsSign + 1));
        InstalledMod& record = records[*currentRecord];
        if (keyText == "name") record.name = valueText;
        else if (keyText == "file") record.fileId = std::strtoull(valueText.c_str(), nullptr, 10);
        else if (keyText == "file_name") record.fileName = valueText;
        else if (keyText == "version") record.version = valueText;
        else if (keyText == "file_added") record.fileAdded = std::atoll(valueText.c_str());
        else if (keyText == "date") record.date = valueText;
        else if (keyText == "mod" || keyText == "texture")
        {
            const bool isModFolder = keyText == "mod";
            if (IsAcceptedRecordFolder(valueText, isModFolder ? 1 : 2))
                (isModFolder ? record.mods : record.textures).push_back(valueText);
            else
                WriteLogLine(logLevelWarning, std::format("old install list: dropped {} = {}", keyText, valueText));
        }
    }
    if (StoreRecordsFile(recordsFolder, records))
    {
        std::error_code failureCode;
        std::filesystem::rename(recordsFolder / legacyRecordsFileName, recordsFolder / legacyRecordsBackupFileName,
                                failureCode);
        WriteLogLine(logLevelInfo, std::format("old install list converted to {} ({} records)", recordsFileName,
                                               records.size()));
    }
}

// recordsFolder is modsDir in its long-path form.
std::vector<InstalledMod> ReadRecords(const Path& recordsFolder)
{
    std::vector<InstalledMod> records;
    std::error_code failureCode;
    if (std::filesystem::exists(recordsFolder / recordsFileName, failureCode))
        LoadRecordsFromJson(recordsFolder / recordsFileName, records);
    else if (std::filesystem::exists(recordsFolder / legacyRecordsFileName, failureCode))
        LoadRecordsFromLegacyIni(recordsFolder, records);
    return records;
}

std::string TodayAsDate()
{
    const std::time_t now = std::time(nullptr);
    std::tm localParts{};
    localtime_s(&localParts, &now);
    return std::format("{:04}-{:02}-{:02}", localParts.tm_year + 1900, localParts.tm_mon + 1, localParts.tm_mday);
}

// ---- the disc set --------------------------------------------------------------------------

class DiscSet
{
public:
    explicit DiscSet(const std::vector<std::string>& discFiles)
    {
        for (const std::string& discFile : discFiles) lowerCasePaths.insert(LowerCaseAscii(discFile));
    }

    bool Contains(const std::string& relativePath) const
    {
        return lowerCasePaths.count(LowerCaseAscii(relativePath)) != 0;
    }

    // Start indices are tried front to back, so the first hit gives the longest matching
    // tail; if nothing matches, the answer is one past the last component.
    size_t LongestTailStart(const std::vector<std::string>& components) const
    {
        for (size_t tailStart = 0; tailStart < components.size(); ++tailStart)
            if (Contains(JoinComponents(components, tailStart, components.size()))) return tailStart;
        return components.size();
    }

private:
    std::set<std::string> lowerCasePaths;
};

// ---- unpacking -----------------------------------------------------------------------------

// Owns one libarchive reader.
class ArchiveReader
{
public:
    ArchiveReader() : handle(archive_read_new()) {}
    ~ArchiveReader()
    {
        if (handle) archive_read_free(handle);
    }
    ArchiveReader(const ArchiveReader&) = delete;
    ArchiveReader& operator=(const ArchiveReader&) = delete;

    std::string ErrorText() const
    {
        const char* text = handle ? archive_error_string(handle) : nullptr;
        return text ? std::string(text) : std::string();
    }

    struct archive* handle;
};

// The entry's path as the archive has it; "" when libarchive can't make text of it: the archive says
// the name is UTF-8 and it isn't. (A name in an encoding the archive doesn't state does arrive.)
std::string EntryPathText(struct archive_entry* entry)
{
#ifdef _WIN32
    if (const wchar_t* widePath = archive_entry_pathname_w(entry))
    {
        try
        {
            const std::u8string converted = Path(widePath).u8string();
            return std::string(converted.begin(), converted.end());
        }
        catch (const std::exception&)
        {
            // not convertible: fall back to the narrow forms
        }
    }
#endif
    if (const char* utf8Path = archive_entry_pathname_utf8(entry)) return utf8Path;
    if (const char* rawPath = archive_entry_pathname(entry)) return rawPath;
    return {};
}

// The entry's path made relative and safe; false when the entry is to be skipped.
bool CleanEntryPath(const std::string& entryPath, std::string& relativePath)
{
    std::vector<std::string> components;
    std::string component;
    auto finishComponent = [&]() {
        if (!component.empty() && component != ".") components.push_back(component);
        component.clear();
    };
    for (char character : entryPath)
    {
        if (character == '/' || character == '\\')
            finishComponent();
        else
            component += character;
    }
    finishComponent();
    for (const std::string& piece : components)
        if (piece == ".." || piece.find(':') != std::string::npos) return false;
    for (std::string& piece : components) piece = MakeNameSafe(piece);
    relativePath = JoinComponents(components, 0, components.size());
    return !relativePath.empty();
}

// Regular files below the staging folder, as sorted relative paths.
std::vector<std::string> ListUnpackedFiles(const Path& stagingFolder)
{
    std::vector<std::string> unpackedFiles;
    std::error_code failureCode;
    for (std::filesystem::recursive_directory_iterator walker(stagingFolder, failureCode), finish;
         !failureCode && walker != finish; walker.increment(failureCode))
    {
        std::error_code kindFailure;
        if (walker->is_regular_file(kindFailure))
            unpackedFiles.push_back(Utf8FromPath(walker->path().lexically_relative(stagingFolder)));
    }
    std::sort(unpackedFiles.begin(), unpackedFiles.end());
    return unpackedFiles;
}

// ---- patches -------------------------------------------------------------------------------

std::vector<std::string> PatchTargetComponents(const std::string& relativePath)
{
    return SplitRelativePath(Patch_TargetName(relativePath));
}

// A BPS/UPS patch whose source is under the small-patch limit (one game file, not a disc).
bool IsSmallPatch(const Path& file)
{
    std::ifstream stream(file, std::ios::binary);
    char header[16] = {};
    stream.read(header, sizeof(header));
    const std::streamsize headerLength = stream.gcount();
    if (headerLength < 4) return false;
    if (std::memcmp(header, "BPS1", 4) != 0 && std::memcmp(header, "UPS1", 4) != 0) return false;
    uint64_t sourceSize = 0, multiplier = 1;
    for (std::streamsize position = 4; position < headerLength; ++position)
    {
        const unsigned char byte = static_cast<unsigned char>(header[position]);
        sourceSize += (byte & 0x7Fu) * multiplier;
        if (byte & 0x80u) return sourceSize < smallPatchSourceLimit;
        if (sourceSize >= smallPatchSourceLimit) return false;   // only grows from here
        multiplier <<= 7;
        sourceSize += multiplier;
    }
    return false;
}

// ---- sorting -------------------------------------------------------------------------------

struct ContentClassification
{
    std::map<std::string, size_t> mirrorRootCounts;
    std::string firstUnusableFile, firstCodePart, firstCheatCodesFile, firstDolphinSettingsFile;
    bool hasRiivolutionFile = false;
    std::map<std::string, std::string> texturePackIdFolders;   // pack folder -> ID folder
};

std::string CodePartRoot(const std::vector<std::string>& components)
{
    for (size_t position = 0; position + 1 < components.size(); ++position)
    {
        const std::string folderName = LowerCaseAscii(components[position]);
        if (folderName == "hooks" || folderName == "patches" || folderName == "sys")
            return JoinComponents(components, 0, position);
    }
    return JoinComponents(components, 0, components.empty() ? 0 : components.size() - 1);
}

std::string PatchMirrorRoot(const std::vector<std::string>& targetComponents, size_t tailStart)
{
    size_t rootEnd = tailStart;
    if (rootEnd > 0 && EqualIgnoringCase(targetComponents[rootEnd - 1], "patches")) --rootEnd;
    return JoinComponents(targetComponents, 0, rootEnd);
}

void TexturePackOf(const std::vector<std::string>& components, std::string& packFolder, std::string& idFolder)
{
    for (size_t position = components.size() - 1; position-- > 0;)
    {
        if (IsGameIdFolderName(components[position]))
        {
            packFolder = JoinComponents(components, 0, position + 1);
            idFolder = components[position];
            return;
        }
    }
    packFolder = components.size() > 1 ? components.front() : std::string();
    idFolder.clear();
}

struct MirrorRoot
{
    std::string rootPath;
    size_t fileCount = 0;
};

std::vector<MirrorRoot> OrderMirrorRoots(const std::map<std::string, size_t>& mirrorRootCounts)
{
    // Single sweep over the roots as found: a trailing "files" is stripped once, and whatever a
    // root lands on is never stripped again in this sweep.
    std::map<std::string, size_t> merged;
    for (const auto& [foundPath, foundCount] : mirrorRootCounts)
    {
        const std::vector<std::string> components = SplitRelativePath(foundPath);
        const bool endsInFiles = !components.empty() && EqualIgnoringCase(components.back(), "files");
        const std::string landingPath = endsInFiles ? JoinComponents(components, 0, components.size() - 1) : foundPath;
        merged[landingPath] += foundCount;
    }
    std::vector<MirrorRoot> remaining;
    for (const auto& [rootPath, fileCount] : merged)
    {
        bool covered = false;
        for (const auto& [otherPath, otherCount] : merged)
        {
            if (otherPath == rootPath || otherCount < fileCount) continue;
            if (otherPath.empty() || rootPath.rfind(otherPath + "/", 0) == 0) covered = true;
        }
        if (!covered) remaining.push_back({ rootPath, fileCount });
    }
    std::stable_sort(remaining.begin(), remaining.end(),
                     [](const MirrorRoot& first, const MirrorRoot& second) { return first.fileCount > second.fileCount; });
    return remaining;
}

std::string NumberedName(const std::string& base, unsigned suffixNumber)
{
    return std::format("{} ({})", base, suffixNumber);
}

void WriteGeneratedModIni(const Path& file, const std::string& nameValue, const InstallSource& source)
{
    std::string text = "[Mod]\nname = " + SingleLineText(nameValue) + "\n";
    if (!source.author.empty()) text += "author = " + SingleLineText(source.author) + "\n";
    if (!source.version.empty()) text += "version = " + SingleLineText(source.version) + "\n";
    std::ofstream stream(file, std::ios::binary | std::ios::trunc);
    stream.write(text.data(), static_cast<std::streamsize>(text.size()));
}

// Removes this install's staging folder when the install returns, then tries to take away .staging
// itself. That last step only touches a real folder (and remove() only succeeds on an empty one, so
// other installs' folders inside it survive). A symlink or junction that leads to a folder is left
// alone without a word: installs unpack through it as into a folder. Anything installs cannot use
// (a plain file, a link to something that is not a folder, a link whose target is gone) is also left
// exactly as it is, with one warning in the log that says which of these it is.
class StagingFolderGuard
{
public:
    explicit StagingFolderGuard(Path folder) : stagingFolder(std::move(folder)) {}
    ~StagingFolderGuard()
    {
        std::error_code ignoredFailure;
        std::filesystem::remove_all(stagingFolder, ignoredFailure);
        const Path stagingParent = stagingFolder.parent_path();
        std::error_code statusFailure;
        const std::filesystem::file_status ownStatus = std::filesystem::symlink_status(stagingParent, statusFailure);
        if (statusFailure || !std::filesystem::exists(ownStatus)) return;
        if (std::filesystem::is_directory(ownStatus))
        {
            std::filesystem::remove(stagingParent, ignoredFailure);
            return;
        }
        // Not a folder itself. Anything but a plain file may be a link (a junction counts): follow it
        // once to see where it leads. A target whose type cannot be read is left without a warning,
        // as above.
        std::string whatItIs = "a file, not a folder";
        if (!std::filesystem::is_regular_file(ownStatus))
        {
            std::error_code targetFailure;
            const std::filesystem::file_status targetStatus = std::filesystem::status(stagingParent, targetFailure);
            if (std::filesystem::is_directory(targetStatus)) return;   // usable: installs work through it
            if (targetStatus.type() == std::filesystem::file_type::not_found)
                whatItIs = "a link whose target is missing";
            else if (targetFailure)
                return;
            else if (std::filesystem::is_symlink(ownStatus))
                whatItIs = "a link to something that is not a folder";
            else
                whatItIs = "not a folder";
        }
        WriteLogLine(logLevelWarning,
                     std::format("{} is {}, so installs cannot unpack there; it was left in place (move it away "
                                 "or replace it with a folder)",
                                 ShownPath(stagingParent), whatItIs));
    }
    StagingFolderGuard(const StagingFolderGuard&) = delete;
    StagingFolderGuard& operator=(const StagingFolderGuard&) = delete;

private:
    Path stagingFolder;
};

// ---- one install ---------------------------------------------------------------------------

class InstallInProgress
{
public:
    InstallInProgress(const Path& archivePath, const InstallSource& source, const InstallTargets& targets,
                      std::atomic<bool>* cancelFlag)
        : archivePath(archivePath), source(source), targets(targets), cancelFlag(cancelFlag),
          label(LabelOf(archivePath, source)), discSet(targets.discFiles)
    {
    }

    InstallResult Run();

private:
    bool Fail(const std::string& message);
    bool FailUnpack(const std::string& message);
    bool UnpackArchive();
    bool WriteEntryData(ArchiveReader& reader, const std::string& relativePath, const Path& destination,
                        uint64_t& totalBytes);
    std::vector<std::string> FindWholeImagePatches() const;
    bool ConvertWholeImagePatches();
    void ClassifyContent();
    bool ApplyRefusalsAndNotes();
    std::string ChooseModFolderName(size_t rootIndex, const MirrorRoot& mirrorRoot,
                                    const std::vector<std::string>& usedNames) const;
    bool PlaceModFolder(size_t rootIndex, const MirrorRoot& mirrorRoot, size_t rootTotal,
                        std::vector<std::string>& usedNames);
    bool PlaceTexturePacks();
    void SaveInstallRecord();

    const Path& archivePath;
    const InstallSource& source;
    const InstallTargets& targets;
    std::atomic<bool>* cancelFlag;
    const std::string label;
    const DiscSet discSet;
    Path longModsDir, longTexturesDir, stagingFolder;
    std::vector<std::string> unpackedFiles;
    uint64_t unreadableNameCount = 0;   // entries left out because their name can't be read
    ContentClassification classification;
    std::vector<InstalledMod> existingRecords;
    std::optional<InstalledMod> previousInstall;
    InstallResult result;
};

bool InstallInProgress::Fail(const std::string& message)
{
    result.ok = false;
    result.message = message;
    return false;
}

bool InstallInProgress::FailUnpack(const std::string& message)
{
    WriteLogLine(logLevelWarning, message);
    return Fail(message);
}

bool InstallInProgress::UnpackArchive()
{
    ArchiveReader reader;
    archive_read_support_format_7zip(reader.handle);
    archive_read_support_format_rar(reader.handle);
    archive_read_support_format_rar5(reader.handle);
    archive_read_support_format_zip(reader.handle);
#ifdef _WIN32
    const int openStatus = archive_read_open_filename_w(reader.handle, archivePath.c_str(), 1 << 16);
#else
    const int openStatus = archive_read_open_filename(reader.handle, archivePath.c_str(), 1 << 16);
#endif
    if (openStatus != ARCHIVE_OK)
    {
        const std::string reason = reader.ErrorText();
        return FailUnpack(std::format("{} could not be opened as a mod archive{}", label,
                                      reason.empty() ? std::string() : ": " + reason));
    }

    uint64_t entryCount = 0, totalBytes = 0;
    while (true)
    {
        if (cancelFlag && cancelFlag->load()) return FailUnpack(std::format("Install of {} cancelled.", label));
        struct archive_entry* entry = nullptr;
        const int headerStatus = archive_read_next_header(reader.handle, &entry);
        if (headerStatus == ARCHIVE_EOF) break;
        if (headerStatus != ARCHIVE_OK && headerStatus != ARCHIVE_WARN)
            return FailUnpack(std::format("{}: the archive could not be read to the end: {}", label, reader.ErrorText()));
        if (++entryCount > maximumEntryCount)
            return FailUnpack(std::format("{} has more than {} entries, too many to unpack.", label, maximumEntryCount));
        if (archive_entry_is_encrypted(entry))
            return FailUnpack(std::format("{} is password-protected (encrypted); it cannot be unpacked.", label));

        std::string relativePath;
        const std::string entryPath = EntryPathText(entry);
        if (entryPath.empty())
        {
            // It can't be written without a name; ApplyRefusalsAndNotes tells the player.
            ++unreadableNameCount;
            WriteLogLine(logLevelWarning, std::format("{}: entry {} left out, its name can't be read", label, entryCount));
            continue;
        }
        if (!CleanEntryPath(entryPath, relativePath)) continue;
        if (archive_entry_hardlink(entry))
        {
            // Hard links are never materialised; say which one was left out.
            WriteLogLine(logLevelWarning, std::format("{}: hard link {} left out (not unpacked)", label,
                                                      EntryPathText(entry)));
            continue;
        }
        if (archive_entry_symlink(entry)) continue;
        const Path destination = stagingFolder / PathFromUtf8(relativePath);
        const auto entryKind = archive_entry_filetype(entry);
        if (entryKind == AE_IFDIR)
        {
            std::error_code ignoredFailure;
            std::filesystem::create_directories(destination, ignoredFailure);
            continue;
        }
        if (entryKind != AE_IFREG) continue;
        if (!WriteEntryData(reader, relativePath, destination, totalBytes)) return false;
    }
    return true;
}

bool InstallInProgress::WriteEntryData(ArchiveReader& reader, const std::string& relativePath, const Path& destination,
                                       uint64_t& totalBytes)
{
    std::error_code ignoredFailure;
    std::filesystem::create_directories(destination.parent_path(), ignoredFailure);
    std::ofstream stream(destination, std::ios::binary | std::ios::trunc);
    const std::string writeFailure = std::format("{}: {} could not be written.", label, ShownPath(destination));
    if (!stream) return FailUnpack(writeFailure);
    std::vector<char> chunk(1 << 16);
    while (true)
    {
        const la_ssize_t bytesRead = archive_read_data(reader.handle, chunk.data(), chunk.size());
        if (bytesRead == 0) break;
        if (bytesRead < 0)
            return FailUnpack(std::format("{}: reading {} from the archive failed: {}", label, relativePath,
                                          reader.ErrorText()));
        if (totalBytes + static_cast<uint64_t>(bytesRead) > maximumUnpackedBytes)
            return FailUnpack(std::format("{} unpacks to more than 4 GB; that is over the limit.", label));
        totalBytes += static_cast<uint64_t>(bytesRead);
        stream.write(chunk.data(), static_cast<std::streamsize>(bytesRead));
        if (!stream) return FailUnpack(writeFailure);
    }
    stream.close();
    if (stream.fail()) return FailUnpack(writeFailure);
    return true;
}

std::vector<std::string> InstallInProgress::FindWholeImagePatches() const
{
    std::vector<std::string> wholeImagePatches;
    for (const std::string& relativePath : unpackedFiles)
    {
        const std::vector<std::string> targetComponents = PatchTargetComponents(relativePath);
        if (targetComponents.empty()) continue;
        if (discSet.LongestTailStart(targetComponents) < targetComponents.size()) continue;
        if (EqualIgnoringCase(targetComponents.back(), "main.dol")) continue;
        if (IsSmallPatch(stagingFolder / PathFromUtf8(relativePath))) continue;
        wholeImagePatches.push_back(relativePath);
    }
    return wholeImagePatches;
}

bool InstallInProgress::ConvertWholeImagePatches()
{
    const std::vector<std::string> wholeImagePatches = FindWholeImagePatches();
    if (wholeImagePatches.empty() || !targets.imagePatch) return true;
    const std::string firstPatchName = LastComponent(wholeImagePatches.front());
    if (targets.discImage.empty())
    {
        result.needsImage = true;
        return Fail(std::format("{} patches the whole disc image ({}); pick your disc image to install it.", label,
                                firstPatchName));
    }

    std::vector<ImagePatchJob> jobs;
    for (const std::string& relativePath : wholeImagePatches)
    {
        const std::vector<std::string> components = SplitRelativePath(relativePath);
        size_t folderEnd = components.size() - 1;
        if (folderEnd > 0 && EqualIgnoringCase(components[folderEnd - 1], "patches")) --folderEnd;
        Path outputFolder = stagingFolder;
        if (folderEnd > 0) outputFolder /= PathFromUtf8(JoinComponents(components, 0, folderEnd));
        if (wholeImagePatches.size() > 1)
            outputFolder /= PathFromUtf8(MakeNameSafe(WithoutLastExtension(LastComponent(Patch_TargetName(relativePath)))));
        jobs.push_back(ImagePatchJob{ stagingFolder / PathFromUtf8(relativePath), outputFolder });
    }
    const ImagePatchResult conversion = targets.imagePatch(jobs, cancelFlag, targets.status);
    for (const ImagePatchJob& job : jobs)
    {
        std::error_code ignoredFailure;
        std::filesystem::remove(job.patch, ignoredFailure);
    }

    auto whyText = [&](size_t jobIndex) {
        return jobIndex < conversion.why.size() && !conversion.why[jobIndex].empty() ? conversion.why[jobIndex]
                                                                                     : std::string("?");
    };
    size_t appliedCount = 0;
    for (size_t jobIndex = 0; jobIndex < jobs.size(); ++jobIndex)
        if (jobIndex < conversion.why.size() && conversion.why[jobIndex].empty()) ++appliedCount;

    if (appliedCount == 0)
    {
        result.notes.clear();
        if (!conversion.note.empty()) result.notes.push_back(conversion.note);
        WriteLogLine(logLevelWarning, std::format("{} not installed: disc image patch {} unusable ({})", label,
                                                  firstPatchName, whyText(0)));
        return Fail(std::format("{}: the disc image patch {} could not be used: {}", label, firstPatchName, whyText(0)));
    }
    for (size_t jobIndex = 0; jobIndex < jobs.size(); ++jobIndex)
    {
        if (jobIndex < conversion.why.size() && conversion.why[jobIndex].empty()) continue;
        result.notes.push_back(std::format("{} was left out: {}", LastComponent(wholeImagePatches[jobIndex]),
                                           whyText(jobIndex)));
    }
    if (!conversion.note.empty()) result.notes.push_back(conversion.note);
    result.notes.push_back(std::format("The mod's game files were made from the disc image patch {}.", firstPatchName));
    unpackedFiles = ListUnpackedFiles(stagingFolder);
    WriteLogLine(logLevelInfo, std::format("{}: {} disc image patches applied, {} files to sort", label, appliedCount,
                                           unpackedFiles.size()));
    return true;
}

void InstallInProgress::ClassifyContent()
{
    auto noteFirst = [](std::string& firstFile, const std::string& relativePath) {
        if (firstFile.empty()) firstFile = LastComponent(relativePath);
    };
    for (const std::string& relativePath : unpackedFiles)
    {
        const std::vector<std::string> components = SplitRelativePath(relativePath);
        if (components.empty()) continue;
        const std::string name = LowerCaseAscii(components.back());
        const std::string extension = ExtensionOf(relativePath);
        const Path stagedFile = stagingFolder / PathFromUtf8(relativePath);

        const std::vector<std::string> targetComponents = PatchTargetComponents(relativePath);
        if (!targetComponents.empty())
        {
            const size_t tailStart = discSet.LongestTailStart(targetComponents);
            if (tailStart < targetComponents.size())
                ++classification.mirrorRootCounts[PatchMirrorRoot(targetComponents, tailStart)];
            else if (EqualIgnoringCase(targetComponents.back(), "main.dol") || IsSmallPatch(stagedFile))
            {
                noteFirst(classification.firstCodePart, relativePath);
                ++classification.mirrorRootCounts[CodePartRoot(components)];
            }
            else
                noteFirst(classification.firstUnusableFile, relativePath);
            continue;
        }
        const bool insideHooks = components.size() > 1 && EqualIgnoringCase(components[components.size() - 2], "hooks");
        if (name == "main.dol" || (extension == ".cpp" && insideHooks))
        {
            noteFirst(classification.firstCodePart, relativePath);
            ++classification.mirrorRootCounts[CodePartRoot(components)];
            continue;
        }
        if (extension == ".dol" || extension == ".elf" || extension == ".ppf")
        {
            noteFirst(classification.firstUnusableFile, relativePath);
            continue;
        }
        if (extension == ".gct")
        {
            noteFirst(classification.firstCheatCodesFile, relativePath);
            continue;
        }
        if (extension == ".xml" && ContainsIgnoringCase(relativePath, "riivolution"))
        {
            classification.hasRiivolutionFile = true;
            continue;
        }
        if (extension == ".ini" && name != "mod.ini")
        {
            const std::string fileText = LowerCaseAscii(ReadFileText(stagedFile));
            auto mentions = [&](const char* part) { return fileText.find(part) != std::string::npos; };
            if (mentions("[gecko") || mentions("[actionreplay") || mentions("[onframe"))
                noteFirst(classification.firstCheatCodesFile, relativePath);
            else if (IsGameIdFolderName(WithoutLastExtension(components.back())) || mentions("[profile]") ||
                     mentions("[video_") || mentions("[core]") || mentions("[wiimote") || mentions("[gcpad"))
                noteFirst(classification.firstDolphinSettingsFile, relativePath);
        }
        if ((extension == ".png" || extension == ".dds") && name.rfind("tex1_", 0) == 0)
        {
            std::string packFolder, idFolder;
            TexturePackOf(components, packFolder, idFolder);
            classification.texturePackIdFolders.emplace(packFolder, idFolder);
            continue;
        }
        const size_t tailStart = discSet.LongestTailStart(components);
        if (tailStart < components.size()) ++classification.mirrorRootCounts[JoinComponents(components, 0, tailStart)];
    }
}

bool InstallInProgress::ApplyRefusalsAndNotes()
{
    if (unreadableNameCount > 0)
        result.notes.push_back(std::format("{} of the archive's files left out: their names are damaged or in an unknown "
                                           "encoding. The mod may be incomplete.",
                                           unreadableNameCount));
    if (!classification.firstUnusableFile.empty())
    {
        WriteLogLine(logLevelWarning, std::format("{} not installed: {} cannot be used", label,
                                                  classification.firstUnusableFile));
        return Fail(std::format("{} is not a mod this game can use: {} is not a game file or a patch for one "
                                "(patches: {}, named after the file they change).",
                                label, classification.firstUnusableFile, acceptedPatchFormats));
    }
    if (!classification.firstCodePart.empty())
        result.notes.push_back(std::format("{} changes the game's code: it takes effect only after a rebuild, started "
                                           "from the Mods tab (Rebuild with code mods) or with "
                                           "tools/build_generated.py --mod.",
                                           classification.firstCodePart));
    if (classification.hasRiivolutionFile)
        return Fail(std::format("{} is a Riivolution mod; those are not supported.", label));
    if (!classification.firstCheatCodesFile.empty())
        result.notes.push_back(std::format("Cheat codes in {} were not installed; to use them, add them to gecko\\{}.ini.",
                                           classification.firstCheatCodesFile, targets.gameId));
    if (!classification.firstDolphinSettingsFile.empty())
        result.notes.push_back(std::format("{} holds Dolphin settings, which were left out.",
                                           classification.firstDolphinSettingsFile));
    return true;
}

std::string InstallInProgress::ChooseModFolderName(size_t rootIndex, const MirrorRoot& mirrorRoot,
                                                   const std::vector<std::string>& usedNames) const
{
    std::string base;
    if (previousInstall && rootIndex < previousInstall->mods.size() &&
        IsAcceptedRecordFolder(previousInstall->mods[rootIndex], 1))
        base = previousInstall->mods[rootIndex];
    if (base.empty())
    {
        std::vector<std::string> rootComponents = SplitRelativePath(mirrorRoot.rootPath);
        if (!rootComponents.empty() && EqualIgnoringCase(rootComponents.back(), "files")) rootComponents.pop_back();
        if (!rootComponents.empty())
        {
            const std::string candidate = MakeNameSafe(rootComponents.back());
            if (!IsGenericFolderName(candidate)) base = candidate;
        }
    }
    if (base.empty()) base = MakeNameSafe(label);

    auto isTaken = [&](const std::string& candidate) {
        for (const std::string& usedName : usedNames)
            if (EqualIgnoringCase(usedName, candidate)) return true;
        std::error_code ignoredFailure;
        if (!std::filesystem::exists(longModsDir / PathFromUtf8(candidate), ignoredFailure)) return false;
        if (previousInstall)
            for (const std::string& previousName : previousInstall->mods)
                if (EqualIgnoringCase(previousName, candidate)) return false;
        return true;
    };
    std::string chosen = base;
    for (unsigned suffixNumber = 2; isTaken(chosen); ++suffixNumber) chosen = NumberedName(base, suffixNumber);
    return chosen;
}

bool InstallInProgress::PlaceModFolder(size_t rootIndex, const MirrorRoot& mirrorRoot, size_t rootTotal,
                                       std::vector<std::string>& usedNames)
{
    const std::string folderName = ChooseModFolderName(rootIndex, mirrorRoot, usedNames);
    usedNames.push_back(folderName);
    const Path target = longModsDir / PathFromUtf8(folderName);
    std::error_code failureCode;
    if (std::filesystem::exists(target, failureCode))
    {
        // L5 goes out first, so it is in the log even when the replace then fails.
        WriteLogLine(logLevelInfo, std::format("replacing earlier mod folder {} (old copy: {})", ShownPath(target),
                                               RecycleBinWording()));
        if (!DeleteOrRecycle(target, longModsDir, targets.recycle))
            return Fail(std::format("{}: the earlier folder {} could not be replaced.", label, ShownPath(target)));
    }

    std::vector<std::string> rootComponents = SplitRelativePath(mirrorRoot.rootPath);
    if (!rootComponents.empty() && EqualIgnoringCase(rootComponents.back(), "files")) rootComponents.pop_back();
    if (!rootComponents.empty())
    {
        const Path rootFolder = stagingFolder / PathFromUtf8(JoinComponents(rootComponents, 0, rootComponents.size()));
        failureCode = MoveItem(rootFolder, target);
        if (failureCode)
            return Fail(std::format("Moving the mod into {} failed: {}", ShownPath(target), failureCode.message()));
    }
    else
    {
        std::filesystem::create_directories(target, failureCode);
        std::vector<Path> stagedItems;
        for (std::filesystem::directory_iterator walker(stagingFolder, failureCode), finish;
             !failureCode && walker != finish; walker.increment(failureCode))
            stagedItems.push_back(walker->path());
        for (const Path& stagedItem : stagedItems)
        {
            const Path destination = target / stagedItem.filename();
            failureCode = MoveItem(stagedItem, destination);
            if (failureCode)
                return Fail(std::format("Moving the mod into {} failed: {}", ShownPath(destination), failureCode.message()));
        }
    }

    if (!std::filesystem::exists(target / "mod.ini", failureCode) &&
        !std::filesystem::exists(target / "files" / "mod.ini", failureCode))
        WriteGeneratedModIni(target / "mod.ini", rootTotal > 1 ? folderName : label, source);
    result.modFolders.push_back(folderName);
    WriteLogLine(logLevelInfo, std::format("{}: mod folder with {} game files placed at {}", label, mirrorRoot.fileCount,
                                           ShownPath(target)));
    return true;
}

bool InstallInProgress::PlaceTexturePacks()
{
    if (classification.texturePackIdFolders.empty()) return true;
    std::map<std::string, std::vector<std::string>> groups;   // ID folder -> its pack folders
    for (const auto& [packFolder, idFolder] : classification.texturePackIdFolders)
        groups[idFolder.empty() ? targets.gameId : idFolder].push_back(packFolder);

    std::string base = MakeNameSafe(label);
    if (previousInstall && !previousInstall->textures.empty() && IsAcceptedRecordFolder(previousInstall->textures.front(), 2))
        base = LastComponent(previousInstall->textures.front());

    for (const auto& group : groups)
    {
        // named references, not a structured binding: the lambda below uses groupIdFolder, and
        // clang 15 (CI's Linux compiler) cannot capture a structured binding (clang 16 can)
        const std::string& groupIdFolder = group.first;
        const std::vector<std::string>& packFolders = group.second;
        auto isTaken = [&](const std::string& candidate) {
            std::error_code ignoredFailure;
            if (!std::filesystem::exists(longTexturesDir / PathFromUtf8(groupIdFolder) / PathFromUtf8(candidate),
                                         ignoredFailure))
                return false;
            if (previousInstall)
                for (const std::string& previousName : previousInstall->textures)
                    if (EqualIgnoringCase(previousName, groupIdFolder + "/" + candidate)) return false;
            return true;
        };
        std::string packName = base;
        for (unsigned suffixNumber = 2; isTaken(packName); ++suffixNumber) packName = NumberedName(base, suffixNumber);

        const Path target = longTexturesDir / PathFromUtf8(groupIdFolder) / PathFromUtf8(packName);
        std::error_code failureCode;
        if (std::filesystem::exists(target, failureCode) && !DeleteOrRecycle(target, longTexturesDir, targets.recycle))
            return Fail(std::format("{}: the earlier folder {} could not be replaced.", label, ShownPath(target)));
        std::filesystem::create_directories(target, failureCode);

        size_t movedCount = 0;
        for (const std::string& packFolder : packFolders)
        {
            const Path packRoot = packFolder.empty() ? stagingFolder : stagingFolder / PathFromUtf8(packFolder);
            std::vector<Path> textureFiles;
            for (std::filesystem::recursive_directory_iterator walker(packRoot, failureCode), finish;
                 !failureCode && walker != finish; walker.increment(failureCode))
            {
                std::error_code kindFailure;
                if (!walker->is_regular_file(kindFailure)) continue;
                const std::string fileName = Utf8FromPath(walker->path().filename());
                const std::string extension = ExtensionOf(fileName);
                if ((extension == ".png" || extension == ".dds") && LowerCaseAscii(fileName).rfind("tex1_", 0) == 0)
                    textureFiles.push_back(walker->path());
            }
            failureCode.clear();
            for (const Path& textureFile : textureFiles)
            {
                const Path destination = target / textureFile.lexically_relative(packRoot);
                std::error_code ignoredFailure;
                std::filesystem::create_directories(destination.parent_path(), ignoredFailure);
                MoveItem(textureFile, destination, true);
                ++movedCount;
            }
        }
        result.textureFolders.push_back(groupIdFolder + "/" + packName);
        WriteLogLine(logLevelInfo, std::format("{} texture files of {} placed at {}", movedCount, label, ShownPath(target)));
    }
    return true;
}

void InstallInProgress::SaveInstallRecord()
{
    if (source.modId == 0) return;
    std::vector<InstalledMod> records = existingRecords;
    std::erase_if(records, [&](const InstalledMod& record) { return record.modId == source.modId; });
    InstalledMod record;
    record.modId = source.modId;
    record.fileId = source.fileId;
    record.name = source.name;
    record.fileName = source.fileName;
    record.version = source.version;
    record.fileAdded = source.fileAdded;
    record.date = TodayAsDate();
    record.mods = result.modFolders;
    record.textures = result.textureFolders;
    records.push_back(std::move(record));
    StoreRecordsFile(longModsDir, records);
}

InstallResult InstallInProgress::Run()
{
    longModsDir = Mods_LongPath(targets.modsDir);
    longTexturesDir = Mods_LongPath(targets.texturesDir);
    const auto milliseconds =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    stagingFolder = longModsDir / stagingFolderName / std::format("{}_{}", source.modId, milliseconds);
    const StagingFolderGuard stagingGuard(stagingFolder);

    // A failure here is not reported by itself: the first file written into the folder fails instead.
    std::error_code ignoredFailure;
    std::filesystem::create_directories(stagingFolder, ignoredFailure);
    if (!UnpackArchive()) return result;
    unpackedFiles = ListUnpackedFiles(stagingFolder);
    WriteLogLine(logLevelInfo, std::format("{}: {} files unpacked", label, unpackedFiles.size()));

    if (!ConvertWholeImagePatches()) return result;
    ClassifyContent();
    if (!ApplyRefusalsAndNotes()) return result;

    existingRecords = ReadRecords(longModsDir);
    if (source.modId != 0)
        for (const InstalledMod& record : existingRecords)
            if (record.modId == source.modId) previousInstall = record;

    const std::vector<MirrorRoot> mirrorRoots = OrderMirrorRoots(classification.mirrorRootCounts);
    std::vector<std::string> usedNames;
    for (size_t rootIndex = 0; rootIndex < mirrorRoots.size(); ++rootIndex)
        if (!PlaceModFolder(rootIndex, mirrorRoots[rootIndex], mirrorRoots.size(), usedNames)) return result;
    if (!PlaceTexturePacks()) return result;

    if (result.modFolders.empty() && result.textureFolders.empty())
    {
        WriteLogLine(logLevelWarning, std::format("{} not installed: nothing usable found", label));
        Fail(result.notes.empty() || unreadableNameCount > 0
                 ? std::format("{} holds nothing this game can use; nothing was installed.", label)
                 : std::format("{} holds only settings or codes; nothing was installed (see the notes).", label));
        return result;
    }

    SaveInstallRecord();
    std::vector<std::string> placedParts;
    if (result.modFolders.size() == 1)
        placedParts.push_back("one mod folder");
    else if (result.modFolders.size() > 1)
        placedParts.push_back(std::format("{} mod folders to choose from in the Mods tab", result.modFolders.size()));
    if (!result.textureFolders.empty()) placedParts.push_back("a texture pack");
    std::string summary;
    for (size_t partIndex = 0; partIndex < placedParts.size(); ++partIndex)
        summary += (partIndex == 0 ? "" : " and ") + placedParts[partIndex];
    result.ok = true;
    result.message = std::format("{} is installed: {}.", label, summary);
    return result;
}

// ---- removal ---------------------------------------------------------------------------------

bool RemoveRecordFolders(const InstallTargets& targets, const InstalledMod& record)
{
    const Path longModsDir = Mods_LongPath(targets.modsDir), longTexturesDir = Mods_LongPath(targets.texturesDir);
    bool allSucceeded = true;
    for (const std::string& folder : record.mods)
    {
        if (!IsAcceptedRecordFolder(folder, 1) || !DeleteOrRecycle(longModsDir / PathFromUtf8(folder), longModsDir, targets.recycle))
            allSucceeded = false;
    }
    for (const std::string& folder : record.textures)
    {
        if (!IsAcceptedRecordFolder(folder, 2) ||
            !DeleteOrRecycle(longTexturesDir / PathFromUtf8(folder), longTexturesDir, targets.recycle))
            allSucceeded = false;
    }
    return allSucceeded;
}

// ---- disc file table -------------------------------------------------------------------------

uint32_t ReadBigEndianWord(const std::string& bytes, size_t offset)
{
    uint32_t word = 0;
    for (size_t position = offset; position < offset + 4; ++position)
        word = (word << 8) | static_cast<unsigned char>(bytes[position]);
    return word;
}

struct OpenDirectory
{
    uint64_t endIndex = 0;
    std::string name;
};
} // namespace

std::vector<std::string> ModInstall_DiscFiles(const std::filesystem::path& dataDir)
{
    std::vector<std::string> discFiles;
    const std::string bytes = ReadFileText(dataDir / "sys" / "fst.bin");
    if (bytes.size() < fstEntrySize) return discFiles;
    const uint64_t entryTotal = ReadBigEndianWord(bytes, 8);
    const uint64_t tableOffset = entryTotal * fstEntrySize;
    if (tableOffset > bytes.size()) return discFiles;
    const uint64_t tableSize = bytes.size() - tableOffset;

    std::vector<OpenDirectory> directoryStack;
    for (uint64_t entryIndex = 1; entryIndex < entryTotal; ++entryIndex)
    {
        while (!directoryStack.empty() && directoryStack.back().endIndex <= entryIndex) directoryStack.pop_back();
        const size_t entryOffset = static_cast<size_t>(entryIndex * fstEntrySize);
        const bool isDirectory = bytes[entryOffset] != 0;
        const uint64_t nameOffset = ReadBigEndianWord(bytes, entryOffset) & 0x00FFFFFFu;
        if (nameOffset >= tableSize) break;
        const size_t nameStart = static_cast<size_t>(tableOffset + nameOffset);
        const size_t nameEnd = (std::min)(bytes.find('\0', nameStart), bytes.size());
        const std::string name = bytes.substr(nameStart, nameEnd - nameStart);
        if (isDirectory)
        {
            directoryStack.push_back({ ReadBigEndianWord(bytes, entryOffset + 8), name });
            continue;
        }
        std::string discPath;
        for (const OpenDirectory& directory : directoryStack) discPath += directory.name + "/";
        discFiles.push_back(discPath + name);
    }
    return discFiles;
}

std::filesystem::path ModInstall_TexturesDir(const std::string& configuredDir)
{
    if (!configuredDir.empty()) return PathFromUtf8(configuredDir).make_preferred();
    if (GameFolder_PerGame() && Game_Current()) return GameFolder_Current() / "textures";
    const Path userDir = Platform_UserDir();
    for (const Path& candidateFolder : { userDir / "textures", userDir / "game" / "textures", userDir / ".." / "game" / "textures" })
    {
        std::error_code failureCode;
        if (std::filesystem::is_directory(candidateFolder, failureCode))
        {
            const Path canonicalFolder = std::filesystem::weakly_canonical(candidateFolder, failureCode);
            return failureCode ? candidateFolder : canonicalFolder;
        }
    }
    return userDir / "textures";
}

std::vector<InstalledMod> ModInstall_Records(const std::filesystem::path& modsDir)
{
    return ReadRecords(Mods_LongPath(modsDir));
}

bool ModInstall_Remove(const InstallTargets& targets, uint64_t modId, std::string& message)
{
    const Path longModsDir = Mods_LongPath(targets.modsDir);
    std::vector<InstalledMod> records = ReadRecords(longModsDir);
    const auto found =
        std::find_if(records.begin(), records.end(), [&](const InstalledMod& record) { return record.modId == modId; });
    if (found == records.end())
    {
        message = "This mod is not in the install list.";
        return false;
    }
    const bool succeeded = RemoveRecordFolders(targets, *found);
    message = succeeded ? std::format("{} removed (its folders: {}).", found->name, RecycleBinWording())
                        : std::format("{} was only partly removed: some of its folders are still there.", found->name);
    WriteLogLine(logLevelInfo, message);
    records.erase(found);
    StoreRecordsFile(longModsDir, records);
    return succeeded;
}

bool ModInstall_RemoveFolder(const InstallTargets& targets, const std::string& folder, std::string& message)
{
    if (folder.empty() || folder == "." || folder == ".." || folder.find_first_of("/\\:") != std::string::npos)
    {
        message = std::format("\"{}\" is not a mod folder name; nothing was removed.", folder);
        return false;
    }
    const Path longModsDir = Mods_LongPath(targets.modsDir);
    std::vector<InstalledMod> records = ReadRecords(longModsDir);
    for (const InstalledMod& record : records)
        if (record.mods.size() == 1 && EqualIgnoringCase(record.mods.front(), folder))
            return ModInstall_Remove(targets, record.modId, message);

    // A folder that is not there, and that no record lists, was not removed by this call: say so
    // instead of "removed" (the delete helper counts a missing folder as done, which is right for
    // a record's folders but not for a person asking to remove one folder by name). A folder a
    // record still lists goes on to be dropped from the record below.
    std::error_code existenceError;
    const bool listedInRecord = std::any_of(records.begin(), records.end(), [&](const InstalledMod& record) {
        return std::any_of(record.mods.begin(), record.mods.end(),
                           [&](const std::string& modFolder) { return EqualIgnoringCase(modFolder, folder); });
    });
    if (!listedInRecord && !std::filesystem::exists(longModsDir / PathFromUtf8(folder), existenceError) && !existenceError)
    {
        message = std::format("{} is not in the mods folder; nothing was removed.", folder);
        WriteLogLine(logLevelInfo, message);
        return false;
    }

    const bool succeeded = DeleteOrRecycle(longModsDir / PathFromUtf8(folder), longModsDir, targets.recycle);
    message = succeeded ? std::format("{} removed ({}).", folder, RecycleBinWording())
                        : std::format("{} could not be removed.", folder);
    WriteLogLine(logLevelInfo, message);
    if (succeeded)
    {
        for (InstalledMod& record : records)
            std::erase_if(record.mods, [&](const std::string& modFolder) {
                return EqualIgnoringCase(modFolder, folder);
            });
        std::erase_if(records, [](const InstalledMod& record) {
            return record.mods.empty() && record.textures.empty();
        });
        // Written even when nothing above changed.
        StoreRecordsFile(longModsDir, records);
    }
    return succeeded;
}

InstallResult ModInstall_Archive(const std::filesystem::path& archive, const InstallSource& source,
                                 const InstallTargets& targets, std::atomic<bool>* cancel)
{
    InstallInProgress install(archive, source, targets, cancel);
    return install.Run();
}
