// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_minidump_test: the player's folder and name taken out of a minidump and out of texts
// (runtime/minidump_private.h).
//  * Made-up dumps, byte by byte: the lists of files (names and debug files shortened in place, debug IDs
//    and everything around them untouched), text in the stacks in every spelling, what must stay, and
//    broken files, which are refused.
//  * Texts (logs, config.ini): each way a name can be written, what must stay, and that a second time changes
//    nothing.
//  * Windows only: a real minidump, written by a copy of this program running in a made-up user folder
//    with spaces and letters of several alphabets in its name: the name is in it before and nowhere
//    after, Windows' own reader still reads it, and no register or code address on a stack changed.
// Usage: recomparch_minidump_test (no arguments). Exits non-zero if a check failed.
#include "minidump_private.h"

#include "../test_harness/test_harness.h"

#include <atomic>
#include <chrono>
#include <cstring>
#ifdef _WIN32
#include <windows.h>
#include <dbghelp.h>
#include <shellapi.h>
#endif

namespace fs = std::filesystem;
using namespace std::string_literals;
using Bytes = std::vector<uint8_t>;

// ---------------------------------------------------------------- made-up dumps
static void Put(Bytes& d, const void* p, size_t n) { d.insert(d.end(), (const uint8_t*)p, (const uint8_t*)p + n); }
static void Put32(Bytes& d, uint32_t v) { Put(d, &v, 4); }
static void Set32(Bytes& d, size_t at, uint32_t v) { std::memcpy(d.data() + at, &v, 4); }
static void PutW(Bytes& d, const std::u16string& s) { Put(d, s.data(), s.size() * 2); }
static void PutA(Bytes& d, const std::string& s) { Put(d, s.data(), s.size()); }

template <class S> static size_t Find(const Bytes& d, const S& s)
{
    const auto* p = (const uint8_t*)s.data();
    auto it = std::search(d.begin(), d.end(), p, p + s.size() * sizeof(s[0]));
    return it == d.end() ? std::string::npos : (size_t)(it - d.begin());
}
template <class S> static bool Has(const Bytes& d, const S& s) { return Find(d, s) != std::string::npos; }

static const std::u16string kName = u"Zo\u00EB \u0141u\u00E7 \u03A9mega";
static const std::string kName8 = (const char*)u8"Zo\u00EB \u0141u\u00E7 \u03A9mega";

static PrivateNames Names()
{
    PrivateNames p;
    p.folders = { u"C:\\Users\\" + kName, u"C:\\Users\\ZOLU~1" };
    p.names = { kName, u"ZOLU~1", u"GAMING-PC", u"Al" };
    return p;
}

// A dump with one loaded file, one unloaded one, and `text` as the rest
static Bytes Dump(const std::u16string& loaded, const std::string& debugFile, const std::u16string& unloaded, const Bytes& text)
{
    Bytes d;
    PutA(d, "MDMP");
    for (uint32_t v : { 0xA793u, 2u, 32u, 0u, 0u, 0u, 0u }) Put32(d, v);   // version, 2 streams, directory at 32
    const size_t dir = d.size();
    d.resize(d.size() + 24);
    auto string = [&](const std::u16string& s) {
        const uint32_t at = (uint32_t)d.size();
        Put32(d, (uint32_t)s.size() * 2);
        PutW(d, s + u'\0');
        return at;
    };
    const uint32_t name1 = string(loaded), name2 = string(unloaded), cv = (uint32_t)d.size();
    PutA(d, "RSDS0123456789abcdef");
    Put32(d, 1);
    PutA(d, debugFile + '\0');
    const uint32_t cvSize = (uint32_t)d.size() - cv, list = (uint32_t)d.size();
    Put32(d, 1);
    d.resize(d.size() + 108, 0xCD);
    Set32(d, list + 4 + 20, name1);
    Set32(d, list + 4 + 76, cvSize);
    Set32(d, list + 4 + 80, cv);
    const uint32_t list2 = (uint32_t)d.size();
    for (uint32_t v : { 12u, 24u, 1u }) Put32(d, v);
    d.resize(d.size() + 24, 0xCD);
    Set32(d, list2 + 12 + 20, name2);
    uint32_t streams[6] = { 4, 112, list, 14, 36, list2 };
    std::memcpy(d.data() + dir, streams, 24);
    Put(d, text.data(), text.size());
    return d;
}

static Bytes Cleaned(Bytes d)
{
    const size_t size = d.size();
    std::string why;
    CHECK(Minidump_MakePrivate(d, Names(), why));
    CHECK(d.size() == size);
    return d;
}

