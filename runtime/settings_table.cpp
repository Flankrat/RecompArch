// SPDX-License-Identifier: GPL-3.0-or-later
// The table of settings (settings_table.h).
#include "settings_table.h"
#include "family/family_settings.h"
#include "install/library_consoles.h"

#include <algorithm>
#include <sstream>

namespace
{
using P = SettingsPage;
using K = SettingKind;
const char kGcWii[] = "gc wii";
const char kSpeeds[] = "100=100 %|25=25 %|50=50 %|75=75 %|150=150 %|200=200 %|300=300 %|500=500 %|1000=1000 %";
const char kAutoOnOff[] = "auto=Automatic|on=On|off=Off";

// The consoles a family plays: its own, and the Game Boy's also the Game Boy Color (install/rom_games.cpp)
std::string ConsolesOf(const FamilySettingsTable& t)
{
    const std::string console = t.console;
    return console == "gb" ? "gb gbc" : console;
}

// The consoles whose players use the Xbox controllers' profiles
std::string XboxPadConsoles()
{
    std::string s = "x360 xbox gb gbc gba nes snes md vb ps1 nds ps3 vita n3ds wiiu";
    for (size_t i = 0; const LibraryConsole* c = LibraryConsole_At(i); i++) s += std::string(" ") + c->rom.console;
    return s;
}

std::vector<SettingRow> Made()
{
    std::vector<SettingRow> r = {
        // ---- Window and screen
        { "render_to_main", "Render to the main window", "The game plays inside this window, where the game list is. Off: it opens a window of its own.",
          "embed inside separate", P::Window, "Window", false, K::Switch, { { "", "[Video]", "render_to_main_window", true } } },
        { "fullscreen", "Fullscreen", "Fills the whole screen with the game. F11 or Alt+Enter switch it while playing.",
          "full screen whole", P::Window, "Window", false, K::Switch, { { "", "[Video]", "fullscreen" } } },
        { "window_size", "Window size", "How big the game's own window is when it isn't fullscreen.",
          "width height pixels", P::Window, "Window", false, K::Special, { { "", "[Video]", "window_width window_height" } } },
        { "auto_window_size", "Auto-adjust window size", "The game's own window takes the picture's size at the internal resolution.",
          "fit resize", P::Window, "Window", false, K::Switch, { { "", "[Video]", "auto_adjust_window_size" } } },
        { "keep_on_top", "Keep window on top", "The game's window stays above other windows.",
          "always above front", P::Window, "Window", false, K::Switch, { { "", "[Video]", "keep_window_on_top" } } },
        { "mouse_cursor", "Mouse cursor", "The mouse cursor over the game. On movement: shown while the mouse moves, hidden after 3 seconds still.",
          "pointer arrow hide", P::Window, "Window", false, K::Choice,
          { { "", "[Video]", "mouse_cursor", false, "movement=On movement|always=Always|never=Never" } } },
        { "vsync", "VSync", "Shows each frame in step with the screen's refresh. Worth turning on if moving pictures look split in two across the screen.",
          "tearing vertical sync", P::Window, "Presentation", false, K::Switch, { { "", "[Video]", "vsync" } } },
        { "show_fps", "Show frame rate", "The frames per second the game shows, in the picture's top left corner.",
          "fps counter", P::Window, "On-screen display", false, K::Switch, { { "", "[Video]", "show_fps" } } },
        { "show_statistics", "Show graphics statistics", "Below the frame rate: how long the parts of a frame take and what the game sends. For finding out why a game runs slowly.",
          "slow frame time debug", P::Window, "On-screen display", false, K::Switch, { { "", "[Video]", "show_graphics_stats" } } },

        // ---- Sound
        { "volume", "Volume", "The game's sound volume. The hotkeys for it change it too.",
          "loud quiet mute", P::Sound, "Sound", false, K::Number, { { "", "[System]", "volume", false, "", 0, 100 } } },

        // ---- Shared by consoles
        { "internal_resolution", "Internal resolution", "The size the game's picture is drawn at before it is fitted to the screen. Higher is sharper and needs a faster graphics chip.",
          "sharp blurry upscale rendering scale 4k hd", P::Shared, "Picture", false, K::Choice,
          { { kGcWii, "[Video]", "internal_scale", false, "1=1x (640 x 528)|2=2x (1280 x 1056)|3=3x (1920 x 1584)|4=4x (2560 x 2112)|5=5x (3200 x 2640)|6=6x (3840 x 3168)" },
            { "x360", "[Video]", "xbox_scale", true, "1=1x (1280 x 720)|2=2x (2560 x 1440)|3=3x (3840 x 2160)" } } },
        { "aspect_ratio", "Aspect ratio", "The picture's shape on the screen. Automatic: 16:9 for a console set to widescreen, else 4:3.",
          "shape 16:9 4:3 stretch wide black bars ultrawide", P::Shared, "Picture", false, K::Choice,
          { { kGcWii, "[Video]", "aspect_ratio custom_aspect_ratio", false, "auto=Automatic|16:9=16:9|4:3=4:3|stretch=Stretch to fill|custom=Own shape" } } },
        { "console_widescreen", "Console set to widescreen", "Tells the game that the TV is wide (16:9), as the console's own menu did. A game that knows wide TVs then shows more at the sides.",
          "16:9 wide", P::Shared, "Picture", false, K::Switch, { { kGcWii, "[Video]", "widescreen", true }, { "xbox", "[xbox]", "widescreen", true } } },
        { "texture_filtering", "Texture filtering", "How the pictures on surfaces are smoothed. As the game asks is right nearly always; sharp shows hard pixel edges, smooth can blur writing.",
          "nearest linear bilinear pixels blurry smooth", P::Shared, "Picture", false, K::Choice,
          { { kGcWii, "[Video]", "texture_filtering", false, "default=As the game asks|nearest=Sharp (nearest)|linear=Smooth (linear)" }, { "xbox", "[xbox]", "texture_filter", false,
              "nearest=Sharp (nearest)|bilinear=Smooth (linear)|aniso8=Smooth, anisotropic 8x|aniso16=Smooth, anisotropic 16x" } } },
        { "anisotropic_filtering", "Anisotropic filtering", "Keeps surfaces sharp that are seen at a slant, such as roads and floors.",
          "af floor road distance sharp blurry", P::Shared, "Picture", false, K::Choice,
          { { kGcWii, "[Video]", "anisotropy", false, "1=As the game asks|2=2x|4=4x|8=8x|16=16x" }, { "x360", "[x360]", "anisotropy" } } },
        { "anti_aliasing", "Anti-aliasing", "Smooths the jagged edges of 3D models. More costs the graphics chip more, at a high internal resolution most of all.",
          "msaa fxaa jagged edges stairs smooth", P::Shared, "Picture", false, K::Choice,
          { { kGcWii, "[Video]", "msaa", true, "1=Off|2=2x|4=4x|8=8x" }, { "x360", "[x360]", "antialiasing", true } } },
        { "cut_edges", "Cut the edges", "Cuts the edges off the picture: black borders some games draw, or what a TV would hide (crop, overscan).",
          "crop overscan border black bars", P::Shared, "Picture", false, K::Special, { { kGcWii, "[Video]", "crop crop_pixels" } } },
        { "texture_packs", "Texture packs", "Loads replacement pictures for a game's surfaces (HD packs made for Dolphin), when there are some for it.",
          "hd custom textures replacement mod", P::Shared, "Picture", false, K::Switch, { { kGcWii, "[Video]", "texture_pack" } } },
        { "post_processing", "Post-processing effect", "An effect run over the whole picture: smoother edges, sharper, or the look of an old TV.",
          "shader crt scanlines filter fxaa sharpen", P::Shared, "Picture", false, K::Special, { { kGcWii, "[Video]", "post_processing_shader" } } },
        { "graphics_api", "Graphics API", "What draws the game. Automatic takes the best one for this device; another can help when a game draws wrongly.",
          "backend direct3d d3d11 d3d12 vulkan opengl driver", P::Shared, "Picture", false, K::Special,
          { { kGcWii, "[Video]", "backend", true }, { "x360", "[x360]", "graphics_api", true } } },
        { "console_language", "Console language", "The language the console tells the game to use, for games that have several.",
          "english german french spanish italian dutch japanese text", P::Shared, "Console", false, K::Choice,
          { { kGcWii, "[System]", "language", true, "english=English|german=German|french=French|spanish=Spanish|italian=Italian|dutch=Dutch|japanese=Japanese" },
            { "x360", "[x360]", "language", true } } },
        { "game_speed", "Game speed", "How fast the game runs compared with the console (emulation speed). VSync is only used at 100 %.",
          "slow motion fast emulation", P::Shared, "Speed", false, K::Choice, { { kGcWii, "[System]", "emulation_speed", false, kSpeeds, 10, 1000 } } },
        { "fast_forward", "Fast forward speed", "The speed that fast forward switches to, and back.",
          "turbo tab hurry", P::Shared, "Speed", false, K::Choice, { { kGcWii, "[System]", "fast_forward_speed", false, kSpeeds, 10, 1000 } } },

        // ---- Playing
        { "pause_background", "Pause in the background", "The game waits while another window is in front, and goes on when you come back.",
          "focus alt tab", P::Playing, "Playing", false, K::Switch, { { "", "[System]", "pause_on_focus_loss" } } },

        // ---- Controllers and hotkeys
        { "rumble", "Rumble", "Lets the controller vibrate when the game asks for it.",
          "vibration force feedback", P::Controllers, "Controllers", false, K::Switch, { { "", "[Input]", "rumble" } } },
        { "rumble_strength", "Rumble strength", "How strong it is. A real Wii Remote and a controller on the GameCube adapter only know on and off.",
          "vibration weaker", P::Controllers, "Controllers", false, K::Number, { { "", "[Input]", "rumble_strength", false, "", 10, 100 } } },
        { "motion_servers", "Motion from other programs", "Takes the motion of a controller or phone from programs that send it over the network (DSU, cemuhook).",
          "dsu cemuhook gyro phone", P::Controllers, "Controllers", true, K::Special, { { "", "[Input]", "dsu_enabled dsu_servers" } } },

        // ---- Games and list
        { "box_art", "Box art", "Shows the games' covers in the list, fetched from GameTDB.",
          "covers pictures gametdb", P::Games, "Game list", false, K::Switch, { { "", "[System]", "game_covers" } } },
        { "console_list", "Console list", "Shows the consoles beside the games, once there are games of five or more.",
          "sidebar", P::Games, "Game list", false, K::Switch, { { "", "[System]", "console_list" } } },

        // ---- Program
        { "check_updates", "Check for updates at start", "Looks for a new version when the program starts, and asks before anything is installed.",
          "update version new", P::Program, "Updates", false, K::Switch, { { "", "[System]", "check_updates" } } },

        // ---- only on a console's page
        { "slot_a", "Slot A", "What is plugged into the GameCube's first memory card slot. Games with the GameCube Microphone want it here, with the memory card in slot B.",
          "memory card microphone mic save", P::Console, "GameCube", false, K::Choice,
          { { "gc", "[System]", "gc_slot_a", true, "memory-card=Memory Card|nothing=Nothing|microphone=Microphone" } } },
        { "slot_b", "Slot B", "What is plugged into the second slot.",
          "memory card microphone mic save", P::Console, "GameCube", false, K::Choice,
          { { "gc", "[System]", "gc_slot_b", true, "nothing=Nothing|memory-card=Memory Card|microphone=Microphone" } } },
        { "gba", "Game Boy Advance", "The Game Boy Advance BIOS and the cartridge for each controller port, for games that connect one.",
          "gba bios cartridge link cable", P::Console, "GameCube", false, K::Special, { { "gc", "[GBA]", "bios rom#" } } },
        { "frame_rate", "Frame rate", "60 shows twice as many frames each second in games that offer it; the game itself runs at its usual speed.",
          "fps 30 60 smooth", P::Console, "Picture", false, K::Choice, { { kGcWii, "[Video]", "frame_rate", true, "30=30, as the original|60=60" } } },
        { "remote_speaker", "Sound of the Wii Remote", "What a game plays through the Wii Remote's own speaker comes out of this device instead.",
          "speaker", P::Console, "Wii", false, K::Switch, { { "wii", "[Input]", "remote_speaker" } } },
        { "wiimote_scan", "Keep looking for Wii Remotes", "Connects a real Wii Remote as soon as it is switched on, without pressing Refresh.",
          "real bluetooth pair continuous scanning", P::Console, "Wii", false, K::Switch, { { "wii", "[Input]", "wiimote_scan" } } },
        { "toys", "Toys to life", "A Skylanders Portal or an Infinity Base made by the program; the figures are placed in Tools.",
          "skylanders disney infinity portal base figures", P::Console, "Wii", false, K::Special, { { "wii", "[System]", "emulate_skylander_portal emulate_infinity_base" } } },
        { "usb_microphones", "USB microphones", "A Wii Speak or Logitech microphone made by the program: it records from this device's microphone.",
          "wii speak logitech singstar rock band mic", P::Console, "Wii", false, K::Special,
          { { "wii", "[System]", "emulate_wii_speak wii_speak_muted wii_speak_volume emulate_logitech_mic# logitech_mic#_muted logitech_mic#_volume" } } },
        { "usb_devices", "Real USB devices", "USB devices handed to Wii games, such as guitars and drums; meanwhile nothing else can use them (USB passthrough).",
          "passthrough guitar drums instrument playstation disguise", P::Console, "Wii", false, K::Special,
          { { "wii", "[System]", "usb_passthrough_devices usb_passthrough_disguise_playstation" } } },
        { "kinect", "Kinect games", "What plays the body: the controller, a webcam or a Kinect sensor. A camera is chosen in a game's own settings only, and is off until then.",
          "body camera webcam motion mirror", P::Console, "Xbox 360", false, K::Special, { { "x360", "[Input]", "body_input camera_device camera_mirror" } } },
        { "players", "Players", "Which controller each player has, and the saved profile it uses.",
          "port controller profile gamecube wii remote adapter", P::Console, "Controllers", false, K::Special,
          { { "gc", "[Input]", "controller# gcpad_profile#" }, { "wii", "[Input]", "controller# gcpad_profile# wiimote# wiimote_profile#" }, { XboxPadConsoles(), "[Input]", "xbox_profile#" } } },
        { "buttons", "Buttons", "Which button of the controller does what.",
          "mapping bindings remap", P::Console, "Controllers", false, K::Special,
          { { kGcWii, "[Input]", "jump slash wii_b shake_nunchuk guard nunchuk_c plus minus button_1 button_2 thrust pull_back" } } },
        { "keys", "Keyboard and mouse", "Which key or mouse button does what.",
          "mapping bindings remap keyboard", P::Console, "Controllers", false, K::Special,
          { { kGcWii, "[Keyboard]", "jump slash wii_b shake_nunchuk guard nunchuk_c plus minus button_1 button_2 thrust pull_back home dpad_up dpad_down dpad_left dpad_right "
                                    "move_up move_down move_left move_right" } } },

        // ---- GameCube and Wii, Advanced
        { "widescreen_hack", "Widescreen hack", "Widens the 3D scenes of a 4:3 game to fill a wide picture instead of stretching them. Menus still stretch.",
          "16:9 wide", P::Console, "Picture", true, K::Switch, { { kGcWii, "[Video]", "widescreen_hack" } } },
        { "disable_fog", "Disable fog", "Removes the game's fog, so distant things are clear. A few games use fog for other effects, which then break.",
          "mist distance", P::Console, "Picture", true, K::Switch, { { kGcWii, "[Video]", "disable_fog" } } },
        { "pixel_lighting", "Per-pixel lighting", "Works out the light for each pixel instead of each corner of a model, so it is smooth instead of blotchy.",
          "light shine", P::Console, "Picture", true, K::Switch, { { kGcWii, "[Video]", "per_pixel_lighting", true } } },
        { "ssaa", "Supersampling (SSAA)", "With anti-aliasing on: smooths surfaces too, not only edges. Much slower.",
          "ssaa anti-aliasing", P::Console, "Picture", true, K::Switch, { { kGcWii, "[Video]", "ssaa", true } } },
        { "mipmap_detection", "Arbitrary mipmap detection", "Keeps effects that some games switch on at a distance (fog, water) where they were at a higher internal resolution.",
          "distance effects", P::Console, "Picture", true, K::Choice, { { kGcWii, "[Video]", "arbitrary_mipmap_detection", false, kAutoOnOff } } },
        { "colour_correction", "Color correction", "Shows the game's colors and brightness as a TV of the time did.",
          "colour gamma space ntsc pal dark", P::Console, "Picture", true, K::Special,
          { { kGcWii, "[Video]", "correct_color_space game_color_space correct_gamma game_gamma sdr_display_gamma_srgb sdr_display_custom_gamma" } } },
        { "stereo_3d", "Stereoscopic 3D", "A picture for each eye, for 3D TVs, viewers and red and blue glasses. About twice the work for the graphics chip.",
          "3d glasses anaglyph side-by-side vr", P::Console, "Picture", true, K::Special,
          { { kGcWii, "[Video]", "stereo_mode stereo_depth stereo_convergence stereo_swap_eyes" } } },
        { "free_look", "Free Look", "A camera of your own, moved around the game's 3D scenes with the Free Look controls.",
          "camera fly freelook", P::Console, "Picture", true, K::Special, { { kGcWii, "[Video]", "free_look free_look_control" } } },
        { "graphics_mods", "Graphics mods", "Small changes to what a game draws (bloom, blur, the on-screen display). Which ones are on is picked in each game's Properties.",
          "bloom blur hud", P::Console, "Picture", true, K::Switch, { { kGcWii, "[Video]", "graphics_mods" } } },
        { "dump_textures", "Dump textures", "Writes every texture the game uses as a picture file, to make a texture pack from. Slows the game.",
          "export png pack", P::Console, "Picture", true, K::Switch, { { kGcWii, "[System]", "dump_textures" } } },
        { "shader_compilation", "Shader compilation", "How new effects are made ready while playing. Hybrid neither waits nor leaves anything out; Specialized is the cheapest, with a short hitch now and then.",
          "stutter hitch ubershaders", P::Console, "Speed", true, K::Choice,
          { { kGcWii, "[Video]", "shader_mode", false, "hybrid=Hybrid ubershaders|specialized=Specialized|skip=Skip drawing|ubershaders=Exclusive ubershaders" } } },
        { "efb_copies", "EFB copies to RAM", "Copies a game makes of its picture (reflections, blur) are also handed to the processor. Automatic does it for the games that need it.",
          "reflections effects missing", P::Console, "Picture", true, K::Choice, { { kGcWii, "[Video]", "efb_copies", true, "auto=Automatic|ram=Always (slower)|gpu=Never (fastest)" } } },
        { "scaled_efb_copies", "Scaled EFB copies", "Draws those copies at the internal resolution. Off fixes the few games whose effects look wrong at a higher one.",
          "reflections effects bloom", P::Console, "Picture", true, K::Choice, { { kGcWii, "[Video]", "scaled_efb_copies", false, kAutoOnOff } } },
        { "gpu_thread", "GPU on its own thread", "Works through the game's drawing on a second processor core. Turn it off only to find a fault.",
          "dual core", P::Console, "Speed", true, K::Switch, { { kGcWii, "[Video]", "gpu_thread", true } } },
        { "fully_native", "Fully native (experimental)", "The game's code runs only as rebuilt PC code, never in the slower interpreter. Build the game again after turning it on.",
          "interpreter recompiled", P::Console, "Speed", true, K::Switch, { { kGcWii, "[System]", "fully_native", true } } },

        // ---- Xbox 360 and Xbox (their choices come from the families' own tables)
        { "readback", "Effects that read the picture", "For games that read back what they drew: some show black or missing effects without it (render-to-texture readback). Off is fastest.",
          "readback resolve black missing", P::Console, "Picture", true, K::Choice, { { "x360", "[x360]", "readback_resolve" } } },
        { "hrtf", "3D sound (HRTF)", "The console's own processing for sounds placed around the player.",
          "surround headphones", P::Console, "Sound", false, K::Switch, { { "xbox", "[xbox]", "hrtf", true } } },
        { "raster_threads", "Renderer threads", "How many threads draw the picture. 0: chosen for this computer.",
          "cpu cores slow", P::Console, "Speed", true, K::Number, { { "xbox", "[xbox]", "raster_threads", true } } },
    };

    // the families' tables: what their lines can hold, and a row for each setting none above is for
    size_t count = 0;
    const FamilySettingsTable* tables = FamilySettings_Tables(count);
    for (size_t t = 0; t < count; t++)
        for (uint32_t i = 0; i < tables[t].count; i++)
        {
            const RaSetting& s = tables[t].rows[i];
            const std::string section = std::string("[") + tables[t].id + "]", choices = s.choices ? s.choices : "";
            bool named = false;
            for (SettingRow& row : r)
                for (SettingLine& line : row.lines)
                    if (line.section == section && line.keys == s.key)
                    {
                        if (line.choices.empty()) line.choices = choices;   // (named above where other consoles call them something else)
                        line.low = s.min;
                        line.high = s.max;
                        line.restart = !s.live;
                        named = true;
                    }
            if (named) continue;
            const K kind = s.type == RA_SETTING_BOOL ? K::Switch : s.type == RA_SETTING_CHOICE ? K::Choice : s.type == RA_SETTING_TEXT ? K::Text : K::Number;
            r.push_back({ std::string(tables[t].id) + "_" + s.key, s.label, s.help ? s.help : "", "", P::Console, tables[t].name, false, kind,
                          { { ConsolesOf(tables[t]), section, s.key, !s.live, choices, (double)s.min, (double)s.max } } });
        }
    return r;
}

std::vector<std::string> Words(const std::string& text)
{
    std::istringstream in(text);
    std::vector<std::string> out;
    for (std::string w; in >> w;) out.push_back(w);
    return out;
}

// whether `key` is the name `pattern`, whose "#" stands for 1 to 4
bool Matches(const std::string& pattern, const std::string& key)
{
    const size_t at = pattern.find('#');
    if (at == std::string::npos) return pattern == key;
    return pattern.size() == key.size() && key[at] >= '1' && key[at] <= '4' && key.compare(0, at, pattern, 0, at) == 0 &&
           key.compare(at + 1, std::string::npos, pattern, at + 1, std::string::npos) == 0;
}
}   // namespace

