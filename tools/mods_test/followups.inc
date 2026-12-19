// B1 follow-up batch 1 (lane 3, Dec 17): cases added after the B1 reviews, for behaviour of the
// installer (B1b), the scan and overlay (B1c) and the GameBanana reader (B1d) that the first suite
// did not pin. Each case was checked to fail on a small change of the runtime code (the change and
// the result are listed in the batch notes). Included by main.cpp (the CMake target compiles
// main.cpp only), after its helpers; the groups are run from main().
//
// Check names: FU-INS-* installer, FU-SCAN-* scan and overlay, FU-GB-* GameBanana, each with the
// spec item it pins. Cases that need a Linux file system feature (case-sensitive names, a backslash
// inside a file name, chmod, a second file system under /dev/shm, sparse files) run on Linux only.

#ifndef _WIN32
#include <sys/stat.h>
#include <sys/statvfs.h>
#endif

// ---- small helpers for these cases --------------------------------------------------------------

// Index of the first log line since mark with the level (-1: any) holding every part; SIZE_MAX if none
static size_t LogIndex(size_t mark, int level, const std::vector<std::string>& parts)
{
    std::lock_guard g(g_logLock);
    for (size_t i = mark; i < g_log.size(); i++)
    {
        if (level >= 0 && g_log[i].first != level) continue;
        bool all = true;
        for (const std::string& p : parts)
            if (!Contains(g_log[i].second, p)) { all = false; break; }
        if (all) return i;
    }
    return SIZE_MAX;
}

// How many log lines since mark have the level (-1: any) and hold every part
static size_t LogCount(size_t mark, int level, const std::vector<std::string>& parts)
{
    std::lock_guard g(g_logLock);
    size_t n = 0;
    for (size_t i = mark; i < g_log.size(); i++)
    {
        if (level >= 0 && g_log[i].first != level) continue;
        bool all = true;
        for (const std::string& p : parts)
            if (!Contains(g_log[i].second, p)) { all = false; break; }
        n += all;
    }
    return n;
}

// Non-overlapping occurrences of part in text
static size_t Occurrences(const std::string& text, const std::string& part)
{
    size_t n = 0;
    for (size_t at = text.find(part); !part.empty() && at != std::string::npos; at = text.find(part, at + part.size())) n++;
    return n;
}

// Text of the first log line since mark with the level holding every part (empty if none). Only
// counted in, never printed (failure output shows no code-made text).
static std::string LogText(size_t mark, int level, const std::vector<std::string>& parts)
{
    const size_t i = LogIndex(mark, level, parts);
    std::lock_guard g(g_logLock);
    return i == SIZE_MAX ? std::string() : g_log[i].second;
}

static std::string Idx(size_t i)
{
    return i == SIZE_MAX ? std::string("none") : std::to_string(i);
}

// A BPS patch header whose source and target sizes are `sourceSize` (beat's number coding), padded
static std::string BpsHeader(uint64_t sourceSize)
{
    std::string s = "BPS1";
    auto put = [&](uint64_t x) {
        while (true)
        {
            const uint8_t low = (uint8_t)(x & 0x7F);
            x >>= 7;
            if (x == 0)
            {
                s.push_back((char)(0x80 | low));
                break;
            }
            s.push_back((char)low);
            x--;
        }
    };
    put(sourceSize);
    put(sourceSize);
    put(0);
    return s + std::string(12, '\0');
}

// A stored (uncompressed) ZIP written byte by byte, so one entry can carry the "encrypted" flag
// while the others stay plain (libarchive's writer encrypts all entries or none)
struct ZipItem
{
    std::string name, data;
    bool encrypted = false;
};

static std::string StoredZip(const std::vector<ZipItem>& items)
{
    auto le16 = [](std::string& s, uint32_t v) {
        s.push_back((char)(v & 0xFF));
        s.push_back((char)((v >> 8) & 0xFF));
    };
    auto le32 = [](std::string& s, uint32_t v) {
        for (int i = 0; i < 4; i++) s.push_back((char)((v >> (8 * i)) & 0xFF));
    };
    std::string out, central;
    for (const ZipItem& item : items)
    {
        const uint32_t crc = (uint32_t)crc32(0L, (const Bytef*)item.data.data(), (uInt)item.data.size());
        const uint32_t at = (uint32_t)out.size(), size = (uint32_t)item.data.size(), flags = item.encrypted ? 1u : 0u;
        le32(out, 0x04034b50);
        le16(out, 20);
        le16(out, flags);
        le16(out, 0);      // stored
        le16(out, 0);      // time
        le16(out, 0x21);   // date: 1980-01-01
        le32(out, crc);
        le32(out, size);
        le32(out, size);
        le16(out, (uint32_t)item.name.size());
        le16(out, 0);
        out += item.name + item.data;
        le32(central, 0x02014b50);
        le16(central, 20);
        le16(central, 20);
        le16(central, flags);
        le16(central, 0);
        le16(central, 0);
        le16(central, 0x21);
        le32(central, crc);
        le32(central, size);
        le32(central, size);
        le16(central, (uint32_t)item.name.size());
        le16(central, 0);
        le16(central, 0);
        le16(central, 0);
        le16(central, 0);
        le32(central, 0);
        le32(central, at);
        central += item.name;
    }
    const uint32_t centralAt = (uint32_t)out.size();
    out += central;
    le32(out, 0x06054b50);
    le16(out, 0);
    le16(out, 0);
    le16(out, (uint32_t)items.size());
    le16(out, (uint32_t)items.size());
    le32(out, (uint32_t)central.size());
    le32(out, centralAt);
    le16(out, 0);
    return out;
}

#ifndef _WIN32
// chmod-based "cannot be removed" folders only work for a user without root's override
static bool PermissionsHold()
{
    return geteuid() != 0;
}
#endif

// ---- installer: the safety rules of the unpacking step (B1b-4 to B1b-6, B1b-11) -------------------

