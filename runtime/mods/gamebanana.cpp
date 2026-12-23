// SPDX-License-Identifier: GPL-3.0-or-later
// GameBanana client (public API v11): request addresses, tolerant JSON field readers, the
// listing/profile readers and the description HTML-to-text converter.
#include "gamebanana.h"
#include "../log.h"
#include "../net/http.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <format>
#include <limits>
#include <string_view>

namespace
{
using Json = nlohmann::json;

constexpr const char* ApiBaseAddress = "https://gamebanana.com/apiv11";
constexpr int MaximumListPages = 20;
constexpr const char* DefaultModelName = "Mod";
constexpr const char* AnswerNotUnderstoodMessage =
    "GameBanana sent back something that is not a readable answer; try again later.";

// ---------------------------------------------------------------- JSON values

// True when the text is a JSON object; the parsed object is left in answerObject.
bool ParseAnswerObject(const std::string& answerText, Json& answerObject)
{
    answerObject = Json::parse(answerText, nullptr, false);
    return answerObject.is_object();
}

int64_t WholeNumberOf(const Json& fieldValue)
{
    if (fieldValue.is_number_unsigned())
        return static_cast<int64_t>(fieldValue.get<uint64_t>());
    if (fieldValue.is_number_integer())
        return fieldValue.get<int64_t>();
    const double floatingValue = std::trunc(fieldValue.get<double>());
    if (std::isnan(floatingValue))
        return 0;
    // keep out-of-range values at the ends instead of overflowing
    if (floatingValue >= 9223372036854775807.0)
        return std::numeric_limits<int64_t>::max();
    if (floatingValue <= -9223372036854775808.0)
        return std::numeric_limits<int64_t>::min();
    return static_cast<int64_t>(floatingValue);
}

int64_t NumberFieldValue(const Json& ownerObject, const char* fieldName)
{
    if (!ownerObject.is_object())
        return 0;
    const auto fieldEntry = ownerObject.find(fieldName);
    if (fieldEntry == ownerObject.end())
        return 0;
    const Json& fieldValue = *fieldEntry;
    if (fieldValue.is_number())
        return WholeNumberOf(fieldValue);
    if (fieldValue.is_string())
        return std::atoll(fieldValue.get_ref<const std::string&>().c_str());
    return 0;
}

std::string StringFieldValue(const Json& ownerObject, const char* fieldName)
{
    if (!ownerObject.is_object())
        return {};
    const auto fieldEntry = ownerObject.find(fieldName);
    if (fieldEntry == ownerObject.end())
        return {};
    const Json& fieldValue = *fieldEntry;
    if (fieldValue.is_string())
        return fieldValue.get<std::string>();
    // numbers are printed from their signed 64-bit reading, so a value past
    // the signed maximum shows up negative here just as in a number field
    if (fieldValue.is_number())
        return std::to_string(WholeNumberOf(fieldValue));
    return {};
}

bool BooleanFieldValue(const Json& ownerObject, const char* fieldName)
{
    if (!ownerObject.is_object())
        return false;
    const auto fieldEntry = ownerObject.find(fieldName);
    return fieldEntry != ownerObject.end() && fieldEntry->is_boolean() && fieldEntry->get<bool>();
}

// ---------------------------------------------------------------- HTML to text

// UTF-8 bit pattern for any 32-bit value; no range check on purpose.
std::string EncodeCodePointAsUtf8(uint32_t codePoint)
{
    static constexpr std::array<unsigned, 5> LeadByteMarks = { 0x00, 0x00, 0xC0, 0xE0, 0xF0 };
    const int byteCount = codePoint < 0x80 ? 1 : codePoint < 0x800 ? 2 : codePoint < 0x10000 ? 3 : 4;
    std::string encodedBytes(static_cast<size_t>(byteCount), '\0');
    uint32_t remainingBits = codePoint;
    for (int bytePosition = byteCount - 1; bytePosition > 0; --bytePosition)
    {
        encodedBytes[static_cast<size_t>(bytePosition)] = static_cast<char>(0x80 | (remainingBits & 0x3F));
        remainingBits >>= 6;
    }
    encodedBytes[0] = static_cast<char>((LeadByteMarks[static_cast<size_t>(byteCount)] | remainingBits) & 0xFF);
    return encodedBytes;
}

struct NamedEntity
{
    std::string_view entityName;
    std::string_view replacementText;
};

// the HTML entity names we decode, in no particular order; looked up by scanning one entry at a time
constexpr std::array<NamedEntity, 6> NamedEntities = { {
    { "amp", "&" },
    { "apos", "'" },
    { "gt", ">" },
    { "lt", "<" },
    { "nbsp", " " },
    { "quot", "\"" },
} };

constexpr size_t MaximumEntityLength = 10;

struct EntityDecoding
{
    size_t consumedLength = 0;   // 0: not an entity, the '&' stands for itself
    std::string contribution;
};

EntityDecoding DecodeEntity(const std::string& html, size_t ampersandPosition)
{
    EntityDecoding entityDecoding;
    // looked for only as far as an entity reaches: searching the whole rest of the text again at each
    // '&' takes minutes on a long text of them
    const size_t entityLength = std::string_view(html).substr(ampersandPosition, MaximumEntityLength + 1).find(';');
    if (entityLength == std::string_view::npos)
        return entityDecoding;
    const size_t semicolonPosition = ampersandPosition + entityLength;
    const std::string entityBody = html.substr(ampersandPosition + 1, semicolonPosition - ampersandPosition - 1);

    if (!entityBody.empty() && entityBody.front() == '#')
    {
        const bool hexadecimalNumber = entityBody.size() > 1 && (entityBody[1] == 'x' || entityBody[1] == 'X');
        const std::string numberDigits = entityBody.substr(hexadecimalNumber ? 2 : 1);
        const auto numericValue =
            static_cast<uint32_t>(std::strtoul(numberDigits.c_str(), nullptr, hexadecimalNumber ? 16 : 10));
        if (numericValue == 0)
            return entityDecoding;
        entityDecoding.contribution = EncodeCodePointAsUtf8(numericValue);
    }
    else
    {
        const auto namedEntity = std::find_if(NamedEntities.begin(), NamedEntities.end(),
                                              [&](const NamedEntity& candidate) { return candidate.entityName == entityBody; });
        if (namedEntity == NamedEntities.end())
            return entityDecoding;
        entityDecoding.contribution = std::string(namedEntity->replacementText);
    }
    entityDecoding.consumedLength = semicolonPosition - ampersandPosition + 1;
    return entityDecoding;
}

constexpr char LowerCaseOffset = 'a' - 'A';

std::string TagNameOf(const std::string& tagText)
{
    const size_t cutPosition = tagText.find_first_of(" \t\n/", 1);
    std::string tagName = tagText.substr(0, cutPosition);
    for (char& nameCharacter : tagName)
        if (nameCharacter >= 'A' && nameCharacter <= 'Z')
            nameCharacter = static_cast<char>(nameCharacter + LowerCaseOffset);
    return tagName;
}

// byte order, so binary search works
constexpr std::array<std::string_view, 9> LineBreakTagNames = { "/div", "/h1", "/h2", "/h3", "/ol",
                                                                 "/p",   "/ul", "br",  "hr" };
constexpr std::string_view ListItemTagName = "li";

bool IsLineBreakTag(const std::string& tagName)
{
    return std::binary_search(LineBreakTagNames.begin(), LineBreakTagNames.end(), std::string_view(tagName));
}

// Collects contributions and keeps the result tidy as it goes: spaces only between kept bytes
// on one line, runs of breaks squeezed to two, nothing leading or trailing.
class PlainTextBuilder
{
public:
    void AddLineBreak()
    {
        pendingSpace = false;
        ++pendingLineBreakCount;
    }