static void FileLists()
{
    const std::u16string folder = u"C:\\Users\\" + kName + u"\\Games\\";
    const Bytes before = Dump(folder + u"RecompArch.exe", "D:\\work\\RecompArch.pdb", folder + u"old.dll", {});
    const Bytes after = Cleaned(before);
    CHECK(!Has(after, kName));
    // each name now stands where its path did, with its new length before it
    for (const std::u16string& f : { std::u16string(u"RecompArch.exe"), std::u16string(u"old.dll") })
    {
        const size_t was = Find(before, folder + f), is = Find(after, f);
        CHECK(is == was);
        uint32_t length = 0;
        std::memcpy(&length, after.data() + is - 4, 4);
        CHECK(length == f.size() * 2);
    }
    CHECK(Has(after, std::string("RSDS0123456789abcdef\1\0\0\0RecompArch.pdb\0", 39)));
    CHECK(!Has(after, std::string("work")));
    // Windows' own files keep their path
    const std::u16string own = u"C:\\Windows\\System32\\ntdll.dll";
    CHECK(Has(Cleaned(Dump(own, "ntdll.pdb", own, {})), own));
}

static void Texts()
{
    auto after = [](const Bytes& text) {
        Bytes d = Cleaned(Dump(u"a.exe", "a.pdb", u"b.dll", text));
        return Bytes(d.end() - (ptrdiff_t)text.size(), d.end());
    };
    auto wide = [&](const std::u16string& s, size_t shift = 0) {
        Bytes t(shift, 0x11);
        PutW(t, s);
        Bytes r = after(t);
        std::u16string out(s.size(), u' ');
        std::memcpy(out.data(), r.data() + shift, s.size() * 2);
        return out;
    };
    auto narrow = [&](const std::string& s) {
        Bytes t;
        PutA(t, s);
        Bytes r = after(t);
        return std::string(r.begin(), r.end());
    };
    const std::u16string folderGone(9 + kName.size(), u'~'), nameGone(kName.size(), u'~');
    CHECK(wide(u"C:\\Users\\" + kName + u"\\x.log") == folderGone + u"\\x.log");
    CHECK(wide(u"C:\\Users\\" + kName + u"\\x.log", 3) == folderGone + u"\\x.log");   // (at an odd address)
    CHECK(wide(u"c:/users/" + kName + u"/x") == folderGone + u"/x");
    CHECK(wide(u"C:\\\\Users\\\\" + kName + u"\\\\x") == u"~~" + folderGone + u"\\\\x");
    CHECK(wide(u"C:\\Users\\zolu~1\\x") == std::u16string(15, u'~') + u"\\x");
    CHECK(wide(u"rs\\" + kName + u"\\App") == u"rs\\" + nameGone + u"\\App");
    CHECK(wide(u"=" + kName + u"\0"s) == u"=" + nameGone + u"\0"s);
    CHECK(wide(u"D:\\Users\\Bob Q\\x") == u"D:\\Users\\~~~~~\\x");                    // anyone's
    CHECK(wide(u"C:\\Users\\" + kName + u"ine B\\x") == folderGone + u"~~~~~\\x");         // (starts like the player's)
    CHECK(narrow("C:\\Users\\" + kName8 + "ine\\x") == std::string(12 + kName8.size(), '~') + "\\x");
    CHECK(wide(u"X=gaming-pc;") == u"X=~~~~~~~~~;");
    CHECK(narrow("C:\\Users\\" + kName8 + "\\x") == std::string(9 + kName8.size(), '~') + "\\x");
    CHECK(narrow("USERNAME=" + kName8 + ";") == "USERNAME=" + std::string(kName8.size(), '~') + ";");
    CHECK(narrow("COMPUTERNAME=GAMING-PC") == "COMPUTERNAME=~~~~~~~~~");
#ifdef _WIN32   // (letters beyond ASCII in another case: Windows' table)
    CHECK(wide(u"C:\\USERS\\ZO\u00CB \u0141U\u00C7 \u03A9MEGA\\x") == folderGone + u"\\x");
    CHECK(narrow((const char*)u8"c:\\users\\zo\u00EB \u0142u\u00E7 \u03C9mega\\x") == std::string(9 + kName8.size(), '~') + "\\x");
#endif
    // anyone's folder whatever stands before \Users\: in a real Windows dump (1 in 6) four letters of a name stayed
    // after ":\Users\" whose drive letter had been written over, with 0003 0000 0001 after them; this is that case
    CHECK(wide(u"\x0001:\\Users\\Kpqr\x0003\0\x0001"s) == u"\x0001:\\Users\\~~~~\x0003\0\x0001"s);
    CHECK(narrow("\x01:\\Users\\Kpqr\x03\0\x01"s) == "\x01:\\Users\\~~~~\x03\0\x01"s);
    for (size_t shift = 0; shift < 8; shift++)   // (at every address)
    {
        CHECK(wide(u"\0:\\Users\\Kpqr\x0003"s, shift) == u"\0:\\Users\\~~~~\x0003"s);
        CHECK(wide(u"?:\\USERS\\Bob Q\\x", shift) == u"?:\\USERS\\~~~~~\\x");
        CHECK(wide(u"\\users\\bob", shift) == u"\\users\\~~~");                         // (no colon at all)
    }
    CHECK(narrow("\\\\PC\\Users\\Bob\\x /mnt/c/Users/Bob/x") == "\\\\PC\\Users\\~~~\\x /mnt/c/Users/~~~/x");
    CHECK(wide(u"\\Users\\B\\x") == u"\\Users\\~\\x");                                    // a one-letter name
    const std::u16string longName(255, u'q');                                            // the longest a folder can have
    CHECK(wide(u"\\Users\\" + longName + u"\\x") == u"\\Users\\" + std::u16string(255, u'~') + u"\\x");
    CHECK(narrow("\\Users\\" + std::string(255, 'q') + "\\x") == "\\Users\\" + std::string(255, '~') + "\\x");
    // at the edges of the dump: the name its last bytes, and one cut off in the middle of its last UTF-16 character
    CHECK(wide(u"\\Users\\Kpqr") == u"\\Users\\~~~~");
    CHECK(narrow("\\Users\\Kpqr") == "\\Users\\~~~~");
    {
        Bytes t;
        PutW(t, u"\\Users\\Kpqr");
        t.push_back('e');
        const Bytes r = after(t);
        CHECK(r.back() == '~' && !Has(r, std::u16string(u"Kpqr")));
    }
    // Wine's and Linux's home folders, but not a game's own files\Home\...
    CHECK(wide(u"Z:\\Home\\Bob\\x /home/bob/x") == u"Z:\\Home\\~~~\\x /home/~~~/x");
    CHECK(narrow("/home/bob/x") == "/home/~~~/x");
    CHECK(wide(u"files\\Home\\menu.arc") == u"files\\Home\\menu.arc");
    CHECK(narrow("files\\Home\\menu.arc") == "files\\Home\\menu.arc");
    // Linux's removable disks (also under Wine), but not a game's own data/media/ or files\Media\...
    CHECK(narrow("/media/bob/usb /run/media/bob/usb Z:\\media\\bob\\x") == "/media/~~~/usb /run/media/~~~/usb Z:\\media\\~~~\\x");
    CHECK(wide(u"/run/media/bob/usb") == u"/run/media/~~~/usb");
    CHECK(wide(u"data/media/intro.bik files\\Media\\x") == u"data/media/intro.bik files\\Media\\x");
    CHECK(narrow("data/media/intro.bik files\\Media\\x") == "data/media/intro.bik files\\Media\\x");
    // a console game's own media and home folders after its drive's colon (original Xbox d:, 360 game:), and
    // relative paths, doubled or JSON-doubled separators, and a word that only ends in "run"
    for (const char* same : { "d:\\media\\x.wmv", "D:\\Media\\x.wmv", "game:\\media\\bgm.xma", "GAME:\\MEDIA\\BGM.XMA",
                              "./media/x", "..\\media\\x", "data//media/x", "data\\\\media\\\\x", "rerun/media/x",
                              "game:\\home\\x", "game:\\Home\\x", "hdd1:/home/x", "Z_:\\media\\x", "xz:\\media\\x" })
    {
        const std::string n8 = same;
        CHECK(narrow(n8) == n8);
        CHECK(wide(std::u16string(n8.begin(), n8.end())) == std::u16string(n8.begin(), n8.end()));
    }
    // but still: Wine's Z: in either case, quoted, doubled separators at a path's start, /run//media/, WSL's home
    CHECK(narrow("z:\\media\\bob\\x \"/media/bob/x\" //media/bob/x /run//media/bob/x \\\\wsl$\\Debian\\home\\bob\\x") ==
          "z:\\media\\~~~\\x \"/media/~~~/x\" //media/~~~/x /run//media/~~~/x \\\\wsl$\\Debian\\home\\~~~\\x");
    CHECK(wide(u"\\\\?\\Z:\\MEDIA\\Bob\\x (/media/bob/x)") == u"\\\\?\\Z:\\MEDIA\\~~~\\x (/media/~~~/x)");
    // and as an address: the colon of file:/// or smb:// is a scheme's, not a drive's (but d:\\media\\ stays, above)
    for (const char* link : { "file:///home/", "FILE:///home/", "file:///media/", "file:///run/media/",
                              "file://localhost/home/", "smb://srv/home/" })
    {
        const std::string in = std::string(link) + "bob/x", out = std::string(link) + "~~~/x";
        CHECK(narrow(in) == out);
        CHECK(wide(std::u16string(in.begin(), in.end())) == std::u16string(out.begin(), out.end()));
    }
    for (const char* same : { "d:\\\\media\\\\x.wmv", "game:\\\\home\\\\x" })
    {
        const std::string n8 = same;
        CHECK(narrow(n8) == n8);
        CHECK(wide(std::u16string(n8.begin(), n8.end())) == std::u16string(n8.begin(), n8.end()));
    }
    // older Windows' folder name, still a link to Users
    CHECK(wide(u"C:\\Documents and Settings\\Bob Q\\x") == u"C:\\Documents and Settings\\~~~~~\\x");
    CHECK(narrow("\x01:\\documents and settings\\Bob\\x"s) == "\x01:\\documents and settings\\~~~\\x"s);
    // a work OneDrive's organisation, up to the next separator; a private OneDrive has none
    CHECK(wide(u"\\OneDrive - Contoso, Ltd.\\x") == u"\\OneDrive - ~~~~~~~~~~~~~\\x");
    CHECK(narrow("/onedrive - Contoso/x \\OneDrive\\y") == "/onedrive - ~~~~~~~/x \\OneDrive\\y");
    // paths written as an address (a file:// link, a URL in memory)
    CHECK(narrow("file:///C%3A%5CUsers%5CBob%20Q%5Cx C%3a%2fusers%2fBob%2fx") == "file:///C%3A%5CUsers%5C~~~~~~~%5Cx C%3a%2fusers%2f~~~%2fx");
    CHECK(wide(u"C%3A%5CUsers%5CBob%5Cx") == u"C%3A%5CUsers%5C~~~%5Cx");
    CHECK(narrow("%5CUsers%2FBob%5Cx %2fusers%5cBob") == "%5CUsers%2F~~~%5Cx %2fusers%5c~~~");   // (the two kinds mixed)
    // the player's names before anybody's folder: in Japanese and Chinese code pages (932, 936, 950) a letter's
    // second byte can be 0x5C, a backslash (e.g. 83 5C). A name with a backslash in it stands for that here: hiding
    // anybody's folder first blanked only its first part, and then the name was no longer found to hide its rest
    {
        PrivateNames dbcs;
        dbcs.names = { u"Ab\\Cdef" };
        auto cleanedBy = [](const PrivateNames& who, const Bytes& text) {
            Bytes d = Dump(u"a.exe", "a.pdb", u"b.dll", text);
            std::string why;
            CHECK(Minidump_MakePrivate(d, who, why));
            return Bytes(d.end() - (ptrdiff_t)text.size(), d.end());
        };
        Bytes w, n;
        PutW(w, u"\\Users\\Ab\\Cdef\\x");
        PutA(n, "\\Users\\Ab\\Cdef\\x");
        Bytes wantW, wantN;
        PutW(wantW, u"\\Users\\~~~~~~~\\x");
        PutA(wantN, "\\Users\\~~~~~~~\\x");
        CHECK(cleanedBy(dbcs, w) == wantW);
        CHECK(cleanedBy(dbcs, n) == wantN);
#ifdef _WIN32
        if (GetACP() == 932)   // (the real thing, where the system's code page is Japanese)
        {
            PrivateNames sora;
            sora.names = { u"\u30BD\u30E9" };   // (83 5C 83 89 in code page 932)
            CHECK(cleanedBy(sora, Bytes{ '\\', 'U', 's', 'e', 'r', 's', '\\', 0x83, 0x5C, 0x83, 0x89, '\\', 'x' }) ==
                  Bytes({ '\\', 'U', 's', 'e', 'r', 's', '\\', '~', '~', '~', '~', '\\', 'x' }));
        }
#endif
    }
    // a two-letter name: in a path yes, alone or inside a word no
    CHECK(wide(u"\\Al\\") == u"\\~~\\");
    CHECK(wide(u"(Al)") == u"(Al)");
    CHECK(wide(u"Alpha\\GAMING-PCs") == u"Alpha\\GAMING-PCs");
    CHECK(narrow("\\Al\\ Al GAMING") == "\\Al\\ Al GAMING");
    // bytes that aren't text stay as they are
    Bytes noise;
    for (uint32_t i = 0, x = 1; i < 200000; i++) noise.push_back((uint8_t)((x = x * 1664525u + 1013904223u) >> 24));
    CHECK(after(noise) == noise);
}

