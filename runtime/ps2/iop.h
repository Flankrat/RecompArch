// SPDX-License-Identifier: GPL-3.0-or-later
// Written for RecompArch; parts follow Play! (BSD-2-Clause), whose notice is kept:
// Copyright (c) 2006-2026, Jean-Philip Desjardins (Play!)
//
// The PlayStation 2's second processor, as far as a program can tell: it answers calls about files, the disc, pads and memory cards.
//
// WHAT THIS IS, IN PLAIN WORDS
// Files, pads and cards hang on a small second processor. A program sends it a packet over a wire (SIF): "call number so-and-so,
// here is a buffer, put the answer there". On the console modules from its ROM answer. We have no ROM and need none: this answers the
// same calls with code of our own. A service is there only after the program has loaded the module that has it, as on the console.
//
// Nothing is made up: what a program asks for and isn't here is written down in `missing` and gets the console's answer for
// "there is no such thing". Modules a program brings along really run (iop_modules.h), but for its versions of the ones for pads and cards.
// Exception: a few free modules whose calls are public, recognised by the name inside them, are answered here too
// (audsrv, PS2SDK's sound module: sound.h; cdfs, its other way to a disc's files). A call that has to wait (for room in the sound's ring) is answered later, at a half picture.
//
// The numbers and buffers of the calls are the ones PS2SDK's libraries for the main processor use (libpad, libmc, fileio, loadfile, libcdvd; AFL-2.0,
// facts only, no code). Modified for RecompArch: what games rely on in odd cases follows Play! (Source/iop/Iop_McServ.cpp and Iop_PadMan.cpp at
// commit fcca0c4a, BSD-2-Clause, notice in data/licenses/play.txt); written new.
#pragma once
#include <array>
#include <deque>
#include <memory>
#include <string_view>

#include "iop_modules.h"
#include "memory_card.h"
#include "sound.h"
#include "spu2.h"

namespace ps2 { struct Module; }
struct DiscSource; // disc/disc_image.h
struct DiscFile;   // disc/disc_files.h

namespace iop
{
struct Pad // what a player does with a DualShock 2
{
    bool there = false;
    uint16_t buttons = 0;                             // pressed ones, the console's bits (below)
    uint8_t sticks[4] = {0x80, 0x80, 0x80, 0x80};     // right across, right down, left across, left down
    uint8_t pressure[12]{};                           // right, left, up, down, triangle, circle, cross, square, L1, R1, L2, R2; 0 of a pressed button: full
};
enum Button : uint16_t
{
    B_SELECT = 1, B_L3 = 2, B_R3 = 4, B_START = 8, B_UP = 0x10, B_RIGHT = 0x20, B_DOWN = 0x40, B_LEFT = 0x80,
    B_L2 = 0x100, B_R2 = 0x200, B_L1 = 0x400, B_R1 = 0x800, B_TRIANGLE = 0x1000, B_CIRCLE = 0x2000, B_CROSS = 0x4000, B_SQUARE = 0x8000
};

class Side
{
public:
    Side();
    // The main processor's memory: false when a part of it isn't there.
    std::function<bool(uint32_t address, void* out, uint32_t size)> read_main;
    std::function<bool(uint32_t address, const void* in, uint32_t size)> write_main;
    std::function<Pad(int port)> pad;                         // empty: no pads
    std::function<void(int port, bool small, uint8_t big)> rumble;
    std::function<void(std::string_view)> print;              // what the program prints
    std::filesystem::path folder;                             // the program's own: host:, cdrom0: and names without a device. Only read, never left
    std::shared_ptr<DiscSource> disc;                         // the disc in the drive; then cdrom0: and names without a device are its files
    std::function<std::array<uint8_t, 6>()> clock;            // year (of the century), month, day, hour, minute, second in Japan; empty: always the same
    ps2::MemoryCard card[2];
    char region = 'A';                                        // what the version text says: A America, E Europe, J Japan

    // The wire: data for an address on this side; `call`: it is a packet, answer it.
    bool Receive(uint32_t address, const void* data, uint32_t size, bool call);
    std::deque<std::vector<uint32_t>> to_main;                // packets for the main processor, in order
    uint32_t main_packets = 0;                                // where it wants them (0: it doesn't listen yet)
    bool flooded = false;                                     // more calls came than can be kept: the program calls without end and never takes an answer
    static constexpr uint32_t PACKETS = 0x1000;               // where it sends its own

    // The disc's own modules (iop_modules.h). Run: up to this time of the main processor's. Next: when this side has something to do by itself.
    void Run(int64_t main_cycles)
    {
        now_ = main_cycles;
        if (Busy()) // (asked after every few instructions of an interpreted program; most homebrew brings no modules)
            RunModules();
    }
    int64_t Next() const { return modules_->Any() ? modules_->Next() * Modules::MAIN_CYCLES : INT64_MAX; }
    bool Busy() const { return modules_->Any(); }
    Spu2 chip;
    ~Side();

    void HalfPicture(); // 60 times a second of the console's time: the pads' state goes to the program, the sound that is due comes out
    void Restart();     // of this processor: loaded modules, open files and pads are gone
    std::vector<std::string> missing; // what was asked for and isn't here, each once
    void Miss(const std::string& what); // (the main processor's hardware writes there too)
    std::function<void(const std::string&)> trace; // for looking into a program: every packet that comes, in one line; empty: nobody looks
    std::string foreign;              // the first module (or set of modules) the program brought that would have to run on this processor