static void TestFollowupSafety()
{
    TempGroup g("fu_safety");
    const fs::path arc = g.root / "archives";
    const fs::path data = P(RECOMP_MODS_TEST_DATA);
    auto fresh = [&](const std::string& name) {
        return MakeTargets(g.root / name / "mods", g.root / name / "textures", kInsDisc);
    };

    // B1b-4: exactly 100000 entries is still within the limit (only the 100001st entry refuses)
    {
        const InstallTargets t = fresh("limit");
        std::vector<AEntry> entries;
        entries.reserve(100000);
        for (int i = 0; i < 99999; i++) entries.push_back({ "../" + std::to_string(i), "" });
        entries.push_back({ "Limit Pack/common.bin", "AT-LIMIT" });
        const InstallResult r = Install("FU-INS-01", arc / "limit.zip", AFmt::ZipStore, entries, MakeSource(901, "Limit Pack"), t);
        Check("FU-INS-01 B1b-4 an archive of exactly 100000 entries installs",
              r.ok && ReadOr(t.modsDir / "Limit Pack" / "common.bin") == "AT-LIMIT", Describe(r, { "100000" }));
    }
    // B1b-5: an entry with a ".." component or a component holding ':' is skipped whole
    {
        const InstallTargets t = fresh("parts");
        const InstallResult r = Install("FU-INS-02", arc / "parts.zip", AFmt::Zip,
                                        { { "../common.bin", "UP-ONE" },
                                          { "Kept Mod/../item.bin", "UP-MID" },
                                          { "C:/obj/chara.bin", "DRIVE" },
                                          { "Kept Mod/a:b/snd/bgm.bin", "STREAM" },
                                          { "Kept Mod/obj/stage/map01.bin", "KEPT" } },
                                        MakeSource(902, "Parts Label"), t);
        const std::vector<std::string> tree = ListTree(t.modsDir);
        Check("FU-INS-02 B1b-5 only the clean entry is installed, in one folder",
              r.ok && r.modFolders == std::vector<std::string>{ "Kept Mod" } &&
                  ReadOr(t.modsDir / "Kept Mod" / "obj" / "stage" / "map01.bin") == "KEPT",
              Describe(r) + " tree: " + Join(tree));
        bool stray = false;
        for (const std::string& p : tree)
            if (Contains(p, "common.bin") || Contains(p, "item.bin") || Contains(p, "chara.bin") || Contains(p, "bgm.bin")) stray = true;
        Check("FU-INS-02 B1b-5 no file of a skipped entry appears anywhere", !stray, "tree: " + Join(tree));
    }
    // B1b-12: folder names lose trailing dots; a leading '.' gets the "mod" prefix
    {
        const InstallTargets t = fresh("names");
        const InstallResult r = Install("FU-INS-03", arc / "dots.zip", AFmt::Zip, { { "Dotty Folder.../common.bin", "DOTS" } },
                                        MakeSource(903, "Dots Label"), t);
        Check("FU-INS-03 B1b-12 trailing dots are dropped from a folder name",
              r.ok && r.modFolders == std::vector<std::string>{ "Dotty Folder" } && ReadOr(t.modsDir / "Dotty Folder" / "common.bin") == "DOTS",
              Describe(r));
        const InstallResult r2 = Install("FU-INS-04", arc / "hidden.zip", AFmt::Zip, { { ".hiddenmod/item.bin", "HIDDEN" } },
                                         MakeSource(904, "Hidden Label"), t);
        Check("FU-INS-04 B1b-12 a leading '.' gets the mod prefix",
              r2.ok && r2.modFolders == std::vector<std::string>{ "mod.hiddenmod" } && ReadOr(t.modsDir / "mod.hiddenmod" / "item.bin") == "HIDDEN",
              Describe(r2));
    }
    // B1b-12: names are cut to 100 bytes
    {
        const InstallTargets t = fresh("long");
        const std::string longName(101, 'L');
        const InstallResult r = Install("FU-INS-05", arc / "long.zip", AFmt::Zip, { { longName + "/common.bin", "LONG" } },
                                        MakeSource(905, "Long Label"), t);
        const std::string want(100, 'L');
        Check("FU-INS-05 B1b-12 a 101-byte folder name is cut to 100 bytes",
              r.ok && r.modFolders == std::vector<std::string>{ want } && ReadOr(t.modsDir / want / "common.bin") == "LONG", Describe(r));
    }
    // B1b-4: a cancel request stops the install before anything is placed or recorded
    {
        const InstallTargets t = fresh("cancel");
        std::string err;
        const fs::path file = arc / "cancel.zip";
        if (Check("FU-INS-06 cancel archive written", SaveArchiveFile(file, AFmt::Zip, { { "Stop Mod/common.bin", "STOP" } }, err), err))
        {
            std::atomic<bool> cancel(true);
            const InstallResult r = ModInstall_Archive(file, MakeSource(906, "Stop Label"), t, &cancel);
            Check("FU-INS-06 B1b-4 a set cancel flag: not ok, the message names the label, nothing placed, no record",
                  !r.ok && Contains(r.message, "Stop Label") && r.modFolders.empty() && !Exists(t.modsDir / "Stop Mod") &&
                      ModInstall_Records(t.modsDir).empty(),
                  Describe(r, { "Stop Label" }));
        }
    }
    // B1b-4: an encrypted entry refuses the whole archive, even one whose path would be skipped
    {
        const InstallTargets t = fresh("crypt");
        const fs::path file = arc / "crypt.zip";
        WriteBytes(file, StoredZip({ { "Crypt Mod/common.bin", "PLAIN-PART", false }, { "../hidden.bin", std::string(24, 'x'), true } }));
        const InstallResult r = ModInstall_Archive(file, MakeSource(907, "Crypt Label"), t);
        Check("FU-INS-07 B1b-4 an encrypted entry: not ok, the message names the label, nothing placed",
              !r.ok && Contains(r.message, "Crypt Label") && !Exists(t.modsDir / "Crypt Mod") && ModInstall_Records(t.modsDir).empty(),
              Describe(r, { "Crypt Label" }));
    }
    // B1b-6 with addendum 9 item 2: a hard-link entry is left out with one warning naming it
    {
        InstallTargets t = fresh("hardlink");
        t.discFiles = { "file.txt", "hardlink.txt" };
        const size_t mark = LogMark();
        const InstallResult r = ModInstall_Archive(data / "rar5_hardlink.rar", MakeSource(908, "Linked Pair"), t);
        const std::vector<std::string> tree = ListTree(t.modsDir);
        bool linkWritten = false;
        for (const std::string& p : tree)
            if (Contains(p, "hardlink.txt")) linkWritten = true;
        Check("FU-INS-08 B1b-6 hard link: ok, the first file installed, nothing at the link's path",
              r.ok && r.modFolders == std::vector<std::string>{ "Linked Pair" } && ReadOr(t.modsDir / "Linked Pair" / "file.txt") == "1234\n" &&
                  !linkWritten,
              Describe(r) + " tree: " + Join(tree));
        Check("FU-INS-08 L22 one warning line names the hard-link entry",
              LogCount(mark, 2, { "hardlink.txt" }) == 1, LogFacts(mark, { "hardlink.txt" }) + " warn lines with it: " + std::to_string(LogCount(mark, 2, { "hardlink.txt" })));
    }
}

// ---- installer: sorting, naming, records, removal -------------------------------------------------