// Texts of a report: a player "Max" on the computer MAXPC-7, and one with letters beyond ASCII
static void TextFiles()
{
    PrivateNames max;
    max.folders = { u"C:\\Users\\Max" };
    max.names = { u"MAXPC-7", u"Max" };
    auto is = [](const PrivateNames& who, const std::string& text, const std::string& want) {
        const std::string got = Text_MakePrivate(text, who);
        if (got != want) std::printf("%s\n  became   %s\n  expected %s\n", text.c_str(), got.c_str(), want.c_str());
        CHECK(got == want);
        CHECK(Text_MakePrivate(got, who) == got);
    };
    // the player's folder, in every spelling
    is(max, "open C:\\Users\\Max\\x.log", "open ~\\x.log");
    is(max, "c:/users/max/x C:\\\\Users\\\\Max\\\\x", "~/x ~\\\\x");
    is(max, "C:\\Users\\Max", "~");
    is(max, "'C:\\Users\\Max' (C:\\Users\\Max), \"C:\\Users\\Max\"", "'~' (~), \"~\"");
    is(max, "\\\\?\\C:\\Users\\Max\\x", "\\\\?\\~\\x");
    // somebody whose name only starts the same, and anybody else
    is(max, "C:\\Users\\Maxine\\x", "C:\\Users\\<user>\\x");
    is(max, "C:\\Users\\Max Q. Public\\x", "C:\\Users\\<user>\\x");
    is(max, "D:\\Users\\Miles O'Brien\\x", "D:\\Users\\<user>\\x");
    is(max, "\\Device\\HarddiskVolume3\\Users\\Max\\x", "\\Device\\HarddiskVolume3\\Users\\<user>\\x");
    is(max, "\\Device\\HarddiskVolume12\\Users\\Zo\\x", "\\Device\\HarddiskVolume12\\Users\\<user>\\x");
    is(max, "\\\\PC\\Users\\Zo\\x /c/Users/Zo/x /mnt/c/Users/Zo/x", "\\\\PC\\Users\\<user>\\x /c/Users/<user>/x /mnt/c/Users/<user>/x");
    is(max, "file:///C%3A%5CUsers%5CZo%20Q%5Cx C%3a%2fusers%2fZo%2fx", "file:///C%3A%5CUsers%5C<user>%5Cx C%3a%2fusers%2f<user>%2fx");
    is(max, "/home/zo/x\n/home/zo", "/home/<user>/x\n/home/<user>");
    is(max, "C:\\Documents and Settings\\Zo Q\\x", "C:\\Documents and Settings\\<user>\\x");
    is(max, "/media/zo/usb /run/media/zo/usb Z:\\media\\zo\\x", "/media/<user>/usb /run/media/<user>/usb Z:\\media\\<user>\\x");
    is(max, "C:\\Users\\Max\\OneDrive - Contoso, Ltd.\\x D:\\OneDrive - Fabrikam", "~\\OneDrive - <org>\\x D:\\OneDrive - <org>");
    // the names alone
    is(max, "USERNAME=Max\r\nCOMPUTERNAME=MAXPC-7\r\nhost maxpc-7.lan", "USERNAME=<user>\r\nCOMPUTERNAME=<user>\r\nhost <user>.lan");
    is(max, "D:\\max\\x E%3A%5Cmax%5Cx", "D:\\<user>\\x E%3A%5C<user>%5Cx");
    // what must stay
    for (const char* same : { "max 8 threads, MAX_PATH, Maximum, Climax, ReMax", "files\\Home\\menu.arc", "the users / homes of it", "", "C:\\Users\\",
                              "C:\\Windows\\x", "100%5", "%", "volume=80\n[pad1]\na=Button 0\n",
                              "data/media/intro.bik files\\Media\\x C:\\OneDrive\\x",
                              // (a console game's own media and home folders, relative paths, doubled and JSON separators)
                              "d:\\media\\x.wmv D:\\Media\\x.wmv game:\\media\\bgm.xma GAME:\\MEDIA\\BGM.XMA",
                              "./media/x ..\\media\\x data//media/x data\\\\media\\\\x rerun/media/x data%5Cmedia%5Cx",
                              "game:\\home\\x game:\\Home\\x hdd1:/home/x xz:\\media\\x",
                              "d:\\\\media\\\\x.wmv game:\\\\home\\\\x game:%5Cmedia%5Cx" })
        is(max, same, same);
    // file links: the colon of file:/// (also written file:%2F%2F%2F) or smb:// is a scheme's, not a drive's
    is(max, "file:///home/zo/x FILE:///home/zo/x file:///media/zo/x file:///run/media/zo/x",
       "file:///home/<user>/x FILE:///home/<user>/x file:///media/<user>/x file:///run/media/<user>/x");
    is(max, "file://localhost/home/zo/x smb://srv/home/zo/x file:%2F%2F%2Fhome%2Fzo%2Fx",
       "file://localhost/home/<user>/x smb://srv/home/<user>/x file:%2F%2F%2Fhome%2F<user>%2Fx");
    is(max, "z:\\media\\zo\\x \"/media/zo/x\" /run//media/zo/x \\\\wsl$\\Debian\\home\\zo\\x %5Crun%5Cmedia%5Czo",
       "z:\\media\\<user>\\x \"/media/<user>/x\" /run//media/<user>/x \\\\wsl$\\Debian\\home\\<user>\\x %5Crun%5Cmedia%5C<user>");
    PrivateNames nobody;   // (a Steam Deck, an Android phone)
    nobody.folders = { u"/home/deck", u"/data" };
    nobody.names = { u"steamdeck", u"deck", u"data" };
    is(nobody, "/home/deck/Games /data/app/x /database/x /mnt/data/x deck data on a steamdeck", "~/Games ~/app/x /database/x /mnt/data/x deck data on a steamdeck");
    // letters beyond ASCII
    PrivateNames zoe = Names();
    is(zoe, "C:\\Users\\" + kName8 + "\\x " + kName8 + "!", "~\\x <user>!");
    is(zoe, "C:\\Users\\" + kName8 + "ine\\x", "C:\\Users\\<user>\\x");
    is(zoe, "c:\\users\\zolu~1\\x", "~\\x");
#ifdef _WIN32
    is(zoe, (const char*)u8"C:\\USERS\\ZO\u00CB \u0141U\u00C7 \u03A9MEGA\\x", "~\\x");
#endif
    // this computer's own names, as a report's writer looks them up
#ifdef _WIN32
    _wputenv_s(L"USERPROFILE", L"C:\\Users\\Quimbert");
    _wputenv_s(L"USERNAME", L"Zolnay");
    _wputenv_s(L"COMPUTERNAME", L"QUIMPC01");
    _wputenv_s(L"USERDOMAIN", L"QUIMCORP");   // (a work PC's domain)
    is(PrivateNames_Here(), "C:\\Users\\Quimbert\\x Quimbert Zolnay QUIMPC01 QUIMCORP", "~\\x <user> <user> <user> <user>");
#else
    setenv("HOME", "/srv/quimbert", 1);
    setenv("USER", "zolnay", 1);
    is(PrivateNames_Here(), "/srv/quimbert/x quimbert Zolnay", "~/x <user> <user>");
#endif

    const fs::path root = FreshTestRoot("minidump_test");
    std::string why;
    WriteHostFile(root / "a.log", "C:\\Users\\Max\\x\n");
    CHECK(Text_MakePrivateFile(root / "a.log", max, why) && ReadHostFile(root / "a.log") == "~\\x\n");
    CHECK(!Text_MakePrivateFile(root / "none.log", max, why) && !why.empty());
}