    // Sound (sound.h): 48 kHz, pairs of samples (left, right), a block of 512 at a time, at the console's time.
    std::function<void(const int16_t* pairs, int count)> sound;
    int64_t field_cycles = 294912000ll * 1001 / 60000;        // the main processor's cycles between two HalfPicture calls
    const Audsrv& audsrv() const { return audsrv_; }
    bool Waits() const { return !waiting_.empty(); }          // a call is answered later (the time it waits for will come)

private:
    friend class Modules;
    std::unique_ptr<Modules> modules_;
    void RunModules();
    int64_t now_ = 0;                 // of the main processor's time
    int64_t pause_end_ = 0;           // of the second processor's time: the pause between two pictures is over then
    bool starts_ = false, later_ = false; // LoadModule: its start goes on and `done` is called later; a call is answered later
    uint32_t call_[16]{};             // the packet of the call that is being answered
    uint32_t Take(uint32_t size, uint32_t how, uint32_t at); // memory of this side: 0 from below, 1 from above, 2 there. 0: none
    bool Give(uint32_t at);
    uint32_t Room(bool largest) const;
    struct Open
    {
        enum Kind { NONE, DISK, DISC, MEMORY, CARD, FOLDER } kind = NONE;
        std::vector<uint8_t> data; // MEMORY
        std::shared_ptr<void> file; // DISK
        uint64_t size = 0, at = 0;
        uint64_t sector = 0;       // DISC
        int port = 0;
        int32_t number = 0;        // CARD
        std::vector<ps2::MemoryCard::Entry> entries; // FOLDER
    };
    struct PadPort
    {
        uint32_t area = 0, step = 0, frame = 0; // the program's buffer: two halves, `step` bytes apart
        bool old = false, analog = false, pressure = false, locked = false;
        uint8_t align[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}, direct[6]{};
    };
    using Args = std::vector<uint8_t>;

    void Packet(uint32_t at);
    void Trace(const uint32_t* w);
    void Send(uint32_t what, const std::vector<uint32_t>& words);
    bool Call(uint32_t service, uint32_t function, Args& a, uint32_t size); // `a`: what was sent, then the answer; at least 2 KB
    void Files(uint32_t function, Args& a, uint32_t size);
    void NewFiles(uint32_t function, Args& a, uint32_t size);
    void ReadSet(const std::string& name);
    void Loader(uint32_t function, Args& a);
    void Memory(uint32_t function, Args& a);
    void Pads(Args& a);
    void Cards(uint32_t function, Args& a);
    using Done = std::function<void(int32_t number, uint32_t result)>;
    int32_t LoadModule(const std::string& name, const std::vector<uint8_t>& arguments = {}, const Done& done = {});
    int32_t OwnModule(const std::string& name); // one of the console's own, by its name in capitals; below 0: there is none
    bool TooManyModules();
    int32_t Brought(const ps2::Module& m, const std::string& from, const std::vector<uint8_t>& arguments, const Done& done);
    bool OnDisc(const std::string& device) const; // whether names of this device are the disc's (iop_disc.cpp, with the next ones)
    int32_t FindOnDisc(const std::string& path, DiscFile& out);
    int32_t ReadDisc(const Open& file, std::vector<uint8_t>& out);
    uint32_t DiscToMemory(uint32_t sector, uint32_t count, uint32_t to, uint32_t form, bool here);
    uint32_t Stream(const Args& a);
    bool Drive(uint32_t service, uint32_t function, Args& a, uint32_t size);
    bool DriveSystem(uint32_t function, Args& a);
    // The drive's services: begin, orders of the program's own, orders to the drive, search a file, is it ready (two of them)
    static constexpr uint32_t S_DRIVE_BEGIN = 0x80000592, S_DRIVE_SYSTEM = 0x80000593, S_DRIVE = 0x80000595, S_DRIVE_SEARCH = 0x80000597,
                              S_DRIVE_READY = 0x8000059A, S_DRIVE_READY2 = 0x8000059C;
    void Finish(const uint32_t* w, Args& a); // a call's answer goes back (w: its packet)
    void Sound();
    int32_t OpenFile(const std::string& name, uint32_t flags, bool folder);
    int32_t ReadFile(int32_t file, uint32_t to, uint32_t size);
    int32_t WriteFile(int32_t file, const std::vector<uint8_t>& data);
    int32_t Stat(const std::string& name, uint8_t* out);
    bool Whole(const std::string& name, std::vector<uint8_t>& out);
    bool OnDisk(const std::string& name, std::filesystem::path& out) const;
    void WritePad(int port, const Pad& p);
    void Rumble(int port);
    std::vector<uint8_t> FromMain(uint32_t address, uint32_t size);

    std::vector<uint8_t> ram_;
    std::map<uint32_t, uint32_t> heap_;          // what is taken: where, how much
    std::map<uint32_t, uint32_t> servers_;       // number of the service -> the address a program calls it by
    std::vector<std::string> loaded_;
    std::vector<Open> files_;
    int file_version_ = 0;                       // of the file service, from the set of modules the program restarted with: 0 our oldest, 2200 and later: NewFiles
    uint32_t file_answers_ = 0;                  // where in the main processor's memory the newer one's answers go
    PadPort pads_[2];
    uint32_t pad_lines_ = 0, pad_frame_ = 0;     // the buffer that says which ports are open
    int32_t card_answer_ = 0;                    // the card service's last one: a call it doesn't know repeats it
    bool card_seen_[2]{};
    Audsrv audsrv_;
    struct Waiting { uint32_t w[16]; uint32_t service; Args a; }; // a call that can't be answered yet, or is behind one
    std::deque<Waiting> waiting_;
    bool wait_ = false;                          // set by a service: this call waits
    int64_t fields_ = 0, blocks_ = 0;            // half pictures and sound blocks so far
    uint32_t drive_error_ = 0;                   // of its last order
    bool drive_stands_ = false, streams_ = false;
    uint32_t stream_at_ = 0, stream_store_ = 0, stream_form_ = 0;
};
} // namespace iop