const char* SettingsPage_Name(SettingsPage page)
{
    switch (page)
    {
    case P::Window: return "Window and screen";
    case P::Sound: return "Sound";
    case P::Shared: return "Shared by consoles";
    case P::Playing: return "Playing";
    case P::Controllers: return "Controllers and hotkeys";
    case P::Games: return "Games and list";
    case P::Program: return "Program";
    case P::Console: break;
    }
    return "";   // (the console's own name)
}

const std::vector<SettingRow>& Settings_Rows()
{
    static const std::vector<SettingRow> rows = Made();
    return rows;
}

const SettingRow* Settings_Find(const std::string& id)
{
    for (const SettingRow& r : Settings_Rows())
        if (r.id == id) return &r;
    return nullptr;
}

const SettingLine* Setting_LineFor(const SettingRow& row, const std::string& console)
{
    for (const SettingLine& l : row.lines)
    {
        if (console.empty() || l.consoles.empty()) return &l;
        const std::vector<std::string> ids = Words(l.consoles);
        if (std::find(ids.begin(), ids.end(), console) != ids.end()) return &l;
    }
    return nullptr;
}

const SettingRow* Settings_RowOfLine(const std::string& section, const std::string& key)
{
    for (const SettingRow& r : Settings_Rows())
        for (const SettingLine& l : r.lines)
            if (l.section == section)
                for (const std::string& k : Words(l.keys))
                    if (Matches(k, key)) return &r;
    return nullptr;
}