// Every installed game's name at once: found in one walk, whatever their number; and a time limit
static void ManyNames()
{
    PrivateNames who = Names();
    const auto wide = [](const std::string& t) { return std::u16string(t.begin(), t.end()); };
    for (int i = 0; i < 1200; i++) who.names.push_back(wide("Quimbert Hack " + std::to_string(1000 + i)));
    Bytes d = Dump(u"C:\\x\\a.exe", "a.pdb", u"b.dll", {});
    const size_t end = d.size();
    d.resize(end + (4u << 20));
    for (size_t i = end; i < d.size(); i++) d[i] = (uint8_t)("Quim hack\0E\\ 1"[(i * 7 + i / 911) % 15]);   // (looks like the names, everywhere)
    const auto put = [&](size_t at, const auto& text) { std::memcpy(d.data() + at, text.data(), text.size() * sizeof(text[0])); };
    for (int i = 0; i < 1200; i++)
    {
        put(end + 3000 * i, "|QUIMBERT hack " + std::to_string(1000 + i) + "|");
        put(end + 3000 * i + 1501, wide("|Quimbert Hack " + std::to_string(1000 + i) + "|"));
    }
    std::string why;
    Bytes stopped = d;
    const std::atomic<bool> stop{ true };
    CHECK(!Minidump_MakePrivate(stopped, who, why, &stop) && why == "it took too long");
    const auto began = std::chrono::steady_clock::now();
    CHECK(Minidump_MakePrivate(d, who, why));
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
    std::printf("1200 names in a dump of %zu KB: %.2f s\n", d.size() / 1024, seconds);
    CHECK(seconds < 10);   // (0.3 s; one walk for each name: minutes)
    size_t left = 0;
    for (int i = 0; i < 1200; i++) left += d[end + 3000 * i + 1] != '~' || d[end + 3000 * i + 1501 + 2] != '~' || d[end + 3000 * i] != '|';
    CHECK(left == 0);
}