    void AddSpace()
    {
        if (anyByteKept && pendingLineBreakCount == 0)
            pendingSpace = true;
    }

    void AddByte(char contributedByte)
    {
        if (contributedByte == ' ')
            return AddSpace();
        if (contributedByte == '\n')
            return AddLineBreak();
        if (pendingLineBreakCount > 0)
        {
            const int keptLineBreakCount = std::min(pendingLineBreakCount, 2);
            if (anyByteKept)
                resultText.append(static_cast<size_t>(keptLineBreakCount), '\n');
            pendingLineBreakCount = 0;
        }
        else if (pendingSpace)
        {
            resultText.push_back(' ');
        }
        pendingSpace = false;
        resultText.push_back(contributedByte);
        anyByteKept = true;
    }

    void AddBytes(std::string_view contributedBytes)
    {
        for (const char contributedByte : contributedBytes)
            AddByte(contributedByte);
    }

    std::string FinishedText() const { return resultText; }

private:
    std::string resultText;
    int pendingLineBreakCount = 0;
    bool pendingSpace = false;
    bool anyByteKept = false;
};

// ---------------------------------------------------------------- records

constexpr const char* ThumbSizeKey = "_sFile220";
constexpr const char* ImageSizeKey = "_sFile530";

std::string PreviewImageUrl(const Json& previewImage, const char* previewVariant)
{
    const std::string baseUrl = StringFieldValue(previewImage, "_sBaseUrl");
    std::string imageFile = StringFieldValue(previewImage, previewVariant);
    if (imageFile.empty())
        imageFile = StringFieldValue(previewImage, "_sFile");
    if (baseUrl.empty() || imageFile.empty())
        return {};
    return baseUrl + "/" + imageFile;
}

// Fields shared by listing records and profile answers; record is a JSON object.
void ReadCommonFields(const Json& record, GbMod& mod)
{
    mod.id = static_cast<uint64_t>(NumberFieldValue(record, "_idRow"));
    mod.model = StringFieldValue(record, "_sModelName");
    mod.name = StringFieldValue(record, "_sName");
    mod.url = StringFieldValue(record, "_sProfileUrl");
    mod.version = StringFieldValue(record, "_sVersion");
    mod.added = NumberFieldValue(record, "_tsDateAdded");

    mod.modified = NumberFieldValue(record, "_tsDateModified");
    const int64_t updatedTime = NumberFieldValue(record, "_tsDateUpdated");
    if (updatedTime != 0)
        mod.modified = std::max(mod.modified, updatedTime);

    mod.views = static_cast<uint32_t>(NumberFieldValue(record, "_nViewCount"));
    if (record.contains("_nLikeCount"))
        mod.likes = static_cast<uint32_t>(NumberFieldValue(record, "_nLikeCount"));
    if (record.contains("_nDownloadCount"))
        mod.downloads = static_cast<uint32_t>(NumberFieldValue(record, "_nDownloadCount"));

    const auto submitter = record.find("_aSubmitter");
    if (submitter != record.end() && submitter->is_object())
        mod.author = StringFieldValue(*submitter, "_sName");

    for (const char* categoryKey : { "_aCategory", "_aRootCategory" })
    {
        const auto categoryObject = record.find(categoryKey);
        if (mod.category.empty() && categoryObject != record.end() && categoryObject->is_object())
            mod.category = StringFieldValue(*categoryObject, "_sName");
    }

    const auto previewMedia = record.find("_aPreviewMedia");
    if (previewMedia == record.end() || !previewMedia->is_object())
        return;
    const auto previewImages = previewMedia->find("_aImages");
    if (previewImages == previewMedia->end() || !previewImages->is_array() || previewImages->empty())
        return;
    mod.thumb = PreviewImageUrl(previewImages->front(), ThumbSizeKey);
    mod.images.clear();
    for (const Json& previewImage : *previewImages)
        mod.images.push_back(PreviewImageUrl(previewImage, ImageSizeKey));
}

GbFile ReadFileEntry(const Json& fileEntry)
{
    GbFile fileRecord;
    fileRecord.id = static_cast<uint64_t>(NumberFieldValue(fileEntry, "_idRow"));
    fileRecord.name = StringFieldValue(fileEntry, "_sFile");
    fileRecord.url = StringFieldValue(fileEntry, "_sDownloadUrl");
    fileRecord.md5 = StringFieldValue(fileEntry, "_sMd5Checksum");
    fileRecord.version = StringFieldValue(fileEntry, "_sVersion");
    fileRecord.description = StringFieldValue(fileEntry, "_sDescription");
    fileRecord.size = static_cast<uint64_t>(NumberFieldValue(fileEntry, "_nFilesize"));
    fileRecord.added = NumberFieldValue(fileEntry, "_tsDateAdded");
    fileRecord.archived = BooleanFieldValue(fileEntry, "_bIsArchived");
    const std::string analysisResult = StringFieldValue(fileEntry, "_sAnalysisResult");
    const std::string antivirusResult = StringFieldValue(fileEntry, "_sAvResult");
    fileRecord.clean = (analysisResult.empty() || analysisResult == "ok") &&
                       (antivirusResult.empty() || antivirusResult == "clean");
    return fileRecord;
}

// Current files before archived ones, each group newest upload first.
bool FileComesFirst(const GbFile& firstFile, const GbFile& secondFile)
{
    if (firstFile.archived != secondFile.archived)
        return secondFile.archived;
    return firstFile.added > secondFile.added;
}

bool NewerModFirst(const GbMod& firstMod, const GbMod& secondMod)
{
    return firstMod.modified > secondMod.modified;
}

bool IsListedModel(const std::string& modelName)
{
    return modelName == "Mod" || modelName == "Sound";
}

// ---------------------------------------------------------------- requests

std::string SubfeedPageAddress(int pageNumber)
{
    return std::format("{}/Game/{}/Subfeed?_nPage={}&_sSort=default", ApiBaseAddress, GameBanana_GameId(), pageNumber);
}

std::string ProfilePageAddress(const GbMod& mod)
{
    const std::string requestedModel = mod.model.empty() ? std::string(DefaultModelName) : mod.model;
    return std::format("{}/{}/{}/ProfilePage", ApiBaseAddress, requestedModel, mod.id);
}
} // namespace

