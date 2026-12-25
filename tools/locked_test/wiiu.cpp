// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_locked_test, the Wii U: a title's folder and disc images, with a disc key and with several games. All made up.
#include "locked_test.h"
#define RECOMP_WIIU_KEY_TEST   // (wiiu_plain.h's names for the encrypter below; the program's own module is built without it)
#include "../wiiu_key_test/make_wiiu.h"
#if RECOMP_PLAYER_KEYS
#include "install/wiiu_crypto.h"
namespace wiiu_test
{
void CbcEncrypt(const uint8_t key[16], uint8_t iv[16], uint8_t* data, size_t size) { wiiu_crypto::Aes128(key).CbcEncrypt(iv, data, data, size); }
void Sha1(const void* data, size_t size, uint8_t out[20]) { wiiu_crypto::Sha1::Of(data, size, out); }
}
#endif

using namespace locked_test;

void locked_test::WiiU()
{
    const fs::path root = Root() / "wiiu";
#if RECOMP_PLAYER_KEYS
    const Bytes common = ::MadeUp("locked common", 16);
    const auto make = [&](const std::string& seed, uint64_t id, const std::string& name) {
        Title t;
        t.common = common, t.titleKey = ::MadeUp(seed + " title key", 16), t.titleId = id;
        const std::string cos = "<app><argstr type=\"string\">own.rpx -a</argstr></app>", meta = "<menu><longname_en type=\"string\">" + name + "</longname_en></menu>";
        t.files = { { "code/cos.xml", 1, Bytes(cos.begin(), cos.end()) }, { "code/own.rpx", 1, ::MadeUp(seed + " rpx", 70000) }, { "code/zz.rpx", 1, ::MadeUp("zz", 100) },
                    { "content/data/level.bin", 2, ::MadeUp(seed + " level", 0xFC00 * 3 + 5) }, { "meta/meta.xml", 1, Bytes(meta.begin(), meta.end()) } };
        t.hashed = { false, false, true };
        Build(t);
        return t;
    };
    const Title one = make("one", 0x0005000010ABCD01ull, "Own One"), two = make("two", 0x0005000010ABCD02ull, "Own Two");
    const auto check = [&](const Installed& i, const Title& t) {
        return Good(i, t.files[1].data) && Read(i.to / "folder" / "content" / "data" / "level.bin") == t.files[3].data && Rom_MainFile(i.to).filename() == "own.rpx";
    };
    // ---- a title's folder: its name is the game's
    const fs::path title = root / "Own Folder (EU)" / "title.tmd";
    WriteNus(one, title.parent_path());
    CHECK(LockedGame_Is(title) && Install_GameTitle(title) == "Own Folder" && Install_GameId(title).size() == 12 && NamesKey(title) == "Wii U");
    CHECK(WantsKey(Install(title), PlayerKey::WiiU));
    CHECK(SaveKeys(PlayerKey::WiiU, Keys(::MadeUp("another", 16))) && Failed(Install(title), "don't open this game"));
    CHECK(SaveKeys(PlayerKey::WiiU, Keys(common)) && NamesKey(title).empty());
    Installed i = Install(title);
    CHECK(check(i, one) && !Holds(i.to, common) && !Holds(i.to, one.titleKey));
    i = Install(title, {}, true);
    CHECK(i.result == InstallResult::Canceled && i.done == 0);   // (stopped before the first file, not only behind the last)
    fs::remove(title.parent_path() / "title.tik");
    CHECK(Failed(Install(title), "title.tik"));
    // ---- a disc: its own key, asked for, or beside it
    const Bytes disc_key = ::MadeUp("disc key", 16), image = BuildDisc(one, disc_key);
    const fs::path wud = Write(root / "disc" / "Own Disc.wud", image), wux = Write(root / "packed" / "Own Disc.wux", BuildWux(image));
    CHECK(LockedGame_Is(wud) && LockedGame_Is(wux));
    CHECK(Failed(Install(wud), "needs its own disc key", InstallNeeds::DiscKey));
    InstallAnswers answer;
    answer.discKey = Write(root / "keys" / "a.key", ::MadeUp("another disc", 16));
    CHECK(Failed(Install(wud, answer), "doesn't open this disc image", InstallNeeds::DiscKey));
    answer.discKey = Write(root / "keys" / "none.key", Bytes(100, 'x'));
    CHECK(Failed(Install(wud, answer), "doesn't hold a disc key", InstallNeeds::DiscKey));
    std::string list = "# made up\n00112233445566778899AABBCCDDEEFF\n";   // (a list: the second one fits)
    for (uint8_t b : disc_key) list += HexDigit(b >> 4), list += HexDigit(b);
    answer.discKey = Write(root / "keys" / "list.txt", Bytes(list.begin(), list.end()));
    {
        Watch watch({ common, disc_key, one.titleKey, Hex(common, true), Hex(disc_key, true), Hex(disc_key, false) });
        watch.Start();
        i = Install(wud, answer);
        CHECK(watch.Left() == 0);
    }
    CHECK(check(i, one) && !Holds(i.to, disc_key));
    Write(root / "packed" / "Own Disc.key", disc_key);
    CHECK(check(Install(wux), one));
    // ---- a disc with two games: asked which, and each is a game of its own
    const fs::path both = Write(root / "both" / "Both.wud", BuildDisc({ &one, &two }, disc_key));
    Write(root / "both" / "Both.key", disc_key);
    i = Install(both);
    CHECK(Failed(i, "more than one game", InstallNeeds::Title) && i.question.titles.size() == 2);
    if (i.question.titles.size() == 2)
    {
        InstallAnswers first, second;
        first.title = i.question.titles[0].first, first.titleName = i.question.titles[0].second;
        second.title = i.question.titles[1].first, second.titleName = i.question.titles[1].second;
        const Installed a = Install(both, first), b = Install(both, second);
        RomInfo info;
        CHECK(check(a, one) && check(b, two) && a.to.filename() != b.to.filename() && Rom_ReadInstall(b.to, info) && info.title == "Own Two");
        // installed again into its own folder, as the hub does for a damaged game: the disc's right game is taken, and nothing is asked
        const auto again = [&](const fs::path& image, const fs::path& to) {
            Installed got;
            InstallProgress progress;
            got.result = Install_Run(image, to, progress, got.error, true, &got.to);
            got.question = progress.question, got.done = progress.done, got.total = progress.total;
            return got;
        };
        Write(b.to / "folder" / "code" / "own.rpx", Bytes(10, 1));
        const Installed c = again(both, b.to);
        CHECK(check(c, two) && c.to == b.to && Rom_ReadInstall(c.to, info) && info.title == "Own Two");
        CHECK(check(again(both, a.to), one));
        // another disc into that folder: refused, and the game there stays; without the disc's key that is asked for first
        const Installed d = again(root / "packed" / "Own Disc.wux", b.to);
        CHECK(d.result == InstallResult::WrongVersion && d.error.find("another game") != std::string::npos && check(again(both, b.to), two));
        fs::rename(root / "both" / "Both.key", root / "both" / "Both.away");
        const Installed e = again(both, b.to);
        CHECK(e.result != InstallResult::Ok && e.question.what == InstallNeeds::DiscKey && Read(Rom_MainFile(b.to)) == two.files[1].data);
        fs::rename(root / "both" / "Both.away", root / "both" / "Both.key");
    }
    // ---- an update's folder is no game
    WriteNus(make("update", 0x0005000E10ABCD01ull, "Update"), root / "Update");
    CHECK(!LockedGame_Is(root / "Update" / "title.tmd") && Install_GameId(root / "Update" / "title.tmd").empty());
    // ---- a title without a program
    Title bare = make("bare", 0x0005000010ABCD03ull, "Bare");
    bare.files.erase(bare.files.begin() + 1, bare.files.begin() + 3);
    Build(bare);
    WriteNus(bare, root / "Bare");
    CHECK(Failed(Install(root / "Bare" / "title.tmd"), "no program to start"));
    NoKeys();
#else
    Bytes wud(0x10010, 0);
    Put32(wud, 0x10000, 0xCC549EB9);
    const fs::path image = Write(root / "Locked.wud", wud);
    CHECK(!LockedGame_Is(image) && Install_GameId(image).empty() && Install_OpenError(image).find("this Wii U file can't be installed") != std::string::npos);
#endif
}