static void Refused()
{
    std::string why;
    auto refused = [&](Bytes d) {
        why.clear();
        return !Minidump_MakePrivate(d, Names(), why) && !why.empty();
    };
    const Bytes good = Dump(u"C:\\x\\a.exe", "a.pdb", u"b.dll", {});
    CHECK(!refused(good));
    CHECK(refused({}));
    CHECK(refused(Bytes(4000, 0)));
    Bytes d = good;
    Set32(d, 8, 0);   // no streams
    CHECK(refused(d));
    // cut off anywhere: refused, never read past the end
    for (size_t n = 0; n < good.size(); n++)
        CHECK(refused(Bytes(good.begin(), good.begin() + (ptrdiff_t)n)));
    const fs::path root = FreshTestRoot("minidump_test");
    CHECK(!Minidump_MakePrivateFile(root / "none.dmp", Names(), why));
    WriteHostFile(root / "bad.dmp", "not a dump");
    CHECK(!Minidump_MakePrivateFile(root / "bad.dmp", Names(), why));
    CHECK(ReadHostFile(root / "bad.dmp") == "not a dump");
}

// ---------------------------------------------------------------- a real one
#ifdef _WIN32
static const wchar_t kLeftover[] = L"\x0001:\\Users\\Qzwx\x0003";