static void TestFollowupInstaller()
{
    TempGroup g("fu_install");
    const fs::path arc = g.root / "archives";
    auto fresh = [&](const std::string& name) {
        return MakeTargets(g.root / name / "mods", g.root / name / "textures", kInsDisc);
    };

    // B1b-61: a folder of the FST ends at its end index, so the next top-level file is not inside it
    {
        const fs::path dataDir = g.root / "fstdata";
        WriteBytes(dataDir / "sys" / "fst.bin", BuildFst({ { "dirA/inside.bin", 0x8000, 16 }, { "after.bin", 0x9000, 16 } }, 2));
        const std::vector<std::string> disc = ModInstall_DiscFiles(dataDir);
        Check("FU-INS-09 B1b-61 a file after a folder's last entry is at the top level",
              disc == std::vector<std::string>{ "dirA/inside.bin", "after.bin" }, "files " + Join(disc));
    }
    // B1b-14: "data" is a generic folder name, so the folder is named after the label
    {
        const InstallTargets t = fresh("generic");
        const InstallResult r = Install("FU-INS-10", arc / "generic.zip", AFmt::Zip, { { "data/common.bin", "GEN" } },
                                        MakeSource(910, "Generic Label"), t);
        Check("FU-INS-10 B1b-14 a top folder named data gives a folder named after the label",
              r.ok && r.modFolders == std::vector<std::string>{ "Generic Label" } && ReadOr(t.modsDir / "Generic Label" / "common.bin") == "GEN",
              Describe(r));
    }
    // B1b-32 with addendum 7: one merge pass; game files under a/files/files/ only give folder a
    {
        const InstallTargets t = fresh("files2");
        const InstallResult r = Install("FU-INS-11", arc / "files2.zip", AFmt::Zip, { { "Twofold/files/files/item.bin", "DEEP" } },
                                        MakeSource(911, "Files Label"), t);
        Check("FU-INS-11 addendum 7: a/files/files/<file> gives one folder made from a, holding files/files/",
              r.ok && r.modFolders == std::vector<std::string>{ "Twofold" } &&
                  ReadOr(t.modsDir / "Twofold" / "files" / "files" / "item.bin") == "DEEP",
              Describe(r) + " tree: " + Join(ListTree(t.modsDir)));
    }
    // B1b-35: with several mod folders each generated mod.ini is named after its folder;
    // B1b-56: RemoveFolder of one folder of a two-folder record keeps the other (and the record),
    // and it matches the record's folder names without regard to case
    {
        const InstallTargets t = fresh("twofold");
        const InstallResult r = Install("FU-INS-12", arc / "two.zip", AFmt::Zip,
                                        { { "Alpha One/common.bin", "A1" }, { "Beta Two/item.bin", "B2" } }, MakeSource(912, "Pair Label"), t);
        Check("FU-INS-12 two mod folders installed", r.ok && r.modFolders.size() == 2 && Has(r.modFolders, "Alpha One") && Has(r.modFolders, "Beta Two"),
              Describe(r));
        const std::string iniA = ReadOr(t.modsDir / "Alpha One" / "mod.ini"), iniB = ReadOr(t.modsDir / "Beta Two" / "mod.ini");
        Check("FU-INS-12 B1b-35 each generated mod.ini is named after its own folder",
              IniValue(iniA, "name") == "Alpha One" && IniValue(iniB, "name") == "Beta Two",
              "name A " + Vs(IniValue(iniA, "name"), "Alpha One") + " name B " + Vs(IniValue(iniB, "name"), "Beta Two"));
        std::string msg;
        const bool okA = ModInstall_RemoveFolder(t, "Alpha One", msg);
        const auto recs = ModInstall_Records(t.modsDir);
        const InstalledMod* rec = FindRecord(recs, 912);
        Check("FU-INS-13 B1b-56 removing one folder of a two-folder record: it goes, the other folder and the record stay",
              okA && !Exists(t.modsDir / "Alpha One") && Exists(t.modsDir / "Beta Two" / "item.bin") && rec &&
                  rec->mods == std::vector<std::string>{ "Beta Two" },
              "ok=" + std::to_string(okA) + " records " + RecordIds(recs) + " mods " + (rec ? Join(rec->mods) : std::string("<no record>")));
        // a second two-folder record; one of its folders is named in another case
        const InstallResult r2 = Install("FU-INS-14", arc / "two_more.zip", AFmt::Zip,
                                         { { "Delta Four/common.bin", "D4" }, { "Echo Five/item.bin", "E5" } }, MakeSource(913, "More Label"), t);
        const bool okD = r2.ok && ModInstall_RemoveFolder(t, "delta four", msg);
        const auto recs2 = ModInstall_Records(t.modsDir);
        const InstalledMod* rec2 = FindRecord(recs2, 913);
        Check("FU-INS-14 B1b-56 a folder named in another case is dropped from its record (the other stays)",
              okD && rec2 && rec2->mods == std::vector<std::string>{ "Echo Five" },
              "ok=" + std::to_string(okD) + " records " + RecordIds(recs2) + " mods " + (rec2 ? Join(rec2->mods) : std::string("<no record>")));
    }
    // B1b-33: an update takes the LAST record of the mod's id as the previous install;
    // B1b-52: the records file ends with a line feed
    {
        const InstallTargets t = fresh("dupes");
        WriteBytes(t.modsDir / "gamebanana.json",
                   "{\"records\":[{\"id\":930,\"file\":1,\"name\":\"Dup\",\"mods\":[\"First Name\"],\"textures\":[]},"
                   "{\"id\":930,\"file\":2,\"name\":\"Dup\",\"mods\":[\"Second Name\"],\"textures\":[]}]}");
        const InstallResult r = Install("FU-INS-15", arc / "dupes.zip", AFmt::Zip, { { "Fresh Folder/common.bin", "DUP" } },
                                        MakeSource(930, "Dup Label"), t);
        Check("FU-INS-15 B1b-33 the previous install is the last record of the id: its folder name is reused",
              r.ok && r.modFolders == std::vector<std::string>{ "Second Name" }, Describe(r));
        const std::string text = ReadOr(t.modsDir / "gamebanana.json");
        Check("FU-INS-16 B1b-52 the records file ends with a line feed", !text.empty() && text.back() == '\n', TextFacts(text));
    }
    // B1b-30: a BPS patch for a file the disc does not have is a code part only while its source
    // is under 64 MiB; a larger source is a whole-disc patch, refused without a converter
    {
        const InstallTargets t = fresh("bps");
        const InstallResult small = Install("FU-INS-17", arc / "small.zip", AFmt::Zip,
                                            { { "Small Bps/common.bin", "SB" }, { "Small Bps/tinysource.bps", BpsHeader(1u << 20) } },
                                            MakeSource(917, "Small Bps"), t);
        Check("FU-INS-17 B1b-30 a BPS with a 1 MiB source is a code part: ok, the rebuild note names it",
              small.ok && AnyContains(small.notes, { "tinysource.bps" }), Describe(small, { "tinysource.bps" }));
        const InstallResult big = Install("FU-INS-18", arc / "big.zip", AFmt::Zip,
                                          { { "Big Bps/common.bin", "BB" }, { "Big Bps/hugesource.bps", BpsHeader(100ull << 20) } },
                                          MakeSource(918, "Big Bps"), t);
        Check("FU-INS-18 B1b-30 a BPS with a 100 MiB source is not usable here: not ok, the message names it",
              !big.ok && Contains(big.message, "hugesource.bps") && !Exists(t.modsDir / "Big Bps"), Describe(big, { "hugesource.bps" }));
    }
    // B1b-36: a pack takes its own ID folder (not the running game's) and only tex1_ pictures
    {
        const InstallTargets t = fresh("packs");
        const InstallResult r = Install("FU-INS-19", arc / "pack.zip", AFmt::Zip,
                                        { { "Pal Pack/RENP8P/tex1_8x8_dddd4444_0.png", "PAL" }, { "Pal Pack/RENP8P/cover.png", "COVER" } },
                                        MakeSource(919, "Pal Textures"), t);
        const fs::path d = t.texturesDir / "RENP8P" / "Pal Textures";
        Check("FU-INS-19 B1b-36 the pack goes below its own ID folder",
              r.ok && r.textureFolders == std::vector<std::string>{ "RENP8P/Pal Textures" } && ReadOr(d / "tex1_8x8_dddd4444_0.png") == "PAL",
              Describe(r) + " tree: " + Join(ListTree(t.texturesDir)));
        Check("FU-INS-20 B1b-36 a picture without the tex1_ prefix is not placed in the pack", !Exists(d / "cover.png"),
              "tree: " + Join(ListTree(t.texturesDir)));
    }
    // B1b-31.3: Riivolution mods are refused
    {
        const InstallTargets t = fresh("riiv");
        const InstallResult r = Install("FU-INS-21", arc / "riiv.zip", AFmt::Zip,
                                        { { "Riiv Mod/common.bin", "R" }, { "riivolution/RiivMod.xml", "<wiidisc/>" } },
                                        MakeSource(921, "Riiv Label"), t);
        Check("FU-INS-21 B1b-31 a Riivolution XML: not ok, the message names the label, nothing placed",
              !r.ok && Contains(r.message, "Riiv Label") && !Exists(t.modsDir / "Riiv Mod"), Describe(r, { "Riiv Label" }));
    }
    // B1b-31.4: a .gct file is noted as cheat codes; B1b-30: mod.ini is never read as a settings
    // or codes file, whatever it mentions
    {
        const InstallTargets t = fresh("codes");
        const InstallResult r = Install("FU-INS-22", arc / "gct.zip", AFmt::Zip,
                                        { { "Gct Mod/common.bin", "G" }, { "codes/CHEATSQ.gct", "GCT" } }, MakeSource(922, "Gct Label"), t);
        Check("FU-INS-22 B1b-31 a .gct: ok, one note naming it", r.ok && r.notes.size() == 1 && AnyContains(r.notes, { "CHEATSQ.gct" }),
              Describe(r, { "CHEATSQ.gct" }));
        const InstallResult r2 = Install("FU-INS-23", arc / "modini.zip", AFmt::Zip,
                                         { { "Ini Mod/common.bin", "I" },
                                           { "Ini Mod/mod.ini", "[Mod]\nname = Ini Mod\ndescription = needs [Gecko] codes and a [Core] tweak\n" } },
                                         MakeSource(923, "Ini Label"), t);
        Check("FU-INS-23 B1b-30 mod.ini mentioning [Gecko] and [Core]: ok, no notes", r2.ok && r2.notes.empty(), Describe(r2));
    }
    // B1b-38: an archive picked from disk (mod id 0) leaves no install record, not even a file
    {
        const InstallTargets t = fresh("local");
        const InstallResult r = Install("FU-INS-24", arc / "local.zip", AFmt::Zip, { { "Local Mod/common.bin", "L" } }, MakeSource(0, "Local Label"), t);
        Check("FU-INS-24 B1b-38 a local archive installs without writing a records file",
              r.ok && !Exists(t.modsDir / "gamebanana.json"), Describe(r) + " mods: " + Join(ListNames(t.modsDir)));
    }
    // B1b-20: main.dol patches are never whole-image patches, even with a converter and an image
    // at hand; B1b-22: the job folder of a whole-image patch steps over a "patches" folder
    {
        InstallTargets t = fresh("image");
        auto si = std::make_shared<StandIn>();
        si->writes = { "files/common.bin" };
        t.imagePatch = Converter(si);
        t.discImage = g.root / "never_read.iso";
        const InstallResult r = Install("FU-INS-25", arc / "dolpatch.zip", AFmt::Zip, { { "Dol Mod/main.dol.xdelta", "XDELTA-DOL" } },
                                        MakeSource(925, "Dol Label"), t);
        Check("FU-INS-25 B1b-20 a main.dol patch with a converter set: the converter is not called, the patch is kept",
              r.ok && si->calls == 0 && ReadOr(t.modsDir / "Dol Mod" / "main.dol.xdelta") == "XDELTA-DOL",
              Describe(r) + " converter calls=" + std::to_string(si->calls));
        auto si2 = std::make_shared<StandIn>();
        si2->writes = { "files/common.bin" };
        t.imagePatch = Converter(si2);
        const InstallResult r2 = Install("FU-INS-26", arc / "jobdir.zip", AFmt::Zip, { { "Image Mod/patches/whole_game.xdelta", "XD" } },
                                         MakeSource(926, "Image Label"), t);
        const std::string outName = si2->jobs.empty() ? std::string("<no job>") : U8(si2->jobs.front().outDir.filename());
        Check("FU-INS-26 B1b-22 the job folder is the folder above patches/",
              r2.ok && si2->calls == 1 && outName == "Image Mod" && r2.modFolders == std::vector<std::string>{ "Image Mod" } &&
                  ReadOr(t.modsDir / "Image Mod" / "files" / "common.bin") == "JOB:whole_game.xdelta",
              Describe(r2) + " job folder " + Vs(outName, "Image Mod"));
    }
    // B1b-53: a record entry that fails the folder check gives a warning line (L11)
    {
        const InstallTargets t = fresh("l11");
        WriteBytes(t.modsDir / "gamebanana.json",
                   "{\"records\":[{\"id\":940,\"file\":1,\"name\":\"Warned\",\"mods\":[\"Fine Folder\",\"../fled_q7\"],\"textures\":[]}]}");
        const size_t mark = LogMark();
        const auto recs = ModInstall_Records(t.modsDir);
        const InstalledMod* rec = FindRecord(recs, 940);
        Check("FU-INS-27 B1b-53 the bad entry is dropped, the good one kept", rec && rec->mods == std::vector<std::string>{ "Fine Folder" },
              "records " + RecordIds(recs));
        Check("FU-INS-27 L11 a warning line names the dropped entry", LogHas(mark, 2, { "fled_q7" }),
              LogFacts(mark, { "fled_q7" }) + " warn: " + std::to_string(LogHas(mark, 2, { "fled_q7" })));
    }
    // B1b-54: a legacy section with id 0 starts no record
    {
        const InstallTargets t = fresh("legacy0");
        WriteBytes(t.modsDir / "Real Folder" / "x.bin", "x");
        WriteBytes(t.modsDir / "gamebanana.ini", "[0]\nname = Nobody\nmod = Zero Folder\n[950]\nname = Real\nfile = 5\nmod = Real Folder\n");
        const auto recs = ModInstall_Records(t.modsDir);
        Check("FU-INS-28 B1b-54 legacy [0] section: one record, for id 950 only", recs.size() == 1 && recs.front().modId == 950,
              "records " + RecordIds(recs));
    }
    // FOLLOWUPS line 78 (B1-fu3 item 1): the staging clean-up takes away <modsDir>/.staging only when it
    // is a folder; a plain file of that name stays as it was, with one warning line naming it
    {
        const InstallTargets t = fresh("stagingfile");
        WriteBytes(t.modsDir / ".staging", "USER FILE");
        const size_t mark = LogMark();
        const InstallResult r = Install("FU-INS-32", arc / "stagingfile.zip", AFmt::Zip, { { "common.bin", "S" } },
                                        MakeSource(980, "Staging Label"), t);
        Check("FU-INS-32 a plain file named .staging is still there with its bytes after an install",
              fs::is_regular_file(t.modsDir / ".staging") && ReadOr(t.modsDir / ".staging") == "USER FILE",
              Describe(r) + " mods: " + Join(ListNames(t.modsDir)));
        // a line names .staging itself when ".staging" is not followed by a separator (the failed
        // unpack may also warn about a path below it, .staging/<id>_<time>/..., which is not counted)
        auto namesStagingItself = [](const std::string& line) {
            for (size_t at = line.find(".staging"); at != std::string::npos; at = line.find(".staging", at + 1))
            {
                const size_t after = at + 8;
                if (after >= line.size() || (line[after] != '/' && line[after] != '\\')) return true;
            }
            return false;
        };
        size_t stagingWarnings = 0;
        {
            std::lock_guard lock(g_logLock);
            for (size_t i = mark; i < g_log.size(); i++) stagingWarnings += g_log[i].first == 2 && namesStagingItself(g_log[i].second);
        }
        Check("FU-INS-32 exactly one warning line names .staging itself", stagingWarnings == 1,
              "warnings naming it: " + std::to_string(stagingWarnings) + LogSince(mark));
        // the folder case is unchanged: an install with a usable modsDir leaves no .staging behind
        const InstallTargets t2 = fresh("stagingdir");
        const InstallResult r2 = Install("FU-INS-32", arc / "stagingdir.zip", AFmt::Zip, { { "common.bin", "S" } },
                                         MakeSource(981, "Staging Dir"), t2);
        Check("FU-INS-32 after a normal install no .staging folder is left", r2.ok && !Exists(t2.modsDir / ".staging"),
              Describe(r2) + " mods: " + Join(ListNames(t2.modsDir)));
        // warning lines since a mark that name .staging itself and contain a given text
        auto stagingWarningsWith = [&](size_t since, const std::string& text) {
            size_t count = 0;
            std::lock_guard lock(g_logLock);
            for (size_t i = since; i < g_log.size(); i++)
                count += g_log[i].first == 2 && namesStagingItself(g_log[i].second) &&
                         g_log[i].second.find(text) != std::string::npos;
            return count;
        };
        Check("FU-INS-32 the warning for a plain file says it is a file, not a folder",
              stagingWarningsWith(mark, "is a file, not a folder") == 1, LogSince(mark));
#ifndef _WIN32
        // B1-fu3 round 2 item 3: a symlink named .staging that leads to a folder is usable. Installs
        // unpack through it, it stays a link, its target keeps nothing of the install, and no warning.
        {
            const InstallTargets tl = fresh("staginglink");
            const fs::path target = tl.modsDir.parent_path() / "staging_target";
            fs::create_directories(target);
            std::error_code linkError;
            fs::create_directory_symlink(target, tl.modsDir / ".staging", linkError);
            const size_t linkMark = LogMark();
            const InstallResult rl = Install("FU-INS-34", arc / "staginglink.zip", AFmt::Zip, { { "common.bin", "L" } },
                                             MakeSource(982, "Staging Link"), tl);
            std::error_code statusError;
            const bool stillLink = fs::is_symlink(fs::symlink_status(tl.modsDir / ".staging", statusError));
            const bool targetEmpty = fs::is_directory(target) && fs::is_empty(target, statusError);
            Check("FU-INS-34 an install through a .staging link to a folder works and leaves the link and an empty target",
                  !linkError && rl.ok && rl.modFolders.size() == 1 && fs::is_directory(tl.modsDir / rl.modFolders.front()) &&
                      stillLink && targetEmpty,
                  Describe(rl) + " link=" + std::to_string(stillLink) + " empty=" + std::to_string(targetEmpty) +
                      " mods: " + Join(ListNames(tl.modsDir)));
            Check("FU-INS-34 a .staging link to a folder gives no warning naming .staging", stagingWarningsWith(linkMark, "") == 0,
                  LogSince(linkMark));
        }
        // a link to a file and a link whose target is gone: installs cannot use them; each is left
        // as it is, with one warning that says which it is
        {
            const InstallTargets tf = fresh("staginglinkfile");
            const fs::path fileTarget = tf.modsDir.parent_path() / "staging_file";
            WriteBytes(fileTarget, "F");
            std::error_code linkError;
            fs::create_symlink(fileTarget, tf.modsDir / ".staging", linkError);
            const size_t fileMark = LogMark();
            Install("FU-INS-34", arc / "staginglinkfile.zip", AFmt::Zip, { { "common.bin", "F" } }, MakeSource(983, "Link File"), tf);
            std::error_code statusError;
            Check("FU-INS-34 a .staging link to a file stays, with one warning naming it a link to something that is not a folder",
                  !linkError && fs::is_symlink(fs::symlink_status(tf.modsDir / ".staging", statusError)) &&
                      ReadOr(fileTarget) == "F" &&
                      stagingWarningsWith(fileMark, "a link to something that is not a folder") == 1 &&
                      stagingWarningsWith(fileMark, "") == 1,
                  LogSince(fileMark));

            const InstallTargets tb = fresh("staginglinkbroken");
            fs::create_symlink(tb.modsDir.parent_path() / "no_such_target", tb.modsDir / ".staging", linkError);
            const size_t brokenMark = LogMark();
            Install("FU-INS-34", arc / "staginglinkbroken.zip", AFmt::Zip, { { "common.bin", "B" } }, MakeSource(984, "Link Broken"), tb);
            Check("FU-INS-34 a broken .staging link stays, with one warning naming its target missing",
                  !linkError && fs::is_symlink(fs::symlink_status(tb.modsDir / ".staging", statusError)) &&
                      stagingWarningsWith(brokenMark, "a link whose target is missing") == 1 &&
                      stagingWarningsWith(brokenMark, "") == 1,
                  LogSince(brokenMark));
        }
#endif
    }
    // FOLLOWUPS line 68 (B1-fu3 item 4): after a multi-variant install the switched-on variant is the
    // first of that mod's variants in load order; the others follow it, switched off
    {
        const InstallTargets t = fresh("variants");
        WriteBytes(t.modsDir / "Other Mod" / "common.bin", "O");
        const InstallResult r = Install("FU-INS-33", arc / "variants.zip", AFmt::Zip,
                                        { { "Alpha One/common.bin", "A" }, { "Beta Two/common.bin", "B" }, { "Gamma Three/common.bin", "G" } },
                                        MakeSource(990, "Variant Label"), t);
        // a stale setting for a later variant, ahead of everything, must not keep it there
        std::vector<ModSetting> settings{ { r.modFolders.empty() ? std::string("Gamma Three") : r.modFolders.back(), true },
                                          { "Other Mod", true } };
        Mods_PlaceInstalledVariants(settings, r.modFolders);
        const std::vector<ModInfo> list = Mods_Scan({ t.modsDir }, settings, kGameId);
        auto position = [&](const std::string& folder) {
            for (size_t i = 0; i < list.size(); i++)
                if (list[i].folder == folder) return i;
            return list.size();
        };
        bool shape = r.ok && r.modFolders.size() == 3;
        size_t onCount = 0;
        for (const ModInfo& m : list) onCount += m.enabled && m.folder != "Other Mod";
        if (shape)
        {
            const size_t first = position(r.modFolders[0]);
            shape = first < list.size() && list[first].enabled && onCount == 1 && position("Other Mod") < first;
            for (size_t v = 1; v < r.modFolders.size(); v++)
            {
                const size_t at = position(r.modFolders[v]);
                shape = shape && at < list.size() && at > first && !list[at].enabled;
            }
        }
        std::string order;
        for (const ModInfo& m : list) order += (order.empty() ? "" : ", ") + m.folder + (m.enabled ? "(on)" : "(off)");
        Check("FU-INS-33 the switched-on variant comes first of its variants; the others follow, off", shape,
              Describe(r) + " order: " + order);
        // a first variant the settings already list keeps its place and its off choice
        std::vector<ModSetting> again{ { r.ok ? r.modFolders[0] : std::string("Alpha One"), false }, { "Other Mod", true } };
        Mods_PlaceInstalledVariants(again, r.modFolders);
        // (follow-up 147: it used to keep its off choice, so after an update no variant was on at all)
        Check("FU-INS-33 an already listed first variant keeps its place; the others follow it, off, and it ends up on",
              again.size() == 4 && again[0].enabled && again[0].folder == r.modFolders[0] && again[1].folder == "Other Mod" &&
                  !again[2].enabled && !again[3].enabled,
              "settings " + std::to_string(again.size()) + (again.empty() ? std::string() : " first on=" + std::to_string(again[0].enabled)));
        // follow-up 147: an update whose first variant (and the siblings) were all switched off: one is on afterwards
        {
            std::vector<ModSetting> allOff;
            for (const std::string& folder : r.modFolders) allOff.push_back({ folder, false });
            Mods_PlaceInstalledVariants(allOff, r.modFolders);
            size_t on = 0;
            for (const ModSetting& s : allOff) on += s.enabled;
            Check("FU-INS-147 variants all switched off before an update: afterwards exactly the first is on",
                  allOff.size() == 3 && on == 1 && allOff[0].enabled && allOff[0].folder == r.modFolders[0],
                  "settings " + std::to_string(allOff.size()) + ", on " + std::to_string(on));
        }
        // follow-up 145: removing a folder that is not there reports that nothing was removed
        {
            std::string missingMessage;
            const bool removed = ModInstall_RemoveFolder(t, "No Such Folder", missingMessage);
            Check("FU-INS-145 RemoveFolder of a folder that does not exist fails and says nothing was removed",
                  !removed && Contains(missingMessage, "nothing was removed") && Contains(missingMessage, "No Such Folder") &&
                      Exists(t.modsDir / "Other Mod"),
                  "result " + std::to_string(removed) + " message " + TextFacts(missingMessage, { "No Such Folder" }));
        }
        std::vector<ModSetting> single{ { "Other Mod", true } };
        Mods_PlaceInstalledVariants(single, { "Only One" });
        Check("FU-INS-33 one folder: the settings are left alone", single.size() == 1 && single[0].folder == "Other Mod",
              "settings " + std::to_string(single.size()));
    }
#ifndef _WIN32
    // B1b-36 with addendum 9 item 1: when the textures folder is on another file system the move
    // falls back to a copy that leaves the source in staging, so a later group whose pack covers
    // the same file still gets it
    {
        struct stat tmpStat{}, shmStat{};
        const fs::path shmBase = "/dev/shm";
        const bool otherFs = stat(g.root.c_str(), &tmpStat) == 0 && stat(shmBase.c_str(), &shmStat) == 0 && tmpStat.st_dev != shmStat.st_dev;
        if (!otherFs)
            std::printf("NOTE FU-INS-31 skipped: no /dev/shm on another file system than %s\n", U8(g.root).c_str());
        else
        {
            const fs::path texDir = shmBase / P("recomparch_mods_test_fu_" + U8(g.root.filename()));
            InstallTargets t = MakeTargets(g.root / "xfs" / "mods", texDir, kInsDisc);
            const InstallResult r = Install("FU-INS-31", arc / "xfs.zip", AFmt::Zip,
                                            { { "tex1_4x4_aaaa0001_0.png", "TOP-A" }, { "X/RENP8P/tex1_4x4_bbbb0002_0.png", "PAL-B" } },
                                            MakeSource(931, "Cross Pack"), t);
            Check("FU-INS-31 addendum 9: the game's own group keeps the sub-folders it walked",
                  r.ok && ReadOr(texDir / kGameId / "Cross Pack" / "tex1_4x4_aaaa0001_0.png") == "TOP-A" &&
                      ReadOr(texDir / kGameId / "Cross Pack" / "X" / "RENP8P" / "tex1_4x4_bbbb0002_0.png") == "PAL-B",
                  Describe(r) + " tree: " + Join(ListTree(texDir)));
            Check("FU-INS-31 addendum 9: the later group's target still receives the copied file",
                  ReadOr(texDir / "RENP8P" / "Cross Pack" / "tex1_4x4_bbbb0002_0.png") == "PAL-B", "tree: " + Join(ListTree(texDir)));
            std::error_code ec;
            fs::remove_all(texDir, ec);
        }
    }
    if (!PermissionsHold())
    {
        std::printf("NOTE FU-INS-29/30 skipped: running as root, chmod cannot make a folder undeletable\n");
        return;
    }
    // B1b-55: a removal that fails still drops the record
    {
        const InstallTargets t = fresh("stuck");
        const fs::path locked = t.modsDir / "Stuck Mod" / "locked";
        WriteBytes(locked / "keep.bin", "k");
        WriteBytes(t.modsDir / "gamebanana.json", "{\"records\":[{\"id\":960,\"file\":1,\"name\":\"Stuck\",\"mods\":[\"Stuck Mod\"],\"textures\":[]}]}");
        chmod(locked.c_str(), 0555);
        std::string msg;
        const bool removed = ModInstall_Remove(t, 960, msg);
        const auto recs = ModInstall_Records(t.modsDir);
        chmod(locked.c_str(), 0755);
        Check("FU-INS-29 B1b-55 removal fails (a folder stays) but the record is dropped", !removed && FindRecord(recs, 960) == nullptr,
              "removed=" + std::to_string(removed) + " records " + RecordIds(recs));
    }
    // B1b-35 with addendum 8 item 2: replacing an earlier install's folder logs L5 (info, the path,
    // "deleted" off Windows) before trying, so it is there when the replace then fails (M13)
    {
        const InstallTargets t = fresh("l5");
        const fs::path locked = t.modsDir / "Rep Mod" / "locked";
        WriteBytes(locked / "keep.bin", "k");
        WriteBytes(t.modsDir / "gamebanana.json", "{\"records\":[{\"id\":970,\"file\":1,\"name\":\"Rep\",\"mods\":[\"Rep Mod\"],\"textures\":[]}]}");
        chmod(locked.c_str(), 0555);
        const size_t mark = LogMark();
        const InstallResult r = Install("FU-INS-30", arc / "rep.zip", AFmt::Zip, { { "common.bin", "NEW" } }, MakeSource(970, "Rep Label"), t);
        chmod(locked.c_str(), 0755);
        Check("FU-INS-30 B1b-35 the replace fails: not ok, the message names the label", !r.ok && Contains(r.message, "Rep Label"),
              Describe(r, { "Rep Label" }));
        Check("FU-INS-30 L5 an info line names the earlier folder and says it is deleted", LogHas(mark, 1, { "Rep Mod", "deleted" }),
              LogFacts(mark, { "Rep Mod", "deleted" }) + " info: " + std::to_string(LogHas(mark, 1, { "Rep Mod", "deleted" })));
    }
#endif
}