// ---------------------------------------------------------------- retained interface

std::string Gb_HtmlToText(const std::string& html)
{
    PlainTextBuilder textBuilder;
    size_t readPosition = 0;
    while (readPosition < html.size())
    {
        const char currentByte = html[readPosition];
        switch (currentByte)
        {
        case '<':
        {
            const size_t closingPosition = html.find('>', readPosition + 1);
            if (closingPosition == std::string::npos)
                return textBuilder.FinishedText();   // an unclosed tag ends the text
            const std::string tagName = TagNameOf(html.substr(readPosition + 1, closingPosition - readPosition - 1));
            if (tagName == ListItemTagName)
            {
                textBuilder.AddLineBreak();
                textBuilder.AddBytes("- ");
            }
            else if (IsLineBreakTag(tagName))
            {
                textBuilder.AddLineBreak();
            }
            readPosition = closingPosition + 1;
            break;
        }
        case '&':
        {
            const EntityDecoding entityDecoding = DecodeEntity(html, readPosition);
            if (entityDecoding.consumedLength == 0)
            {
                textBuilder.AddByte('&');
                ++readPosition;
            }
            else
            {
                textBuilder.AddBytes(entityDecoding.contribution);
                readPosition += entityDecoding.consumedLength;
            }
            break;
        }
        case '\r':
        case '\n':
            textBuilder.AddSpace();
            ++readPosition;
            break;
        default:
            textBuilder.AddByte(currentByte);
            ++readPosition;
            break;
        }
    }
    return textBuilder.FinishedText();
}