// Where "\Users\" is followed by a name that wasn't hidden, in UTF-16 or 8-bit, at any byte (npos: nowhere)
static size_t NameLeft(const Bytes& d)
{
    auto letter = [](unsigned c) { return c >= 0x20 && c != '~' && !(c < 0x80 && std::strchr("\\/\"<>|:*?", (int)c)); };
    for (size_t i = 0; i + 16 <= d.size(); i++)
    {
        char16_t w[8];
        std::memcpy(w, d.data() + i, sizeof(w));
        if (w[0] == u'\\' && _wcsnicmp((const wchar_t*)w + 1, L"Users\\", 6) == 0 && letter(w[7])) return i;
        if (d[i] == '\\' && _strnicmp((const char*)d.data() + i + 1, "Users\\", 6) == 0 && letter(d[i + 7])) return i;
    }
    return std::string::npos;
}

static DWORD WINAPI WriteDump(void* path)
{
    HANDLE f = CreateFileW((const wchar_t*)path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    // what a real dump held once in six runs: a path whose drive letter was written over (kLeftover), wide and
    // 8-bit. Twice in the file: this array is on the dump thread's own stack, which the dump holds (as a real
    // leftover would be), and it is handed over as a stream of its own too, so it is there whatever the stack holds
    char extra[64] = {};
    std::memcpy(extra, kLeftover, sizeof(kLeftover));
    for (size_t i = 0; kLeftover[i]; i++) extra[sizeof(kLeftover) + 2 + i] = (char)kLeftover[i];
    MINIDUMP_USER_STREAM stream{ LastReservedStream + 1, (ULONG)sizeof(extra), extra };
    MINIDUMP_USER_STREAM_INFORMATION streams{ 1, &stream };
    const BOOL ok = MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), f,   // (as win32/host_info.cpp writes it)
                                      (MINIDUMP_TYPE)(MiniDumpNormal | MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules),
                                      nullptr, &streams, nullptr);
    CloseHandle(f);
    return ok;
}