// ---- scan: mod.ini, content root, roots, settings (B1c-1 to B1c-21) -------------------------------

static const ModInfo* ByFolder(const std::vector<ModInfo>& v, const std::string& folder)
{
    for (const ModInfo& m : v)
        if (m.folder == folder) return &m;
    return nullptr;
}

static std::string NativeU8(const fs::path& p)
{
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

static void TestFollowupScan()
{
    TempGroup g("fu_scan");
    const fs::path root = g.root / "mods";
    WriteBytes(root / "bom_mod" / "mod.ini", "\xEF\xBB\xBFtitle = Bomtitle\n");
    WriteBytes(root / "quote_mod" / "mod.ini", "version = \"\nauthor = \"Quoted Writer\"\n");
    WriteBytes(root / "keep_mod" / "mod.ini", "title = Keeper\ntitle =\n");
    WriteBytes(root / "semi_mod" / "mod.ini", "releases = RXXE01;" + kGameId + "\n");
    WriteBytes(root / "other_rel" / "mod.ini", "releases = RXXE01\n");
    WriteBytes(root / "eq_mod" / "mod.ini", "title = Left=Right\n");
    WriteBytes(root / "bare_mod" / "inner" / "item.bin", "BARE");
    WriteBytes(root / "two_ini" / "mod.ini", "title = DirIni\n");
    WriteBytes(root / "two_ini" / "files" / "mod.ini", "title = RootIni\n");
    WriteBytes(root / "two_ini" / "files" / "item.bin", "TWO");
    WriteBytes(root / "wrap_mod" / "inner" / "mod.ini", "title = InnerIni\n");
    WriteBytes(root / "wrap_mod" / "inner" / "files" / "item.bin", "WRAP");

    const std::vector<ModInfo> mods = Mods_Scan({ root }, {}, kGameId);
    auto title = [&](const std::string& folder) {
        const ModInfo* m = ByFolder(mods, folder);
        return m ? m->title : std::string("<no mod>");
    };
    Check("FU-SCAN-01 B1c-12 a UTF-8 byte order mark before the first key is skipped", title("bom_mod") == "Bomtitle",
          "title " + Vs(title("bom_mod"), "Bomtitle"));
    const ModInfo* q = ByFolder(mods, "quote_mod");
    Check("FU-SCAN-02 B1c-12 a value of one quote character stays as it is; a quoted value loses its quotes",
          q && q->version == "\"" && q->author == "Quoted Writer",
          q ? "version " + Vs(q->version, "\"") + " author " + Vs(q->author, "Quoted Writer") : std::string("no mod"));
    Check("FU-SCAN-03 B1c-12 a later empty value does not clear the key", title("keep_mod") == "Keeper", "title " + Vs(title("keep_mod"), "Keeper"));
    const ModInfo* semi = ByFolder(mods, "semi_mod");
    Check("FU-SCAN-04 B1c-13 ';' separates releases", semi && semi->forRelease && semi->releases.size() == 2,
          semi ? "forRelease=" + std::to_string(semi->forRelease) + " releases " + Join(semi->releases) : std::string("no mod"));
    Check("FU-SCAN-05 B1c-12 a value is split at the first '='", title("eq_mod") == "Left=Right", "title " + Vs(title("eq_mod"), "Left=Right"));
    const ModInfo* bare = ByFolder(mods, "bare_mod");
    Check("FU-SCAN-06 B1c-10 a sole inner folder without files/ or mod.ini is not descended into",
          bare && SamePath(bare->root, root / "bare_mod"), bare ? "root " + U8(bare->root) : std::string("no mod"));
    Check("FU-SCAN-07 B1c-12 mod.ini next to files/ wins over the one inside it", title("two_ini") == "DirIni", "title " + Vs(title("two_ini"), "DirIni"));
    const ModInfo* wrap = ByFolder(mods, "wrap_mod");
    Check("FU-SCAN-08 B1c-12 the third mod.ini place: the folder holding the content root",
          wrap && wrap->title == "InnerIni" && SamePath(wrap->root, root / "wrap_mod" / "inner" / "files"),
          wrap ? "title " + Vs(wrap->title, "InnerIni") + " root " + U8(wrap->root) : std::string("no mod"));
    const ModInfo* other = ByFolder(mods, "other_rel");
    const std::vector<ModInfo> anyGame = Mods_Scan({ root }, {}, "");
    const ModInfo* otherAny = ByFolder(anyGame, "other_rel");
    Check("FU-SCAN-09 B1c-13 an empty game ID accepts a mod made for another release",
          other && !other->forRelease && otherAny && otherAny->forRelease,
          "with ID: " + std::string(other ? std::to_string(other->forRelease) : "none") + " without: " +
              (otherAny ? std::to_string(otherAny->forRelease) : "none"));

    // settings: a repeated folder takes effect once; a setting with an empty name matches nothing
    const std::vector<ModInfo> ordered = Mods_Scan({ root }, { { "keep_mod", true }, { "KEEP_MOD", false }, { "", false } }, kGameId);
    Check("FU-SCAN-10 B1c-20 a repeated setting and an empty one change nothing beyond the first match",
          ordered.size() == mods.size() && !ordered.empty() && ordered.front().folder == "keep_mod" && ordered.front().enabled,
          "count " + std::to_string(ordered.size()) + " (want " + std::to_string(mods.size()) + ") first " + Folders(ordered));

    // two roots holding the same folder name in another case: the first root's folder is the mod
    WriteBytes(g.root / "r1" / "Dup Mod" / "mod.ini", "title = FirstDup\n");
    WriteBytes(g.root / "r2" / "dup mod" / "mod.ini", "title = SecondDup\n");
    const std::vector<ModInfo> dup = Mods_Scan({ g.root / "r1", g.root / "r2" }, {}, kGameId);
    Check("FU-SCAN-11 B1c-20 folder names are compared without regard to case across roots: one mod, from the first root",
          dup.size() == 1 && dup.front().title == "FirstDup", "mods " + Folders(dup));

    // roots: --mods first and alone, then the configured folder alone, else the default places
    const fs::path exeDir = g_selfExe.parent_path();
    Mods_SetDirOverride("");
    const std::vector<fs::path> roots = Mods_Roots("");
    size_t atMods = SIZE_MAX, atGame = SIZE_MAX;
    for (size_t i = 0; i < roots.size(); i++)
    {
        if (SamePath(roots[i], exeDir / "mods") && atMods == SIZE_MAX) atMods = i;
        if (SamePath(roots[i], exeDir / "game" / "mods") && atGame == SIZE_MAX) atGame = i;
    }
    Check("FU-SCAN-12 B1c-1 default roots: <program>/mods before <program>/game/mods", atMods != SIZE_MAX && atGame != SIZE_MAX && atMods < atGame,
          "index of mods " + Idx(atMods) + ", of game/mods " + Idx(atGame) + " of " + std::to_string(roots.size()));
    const std::string cfg = U8(g.root / "configured");
    const std::vector<fs::path> configured = Mods_Roots(cfg);
    Check("FU-SCAN-13 B1c-1 a configured folder is the only root", configured.size() == 1 && SamePath(configured.front(), g.root / "configured"),
          "roots " + std::to_string(configured.size()));
    Mods_SetDirOverride(U8(g.root / "override"));
    const std::vector<fs::path> overridden = Mods_Roots(cfg);
    Mods_SetDirOverride("");
    Check("FU-SCAN-14 B1c-1 the --mods folder is the only root, before a configured one",
          overridden.size() == 1 && SamePath(overridden.front(), g.root / "override"), "roots " + std::to_string(overridden.size()));
    std::error_code ec;
    if (Exists(exeDir / "mods") || Exists(exeDir / "game"))
        std::printf("NOTE FU-SCAN-15 skipped: %s already has a mods or game folder\n", U8(exeDir).c_str());
    else if (fs::create_directories(exeDir / "game" / "mods", ec), ec)
        std::printf("NOTE FU-SCAN-15 skipped: cannot make %s/game/mods\n", U8(exeDir).c_str());
    else
    {
        const fs::path mainDir = Mods_MainDir("");
        const bool same = SamePath(mainDir, exeDir / "game" / "mods");
        fs::remove_all(exeDir / "game", ec);   // only the folder this check made
        Check("FU-SCAN-15 B1c-2 the main folder is the first default root that exists", same, "main " + U8(mainDir));
    }
}

// ---- overlay: what a mod offers, its log lines, patches (B1c-30 to B1c-38) ------------------------

static void TestFollowupOverlay()
{
    TempGroup g("fu_overlay");
    const fs::path root = g.root / "mods";
    Mods_SetCacheDir(g.root / "cache");

    // B1c-33 metadata: pictures, readmes, hooks/ and the files of <dir>/patches never count as
    // unknown; a game file's name inside <dir>/patches is not a replacement
    {
        const fs::path m = root / "meta_mod";
        WriteBytes(m / "mod.ini", "title = Metafold\n");
        WriteBytes(m / "files" / "item.bin", "META");
        WriteBytes(m / "files" / "hooks" / "hookcode.cpp", "int x;");
        WriteBytes(m / "files" / "shotq.png", "PNG");
        WriteBytes(m / "files" / "README_first.txt", "hi");
        WriteBytes(m / "files" / "strayq.dat", "?");
        WriteBytes(m / "patches" / "memoq.txt", "note");
        WriteBytes(m / "patches" / "item2.bin", "RAW-IN-PATCHES");
        const std::vector<ModInfo> mods = Mods_Scan({ root }, {}, kGameId);
        const size_t mark = LogMark();
        const auto ov = Mods_BuildOverlay(mods, { "item.bin", "item2.bin" });
        const std::string line = LogText(mark, 1, { "Metafold", "strayq.dat" });
        Check("FU-SCAN-20 L17 the unknown-files line names the unknown file", !line.empty(), LogFacts(mark, { "Metafold", "strayq.dat" }));
        Check("FU-SCAN-20 B1c-33 hooks/, .png, readme and <dir>/patches files are not listed as unknown",
              !line.empty() && !Contains(line, "hookcode") && !Contains(line, "shotq") && !Contains(line, "README_first") && !Contains(line, "memoq"),
              "line len=" + std::to_string(line.size()) + " hookcode " + std::to_string(Contains(line, "hookcode")) + " shotq " +
                  std::to_string(Contains(line, "shotq")) + " README_first " + std::to_string(Contains(line, "README_first")) + " memoq " +
                  std::to_string(Contains(line, "memoq")));
        Check("FU-SCAN-21 B1c-31 a plain game file inside <dir>/patches replaces nothing", ov.count("item2.bin") == 0 && ov.count("item.bin") == 1,
              "overlay has item2.bin: " + std::to_string(ov.count("item2.bin")) + " item.bin: " + std::to_string(ov.count("item.bin")));
        fs::rename(m, g.root / "parked_meta");
    }
    // L17: at most five unknown paths are shown
    {
        for (int i = 1; i <= 6; i++) WriteBytes(root / "many_mod" / ("unk" + std::to_string(i) + ".dat"), "u");
        WriteBytes(root / "many_mod" / "mod.ini", "title = Manyfold\n");
        const std::vector<ModInfo> mods = Mods_Scan({ root }, {}, kGameId);
        const size_t mark = LogMark();
        Mods_BuildOverlay(mods, { "item.bin" });
        const std::string line = LogText(mark, 1, { "Manyfold", "unk1.dat" });
        Check("FU-SCAN-22 L17 five unknown paths shown, the sixth left out",
              Contains(line, "unk5.dat") && !Contains(line, "unk6.dat") && Contains(line, "6"),
              "line len=" + std::to_string(line.size()) + " unk5 " + std::to_string(Contains(line, "unk5.dat")) + " unk6 " +
                  std::to_string(Contains(line, "unk6.dat")));
        fs::rename(root / "many_mod", g.root / "parked_many");
    }
    // L15 (info, title, path, size), L16 (per mod, with its content root), L18 (winner once, the
    // others after it)
    {
        WriteBytes(root / "alpha_m" / "mod.ini", "title = Amberlight\n");
        WriteBytes(root / "alpha_m" / "top.bin", std::string(1234, 'a'));
        WriteBytes(root / "bravo_m" / "mod.ini", "title = Bluecrest\n");
        WriteBytes(root / "bravo_m" / "top.bin", std::string(77, 'b'));
        const std::vector<ModInfo> mods = Mods_Scan({ root }, {}, kGameId);
        const ModInfo* bravo = ByFolder(mods, "bravo_m");
        const size_t mark = LogMark();
        const auto ov = Mods_BuildOverlay(mods, { "top.bin" });
        Check("FU-SCAN-23 B1c-34 the first mod wins", ov.count("top.bin") && ov.at("top.bin").size == 1234, "entries " + std::to_string(ov.size()));
        Check("FU-SCAN-23 L15 an info line gives the winner's title, the disc path and the size", LogHas(mark, 1, { "Amberlight", "top.bin", "1234" }),
              LogFacts(mark, { "Amberlight", "top.bin", "1234" }) + " info: " + std::to_string(LogHas(mark, 1, { "Amberlight", "top.bin", "1234" })));
        Check("FU-SCAN-24 L16 an info line per mod names its title and content root",
              bravo && LogHas(mark, 1, { "Bluecrest", NativeU8(bravo->root) }), LogFacts(mark, { "Bluecrest" }));
        const std::string l18 = LogText(mark, 2, { "top.bin", "Amberlight", "Bluecrest" });
        Check("FU-SCAN-25 L18 the warning names the winner once and the other mod once",
              !l18.empty() && Occurrences(l18, "Amberlight") == 1 && Occurrences(l18, "Bluecrest") == 1,
              "line len=" + std::to_string(l18.size()) + " winner x" + std::to_string(Occurrences(l18, "Amberlight")) + " other x" +
                  std::to_string(Occurrences(l18, "Bluecrest")));
        fs::rename(root / "alpha_m", g.root / "parked_alpha");
        fs::rename(root / "bravo_m", g.root / "parked_bravo");
    }
    // B1c-32: two spellings of one disc path in the game's list: the first spelling is the key
    {
        WriteBytes(root / "spell_mod" / "data" / "item.bin", "SPELL");
        const std::vector<ModInfo> mods = Mods_Scan({ root }, {}, kGameId);
        const auto ov = Mods_BuildOverlay(mods, { "Data/Item.bin", "data/item.bin" });
        Check("FU-SCAN-26 B1c-32 the first spelling of a disc path is the overlay's key", ov.count("Data/Item.bin") == 1 && ov.count("data/item.bin") == 0,
              "first " + std::to_string(ov.count("Data/Item.bin")) + " second " + std::to_string(ov.count("data/item.bin")));
        fs::rename(root / "spell_mod", g.root / "parked_spell");
    }
    // L20: patches for a file whose installed copy is unknown are skipped with a warning naming it
    {
        WriteBytes(root / "lone_mod" / "lonely.bin.ips", Ips({ { 0, "LONE" } }));
        const std::vector<ModInfo> mods = Mods_Scan({ root }, {}, kGameId);
        const size_t mark = LogMark();
        const auto ov = Mods_BuildOverlay(mods, { "lonely.bin" });
        Check("FU-SCAN-27 L20 a warning line names the disc path; no overlay entry", LogHas(mark, 2, { "lonely.bin" }) && ov.empty(),
              LogFacts(mark, { "lonely.bin" }) + " warn: " + std::to_string(LogHas(mark, 2, { "lonely.bin" })) + " entries " + std::to_string(ov.size()));
        fs::rename(root / "lone_mod", g.root / "parked_lone");
    }
    // B1c-35/36: patches from <dir>/patches take part; queued patches apply in mod order
    {
        const fs::path discDir = g.root / "disc" / "files";
        const std::string base = Pattern(64, 0x5A);
        WriteBytes(discDir / "pq.bin", base);
        WriteBytes(root / "p_one" / "files" / "readme.md", "first");
        WriteBytes(root / "p_one" / "patches" / "pq.bin.ips", Ips({ { 0, "AAAA" }, { 8, "1111" } }));
        WriteBytes(root / "p_two" / "pq.bin.ips", Ips({ { 0, "BBBB" } }));
        const std::vector<ModInfo> mods = Mods_Scan({ root }, {}, kGameId);
        const auto ov = Mods_BuildOverlay(mods, { "pq.bin" }, discDir);
        const std::string got = ov.count("pq.bin") ? ReadOr(ov.at("pq.bin").host) : std::string("<no entry>");
        const std::string want = ApplyIps(ApplyIps(ApplyIps(base, 0, "AAAA"), 8, "1111"), 0, "BBBB");
        Check("FU-SCAN-28 B1c-35 the <dir>/patches patch is applied, then the later mod's patch on top",
              got == want, "mods " + Folders(mods) + " " + Diff(want, got));
        fs::rename(root / "p_one", g.root / "parked_p_one");
        fs::rename(root / "p_two", g.root / "parked_p_two");
    }
    Mods_SetCacheDir({});
}

// ---- overlay on Linux: names only a case-sensitive file system can hold (addenda 4 and 6) ---------

static void TestFollowupOverlayLinux()
{
#ifdef _WIN32
    std::printf("NOTE FU-SCAN-30..34 are Linux-only (backslash and case-twin file names, sparse files)\n");
#else
    TempGroup g("fu_overlay_linux");
    const fs::path root = g.root / "mods";
    Mods_SetCacheDir(g.root / "cache");
    WriteBytes(g.root / "probe" / "Case.bin", "A");
    WriteBytes(g.root / "probe" / "case.bin", "B");
    if (ReadOr(g.root / "probe" / "Case.bin") != "A")
    {
        std::printf("NOTE FU-SCAN-30..34 skipped: the temp folder is not case-sensitive\n");
        return;
    }
    auto scanOne = [&](const std::string& folder) {
        std::vector<ModInfo> all = Mods_Scan({ root }, {}, kGameId);
        std::vector<ModInfo> one;
        for (ModInfo& m : all)
            if (m.folder == folder) one.push_back(std::move(m));
        return one;
    };
    auto hostOf = [](const std::map<std::string, ModOverride>& ov, const std::string& discPath) {
        return ov.count(discPath) ? ov.at(discPath).host : fs::path();
    };

    // addendum 4 rule 1: a backslash inside a file name counts as a folder separator
    {
        WriteBytes(root / "bslash_mod" / "deep\\x.bin", "BACKSLASH");
        const auto ov = Mods_BuildOverlay(scanOne("bslash_mod"), { "deep/x.bin" });
        Check("FU-SCAN-30 addendum 4: the file named deep\\x.bin replaces deep/x.bin", ReadOr(hostOf(ov, "deep/x.bin")) == "BACKSLASH",
              "entries " + std::to_string(ov.size()));
    }
    // B1c-11 order and addendum 4 rule 4: one mod offering two spellings: the first in byte order
    // is used, and L18 names that mod as the winner and again among the others
    {
        WriteBytes(root / "twin_mod" / "mod.ini", "title = Geminid\n");
        WriteBytes(root / "twin_mod" / "Twin.bin", "UPPER");
        WriteBytes(root / "twin_mod" / "twin.bin", "LOWER");
        const size_t mark = LogMark();
        const auto ov = Mods_BuildOverlay(scanOne("twin_mod"), { "twin.bin" });
        Check("FU-SCAN-31 B1c-11 files sorted ascending: Twin.bin (first in byte order) is used", ReadOr(hostOf(ov, "twin.bin")) == "UPPER",
              "entries " + std::to_string(ov.size()));
        const std::string l18 = LogText(mark, 2, { "twin.bin", "Geminid" });
        Check("FU-SCAN-32 addendum 4: L18 names the one mod as winner and again among the others", Occurrences(l18, "Geminid") == 2,
              "line len=" + std::to_string(l18.size()) + " title x" + std::to_string(Occurrences(l18, "Geminid")));
    }
    // addendum 6 rule 1: equal relative paths: the nested d/x.bin counts, whichever was made first
    {
        WriteBytes(root / "nest_a" / "d\\x.bin", "FLAT");
        WriteBytes(root / "nest_a" / "d" / "x.bin", "NESTED");
        WriteBytes(root / "nest_b" / "d" / "x.bin", "NESTED");
        WriteBytes(root / "nest_b" / "d\\x.bin", "FLAT");
        const auto ovA = Mods_BuildOverlay(scanOne("nest_a"), { "d/x.bin" });
        const auto ovB = Mods_BuildOverlay(scanOne("nest_b"), { "d/x.bin" });
        Check("FU-SCAN-33 addendum 6: the nested file wins over the backslash name, in both creation orders",
              ReadOr(hostOf(ovA, "d/x.bin")) == "NESTED" && ReadOr(hostOf(ovB, "d/x.bin")) == "NESTED",
              "backslash first: " + U8(hostOf(ovA, "d/x.bin").filename()) + ", nested first: " + U8(hostOf(ovB, "d/x.bin").filename()));
    }
    // addendum 6 rule 2: L15 and L19 lines of one mod come in the order of its files
    {
        WriteBytes(root / "order_mod" / "mod.ini", "title = Orderly\n");
        WriteBytes(root / "order_mod" / "firstq.bin", "1st");
        WriteBytes(root / "order_mod" / "hugeq.bin", "");
        WriteBytes(root / "order_mod" / "thirdq.bin", "3rd");
        std::error_code ec;
        fs::resize_file(root / "order_mod" / "hugeq.bin", 0x100000001ull, ec);   // sparse: no disc space used
        if (ec)
            std::printf("NOTE FU-SCAN-34 skipped: cannot make a sparse 4 GiB file (%s)\n", ec.message().c_str());
        else
        {
            const size_t mark = LogMark();
            const auto ov = Mods_BuildOverlay(scanOne("order_mod"), { "firstq.bin", "hugeq.bin", "thirdq.bin" });
            const size_t a = LogIndex(mark, 1, { "Orderly", "firstq.bin" }), b = LogIndex(mark, 2, { "Orderly", "hugeq.bin" }),
                         c = LogIndex(mark, 1, { "Orderly", "thirdq.bin" });
            Check("FU-SCAN-34 addendum 6: L15, L19, L15 in file order; the oversized file is not used",
                  a != SIZE_MAX && b != SIZE_MAX && c != SIZE_MAX && a < b && b < c && ov.count("hugeq.bin") == 0,
                  "L15 first at " + Idx(a) + ", L19 at " + Idx(b) + ", L15 third at " + Idx(c));
            fs::resize_file(root / "order_mod" / "hugeq.bin", 0, ec);
        }
    }
    Mods_SetCacheDir({});
#endif
}

// ---- GameBanana: value rules and fields (B1d-10 to B1d-22) ----------------------------------------

static void TestFollowupGameBanana()
{
    // B1d-11: the size key empty -> _sFile; an empty base gives no URL
    {
        std::vector<GbMod> out;
        bool complete = false;
        const bool ok = Gb_ParseList(
            "{\"_aRecords\":[{\"_idRow\":11,\"_sModelName\":\"Mod\",\"_bHasFiles\":true,\"_aPreviewMedia\":{\"_aImages\":["
            "{\"_sBaseUrl\":\"https://img.example/ss\",\"_sFile220\":\"\",\"_sFile530\":\"\",\"_sFile\":\"whole.jpg\"},"
            "{\"_sBaseUrl\":\"\",\"_sFile530\":\"nobase.jpg\"}]}}]}",
            out, complete);
        const GbMod* m = out.empty() ? nullptr : &out.front();
        Check("FU-GB-01 B1d-11 an empty size key falls back to _sFile",
              ok && m && m->thumb == "https://img.example/ss/whole.jpg" && !m->images.empty() && m->images.front() == "https://img.example/ss/whole.jpg",
              m ? "thumb " + Vs(m->thumb, "https://img.example/ss/whole.jpg") : std::string("no mod"));
        Check("FU-GB-02 B1d-11 an empty base gives an empty URL", m && m->images.size() == 2 && m->images[1].empty(),
              m ? "images " + std::to_string(m->images.size()) + " second len " + (m->images.size() > 1 ? std::to_string(m->images[1].size()) : "-") : "no mod");
    }
    // B1d-20: a record without _bHasFiles true is left out
    {
        std::vector<GbMod> out;
        bool complete = false;
        Gb_ParseList("{\"_aRecords\":[{\"_idRow\":21,\"_sModelName\":\"Mod\",\"_bHasFiles\":false},{\"_idRow\":22,\"_sModelName\":\"Mod\"},"
                     "{\"_idRow\":23,\"_sModelName\":\"Mod\",\"_bHasFiles\":true}]}",
                     out, complete);
        Check("FU-GB-03 B1d-20 only the record with _bHasFiles true is kept", out.size() == 1 && out.front().id == 23,
              "mods " + std::to_string(out.size()));
    }
    // B1d-12: modified is the larger of the two times; likes/downloads kept when absent; the
    // category from _aCategory before _aRootCategory; images replaced, not appended
    {
        GbMod m;
        m.likes = 41;
        m.downloads = 42;
        m.images = { "https://old.example/one.jpg" };
        const bool ok = Gb_ParseDetails(
            "{\"_idRow\":31,\"_sModelName\":\"Mod\",\"_tsDateModified\":5000,\"_tsDateUpdated\":3000,"
            "\"_aCategory\":{\"_sName\":\"Leafcat\"},\"_aRootCategory\":{\"_sName\":\"Rootcat\"},"
            "\"_aPreviewMedia\":{\"_aImages\":[{\"_sBaseUrl\":\"https://img.example\",\"_sFile530\":\"new.jpg\"}]}}",
            m);
        Check("FU-GB-04 B1d-12 modified keeps the larger time when _tsDateUpdated is older", ok && m.modified == 5000,
              "modified " + std::to_string(m.modified));
        Check("FU-GB-05 B1d-12 likes and downloads keep their values when the keys are absent", m.likes == 41 && m.downloads == 42,
              "likes " + std::to_string(m.likes) + " downloads " + std::to_string(m.downloads));
        Check("FU-GB-06 B1d-12 _aCategory comes before _aRootCategory", m.category == "Leafcat", "category " + Vs(m.category, "Leafcat"));
        Check("FU-GB-07 B1d-12 images are replaced by the answer's list", m.images == std::vector<std::string>{ "https://img.example/new.jpg" },
              "images " + std::to_string(m.images.size()));
        // B1d-21: a second details read replaces the files
        const char* first = "{\"_idRow\":31,\"_aFiles\":[{\"_idRow\":301,\"_sDownloadUrl\":\"https://dl.example/301\",\"_tsDateAdded\":10}]}";
        const char* second = "{\"_idRow\":31,\"_aFiles\":[{\"_idRow\":302,\"_sDownloadUrl\":\"https://dl.example/302\",\"_tsDateAdded\":20}]}";
        Gb_ParseDetails(first, m);
        Gb_ParseDetails(second, m);
        Check("FU-GB-08 B1d-21 a second details read replaces the file list", m.files.size() == 1 && m.files.front().id == 302,
              "files " + std::to_string(m.files.size()));
    }
    // B1d-10 with addendum 1: numbers above the signed range wrap; fractions are dropped, also in
    // string fields
    {
        GbMod m;
        const bool ok = Gb_ParseDetails(
            "{\"_idRow\":41,\"_sVersion\":18446744073709551615,\"_tsDateAdded\":18446744073709551615,\"_nViewCount\":7.9,"
            "\"_sName\":2.75,\"_aFiles\":[{\"_idRow\":401,\"_sDownloadUrl\":\"https://dl.example/401\",\"_nFilesize\":18446744073709551615,"
            "\"_sVersion\":-3.9}]}",
            m);
        Check("FU-GB-09 addendum 1: a string field given 2^64-1 reads -1", ok && m.version == "-1", "version " + Vs(m.version, "-1"));
        Check("FU-GB-10 addendum 1: a number field given 2^64-1 reads -1 (size: its unsigned reading)",
              m.added == -1 && m.files.size() == 1 && m.files.front().size == UINT64_MAX,
              "added " + std::to_string(m.added) + " files " + std::to_string(m.files.size()));
        Check("FU-GB-11 B1d-10 a fractional number field drops the fraction (7.9 gives 7)", m.views == 7, "views " + std::to_string(m.views));
        Check("FU-GB-12 B1d-10 a string field given a fractional number prints its whole part",
              m.name == "2" && !m.files.empty() && m.files.front().version == "-3",
              "name " + Vs(m.name, "2") + (m.files.empty() ? std::string() : " file version " + Vs(m.files.front().version, "-3")));
    }
    // B1d-22: tag names in any case, CR and LF as spaces, the 10-character entity window
    {
        auto text = [](const std::string& html, const std::string& want, const std::string& id) {
            const std::string got = Gb_HtmlToText(html);
            Check(id + " HtmlToText(" + Q(html) + ")", got == want, "got " + Vs(got, want));
        };
        text("one<BR>two<LI>three", "one\ntwo\n- three", "FU-GB-13 B1d-22 upper-case tag names");
        text("left\rright", "left right", "FU-GB-14 B1d-22 a CR is a space");
        text("up\ndown", "up down", "FU-GB-15 B1d-22 an LF is a space");
        text("x&#00000065;y", "xAy", "FU-GB-16 B1d-22 an entity whose ';' is 10 characters after the '&' counts");
        text("x&#000000065;y", "x&#000000065;y", "FU-GB-16 B1d-22 one character further it is literal");
    }
}