bool Gb_ParseList(const std::string& json, std::vector<GbMod>& out, bool& complete)
{
    Json answerObject;
    if (!ParseAnswerObject(json, answerObject))
        return false;
    const auto recordsArray = answerObject.find("_aRecords");
    if (recordsArray == answerObject.end() || !recordsArray->is_array())
        return false;

    const auto metadataObject = answerObject.find("_aMetadata");
    complete = metadataObject == answerObject.end() || !metadataObject->is_object() ||
               BooleanFieldValue(*metadataObject, "_bIsComplete");

    for (const Json& record : *recordsArray)
    {
        if (!record.is_object() || !BooleanFieldValue(record, "_bHasFiles"))
            continue;
        if (!IsListedModel(StringFieldValue(record, "_sModelName")) || NumberFieldValue(record, "_idRow") == 0)
            continue;
        GbMod modRecord;
        ReadCommonFields(record, modRecord);
        out.push_back(std::move(modRecord));
    }
    return true;
}

bool Gb_ParseDetails(const std::string& json, GbMod& mod)
{
    Json answerObject;
    if (!ParseAnswerObject(json, answerObject) || NumberFieldValue(answerObject, "_idRow") == 0)
        return false;

    const std::string previousModel = mod.model;
    ReadCommonFields(answerObject, mod);
    if (mod.model.empty())
        mod.model = previousModel;
    mod.summary = StringFieldValue(answerObject, "_sDescription");
    mod.text = Gb_HtmlToText(StringFieldValue(answerObject, "_sText"));

    mod.files.clear();
    const auto filesArray = answerObject.find("_aFiles");
    if (filesArray != answerObject.end() && filesArray->is_array())
    {
        for (const Json& fileEntry : *filesArray)
        {
            GbFile fileRecord = ReadFileEntry(fileEntry);
            if (fileRecord.id != 0 && !fileRecord.url.empty())
                mod.files.push_back(std::move(fileRecord));
        }
    }
    std::stable_sort(mod.files.begin(), mod.files.end(), FileComesFirst);
    mod.details = true;
    return true;
}

bool Gb_FetchList(std::vector<GbMod>& out, std::string& error)
{
    out.clear();
    for (int pageNumber = 1; pageNumber <= MaximumListPages; ++pageNumber)
    {
        std::string answerBody;
        if (!Http_Get(SubfeedPageAddress(pageNumber), answerBody, error))
            return false;
        bool pageComplete = false;
        if (!Gb_ParseList(answerBody, out, pageComplete))
        {
            error = AnswerNotUnderstoodMessage;
            return false;
        }
        if (pageComplete)
            break;
    }
    std::stable_sort(out.begin(), out.end(), NewerModFirst);
    LOG_INFO("mods: GameBanana listing read, {} mods offered", out.size());
    return true;
}

bool Gb_FetchDetails(GbMod& mod, std::string& error)
{
    std::string answerBody;
    if (!Http_Get(ProfilePageAddress(mod), answerBody, error))
        return false;
    if (!Gb_ParseDetails(answerBody, mod))
    {
        error = AnswerNotUnderstoodMessage;
        return false;
    }
    return true;
}