// The copy: its own path on its stack in three forms, then a dump of itself
static __declspec(noinline) int DumpMyself(const wchar_t* out)
{
    wchar_t wide[400] = {}, capitals[400] = {};
    char narrow[800] = {};
    GetModuleFileNameW(nullptr, wide, 400);
    std::wmemcpy(capitals, wide, 400);
    CharUpperBuffW(capitals, 400);
    WideCharToMultiByte(CP_UTF8, 0, wide, -1, narrow, sizeof(narrow), nullptr, nullptr);
    HANDLE t = CreateThread(nullptr, 0, WriteDump, (void*)out, 0, nullptr);
    WaitForSingleObject(t, INFINITE);
    DWORD ok = 0;
    GetExitCodeThread(t, &ok);
    volatile wchar_t keep = wide[3] + capitals[3] + narrow[3];
    return ok && keep ? 0 : 1;
}

template <class T> static T* Stream(Bytes& d, ULONG type, ULONG* size = nullptr)
{
    void* p = nullptr;
    ULONG n = 0;
    MINIDUMP_DIRECTORY* dir = nullptr;
    if (!MiniDumpReadDumpStream(d.data(), type, &dir, &p, &n)) return nullptr;
    if (size) *size = n;
    return (T*)p;
}

static std::wstring NameAt(const Bytes& d, RVA rva)
{
    const auto* s = (const MINIDUMP_STRING*)(d.data() + rva);
    return std::wstring(s->Buffer, s->Length / 2);
}