std::string Settings_WithoutRow(const std::string& section, const std::string& key)
{
    if (section == "[Paths]") return "folders and files the program remembers by itself";
    if (section == "[Mods]") return "a game's mods, on its Mods page";
    if (section == "[Options]") return "a game's own options, on its page";
    if (section == "[System]" && key == "settings_version") return "the program's note of the changes it has made to the file";
    if (section == "[Video]" && key == "texture_pack_dir") return "another folder for texture packs, only by hand in the file";
    return {};
}

std::vector<std::string> Setting_Keys(const SettingLine& line)
{
    std::vector<std::string> out;
    for (const std::string& k : Words(line.keys))
        if (const size_t at = k.find('#'); at == std::string::npos) out.push_back(k);
        else
            for (char n = '1'; n <= '4'; n++) out.push_back(k.substr(0, at) + n + k.substr(at + 1));
    return out;
}

bool Setting_Matches(const SettingRow& row, const SettingLine& line, const std::string& words, bool* inName)
{
    auto lower = [](std::string s) {
        for (char& c : s)
            if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        return s;
    };
    const std::string name = lower(row.name);
    std::string all = name + "\n" + lower(row.help) + "\n" + lower(row.search) + "\n" + lower(row.heading);
    for (const auto& [value, label] : Setting_Choices(line)) all += "\n" + lower(label);
    const std::vector<std::string> wanted = Words(lower(words));
    if (inName) *inName = !wanted.empty() && name.find(wanted[0]) != std::string::npos;
    return std::all_of(wanted.begin(), wanted.end(), [&](const std::string& w) { return all.find(w) != std::string::npos; });
}

std::vector<std::pair<std::string, std::string>> Setting_Choices(const SettingLine& line)
{
    std::vector<std::pair<std::string, std::string>> out;
    std::istringstream in(line.choices);
    for (std::string item; std::getline(in, item, '|');)
    {
        const size_t eq = item.find('=');
        out.emplace_back(item.substr(0, eq), eq == std::string::npos ? item : item.substr(eq + 1));
    }
    return out;
}