static void RealDump()
{
    const fs::path home = FreshTestRoot("minidump_test") / "Users" / fs::path(kName), bin = home / "My Games";
    fs::create_directories(bin);
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    fs::copy_file(self, bin / "copy.exe");
    const fs::path dmp = home / "minidump.dmp";
    _wputenv_s(L"USERPROFILE", home.c_str());   // (inherited by the copy, and what PrivateNames_Here reads)
    _wputenv_s(L"USERNAME", (const wchar_t*)kName.c_str());
    std::wstring line = L"\"" + (bin / "copy.exe").wstring() + L"\" --dump \"" + dmp.wstring() + L"\"";
    STARTUPINFOW si{ sizeof(si) };
    PROCESS_INFORMATION pi{};
    CHECK(CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, bin.c_str(), &si, &pi));
    WaitForSingleObject(pi.hProcess, 60000);
    const std::string raw = ReadHostFile(dmp);
    Bytes before(raw.begin(), raw.end());
    CHECK(before.size() > 1000);
    if (before.size() <= 1000) return;   // (no dump: nothing for Windows' reader below to read)
    CHECK(Has(before, kName) && Has(before, kName8));   // (else this shows nothing)

    std::string why;
    CHECK(Minidump_MakePrivateFile(dmp, PrivateNames_Here(), why));
    if (!why.empty()) std::printf("why: %s\n", why.c_str());
    const std::string cleaned = ReadHostFile(dmp);
    Bytes after(cleaned.begin(), cleaned.end());
    CHECK(after.size() == before.size());
    CHECK(Minidump_MakePrivateFile(dmp, PrivateNames_Here(), why) && ReadHostFile(dmp) == cleaned);   // (again: the same)

    // the name in any case, in capitals too; and no folder of any account
    std::u16string capitals = kName;
    CharUpperBuffW((LPWSTR)capitals.data(), (DWORD)capitals.size());
    CHECK(!Has(after, kName) && !Has(after, capitals) && !Has(after, kName8));
    // the planted leftover was there in both encodings and is gone; nor is any other account's name left
    CHECK(Has(before, std::u16string(u"\\Users\\Qzwx")) && Has(before, std::string("\\Users\\Qzwx")));
    {
        // (how many copies were found: one each is the extra stream's, the other WriteDump's array on the dump
        // thread's stack. Both must be there, so that the cleaning is tried on a leftover in stack memory too)
        auto count = [&](const auto& s) {
            size_t n = 0;
            for (size_t at = Find(before, s); at != std::string::npos; n++)
            {
                const Bytes rest(before.begin() + (ptrdiff_t)at + 1, before.end());
                const size_t next = Find(rest, s);
                at = next == std::string::npos ? next : at + 1 + next;
            }
            return n;
        };
        const size_t wideCopies = count(std::u16string(u"\\Users\\Qzwx")), narrowCopies = count(std::string("\\Users\\Qzwx"));
        std::printf("the planted leftover before cleaning: %zu wide, %zu 8-bit copies\n", wideCopies, narrowCopies);
        CHECK(wideCopies >= 2 && narrowCopies >= 2);
    }
    CHECK(!Has(after, std::u16string(u"Qzwx")) && !Has(after, std::string("Qzwx")));
    if (const size_t at = NameLeft(after); at != std::string::npos)
    {
        std::printf("an account's folder is left at byte %zu\n", at);
        CHECK(!"an account's folder is left");
    }

    // Windows' reader: the same files at the same addresses with the same debug IDs, names without folders
    auto *m0 = Stream<MINIDUMP_MODULE_LIST>(before, ModuleListStream), *m1 = Stream<MINIDUMP_MODULE_LIST>(after, ModuleListStream);
    CHECK(m0 && m1 && m0->NumberOfModules == m1->NumberOfModules && m1->NumberOfModules > 3);
    if (!m0 || !m1) return;
    int own = 0, copies = 0;
    std::vector<std::pair<uint64_t, uint64_t>> code;
    for (ULONG i = 0; i < m1->NumberOfModules; i++)
    {
        const MINIDUMP_MODULE &a = m0->Modules[i], &b = m1->Modules[i];
        CHECK(!std::memcmp(&a, &b, sizeof(a)));
        CHECK(a.CvRecord.DataSize < 24 || !std::memcmp(before.data() + a.CvRecord.Rva, after.data() + b.CvRecord.Rva, 24));
        code.push_back({ b.BaseOfImage, b.BaseOfImage + b.SizeOfImage });
        const std::wstring name = NameAt(after, b.ModuleNameRva);
        own += _wcsnicmp(name.c_str() + 1, L":\\Windows\\", 10) == 0;
        copies += name == L"copy.exe";
    }
    CHECK(own > 0 && copies == 1);

    // threads: the same registers, and every code address on every stack still there
    auto *t0 = Stream<MINIDUMP_THREAD_LIST>(before, ThreadListStream), *t1 = Stream<MINIDUMP_THREAD_LIST>(after, ThreadListStream);
    CHECK(t0 && t1 && t0->NumberOfThreads == t1->NumberOfThreads);
    size_t addresses = 0, changed = 0;
    for (ULONG i = 0; t0 && t1 && i < t0->NumberOfThreads; i++)
    {
        const MINIDUMP_THREAD& t = t0->Threads[i];
        CHECK(!std::memcmp(&t, &t1->Threads[i], sizeof(t)));
        CHECK(!std::memcmp(before.data() + t.ThreadContext.Rva, after.data() + t.ThreadContext.Rva, t.ThreadContext.DataSize));
        for (ULONG at = 0; at + 8 <= t.Stack.Memory.DataSize; at += 8)
        {
            uint64_t x = 0, y = 0;
            std::memcpy(&x, before.data() + t.Stack.Memory.Rva + at, 8);
            std::memcpy(&y, after.data() + t.Stack.Memory.Rva + at, 8);
            for (auto [low, high] : code)
                if (x >= low && x < high) addresses++, changed += x != y;
        }
    }
    CHECK(addresses > 5 && changed == 0);
    size_t different = 0;
    for (size_t i = 0; i < before.size(); i++) different += before[i] != after[i];
    std::printf("a real dump: %zu bytes, %zu of them blanked or moved up, %zu code addresses on its stacks kept\n", before.size(),
                different, addresses);
}
#endif

int main(int argc, char** argv)
{
#ifdef _WIN32
    if (argc >= 2 && !std::strcmp(argv[1], "--dump"))
    {
        int n = 0;
        wchar_t** args = CommandLineToArgvW(GetCommandLineW(), &n);
        return n >= 3 ? DumpMyself(args[2]) : 1;
    }
#endif
    (void)argc, (void)argv;
    FileLists();
    Texts();
    Refused();
    ManyNames();
    TextFiles();
#ifdef _WIN32
    RealDump();
#endif
    return TestSummary();
}
