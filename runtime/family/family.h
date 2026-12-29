/* SPDX-License-Identifier: MIT (the licence text is at the end of this file) */
/* family.h: the contract between RecompArch's hub child and a "console family".
 *
 * WHAT THIS IS, IN PLAIN WORDS
 * ----------------------------
 * When the player presses Play, the hub starts a second copy of RecompArch.exe (the "hub
 * child", the HOST below) that plays one game. The host owns everything the player sees and
 * touches: the window (or the picture inside the hub's window), the sound output with its
 * volume, mute and level meter, the controllers and their mappings, the settings, the in-game
 * overlay, the logs and the crash handler.
 *
 * A CONSOLE FAMILY is the code that runs one kind of console's games: "gc_wii" (GameCube and
 * Wii, the runtime/ code that exists today), later "xbox" and "x360", and later still others.
 * A family does not open windows, sound devices or controllers itself: it asks the host for
 * them through the RaHost table below, and the host drives it through the RaFamily table.
 *
 * This is NOT a menu or a settings screen. The hub's settings pages are already split by
 * console; this file is the internal plug the code of each console fits into, so every
 * console gets the same window, sound, controllers, settings storage, overlay and crash
 * handling without each one rebuilding them. A family can be compiled into the exe (gc_wii is)
 * or, later, live in a DLL / .so next to it (owner decision D2, Dec 18 2026).
 *
 * WHY IT IS PLAIN C
 * -----------------
 * A family DLL may be built with another C runtime or other compiler settings than the exe
 * (ReXGlue's DLLs use the DLL C runtime, RecompArch.exe the static one). C++ objects such as
 * std::string must never cross between them; plain C structs, numbers and char pointers can.
 * So: no C++ types here, every text is UTF-8 and zero-terminated, and the side that made a
 * piece of memory is the side that frees it.
 *
 * WHY THIS FILE IS MIT AND NOT GPL-3.0-or-later LIKE THE REST OF runtime/
 * ----------------------------------------------------------------------
 * The Xbox cores' own code in cores/ is MIT and stays MIT (owner decision D4, Dec 18 2026).
 * From batch 6 on that MIT code (cores/xbox/host, later cores/x360) implements this interface,
 * so it has to include this header. A GPL header would make those MIT files GPL-only in
 * practice; an MIT header keeps them MIT. The header holds only declarations (no RecompArch
 * code), so nothing of the GPL program leaks through it, and the program as a whole is still
 * GPL-3.0-or-later. The host's side (the .cpp files in runtime/family) is GPL-3.0-or-later as usual.
 *
 * VERSIONING
 * ----------
 * RA_FAMILY_ABI is the contract's version. It goes up only when something already here
 * changes meaning or place; then the host refuses a family built for another version (with a
 * log line saying so) instead of crashing. New things are only ever ADDED AT THE END of a
 * struct; each struct starts with its own size (struct_size), so either side can tell whether
 * the other one is new enough to have a field before using it (RA_HAS_FIELD below).
 *
 * WHAT WORKS IN THIS VERSION (batches 4, 6, 7 and 7b, Dec 2026)
 * -------------------------------------------------------------
 * Batch 4 defines the whole contract and puts the GameCube/Wii runtime behind it with no
 * change in behaviour. Batch 6 adds the first family in a library of its own, the original
 * Xbox (cores/xbox/host/family.c), and with it the host's compositor: present() shows
 * RA_FRAME_CPU_BGRA8 and RA_FRAME_D3D11_NT frames (Windows), and the host calls on_crash.
 * Batch 7 adds the Xbox 360 (cores/x360/host/x360_family.cpp) and RA_FRAME_D3D12_FENCED
 * frames (Windows; two fields added at the end of RaFrame for them). Batch 7b adds
 * RA_FRAME_VULKAN_EXPORTED (the Xbox 360 on Vulkan; Windows shows RA_HANDLE_D3D_SHARED ones),
 * RaHandleType with five fields at the end of RaFrame, and the host setting "adapter_luid".
 * The host's functions still marked "[later]" exist (so a family can be written against
 * them) but answer RA_ERR_UNSUPPORTED until the batch that needs them: a real Kinect sensor
 * (batch 13) and webcam pose (batch 14), settings rows stored per game (batch 8), Vulkan
 * frames with opaque handles (the Linux and Android compositors, batches 11 / 12).
 *
 * REVISION 2 (batches 7 and 9 prep, Dec 2026): batch 7's two RaFrame fields
 * (release_fence_handle, generation), and the batch 9 prep's MOTION service for Kinect games
 * played without a sensor: motion_tick (a Kinect v1 skeleton frame posed from the player's
 * controls, the race actions, the menu hand cursor and the voice-command buttons),
 * motion_depth (a depth / silhouette picture drawn from that skeleton), and body() answering
 * with the posed bodies. All are new fields AT THE END of their structs, so RA_FAMILY_ABI
 * stays 1 (a family built before them still loads; it just never uses them) and
 * RA_FAMILY_REVISION goes from 1 to 2. A family checks for the motion service with
 * RA_HAS_FIELD(RaHost, host, motion_tick).
 *
 * REVISION 3 (batch 7b, Dec 2026): Vulkan frames. RaFrame gains handle_type, format,
 * memory_size, device_uuid and driver_uuid at its end (RaHandleType says what the handles
 * are), and RaHost.setting answers the host key "adapter_luid". RA_FAMILY_ABI stays 1.
 *
 * REVISION 4 (batch 12, Dec 2026): pictures on Android. RaHost gains frame_targets at its end:
 * the host makes the images a family's GPU device draws into, as the family does for the
 * compositor on Windows (there with Direct3D 11), so the images are of the kind the host's own
 * graphics can always read: on Android AHardwareBuffers (RA_HANDLE_AHARDWAREBUFFER) with two
 * timeline semaphores. RA_FAMILY_ABI stays 1; a host without it (or one that answers
 * RA_ERR_UNSUPPORTED) leaves the family to make and export its images itself, as before.
 */
#ifndef RECOMPARCH_FAMILY_H
#define RECOMPARCH_FAMILY_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------------------------------- */
/* Versions, results, small helpers                                                          */
/* ---------------------------------------------------------------------------------------- */

#define RA_FAMILY_ABI 1

/* Which additions the header has, counted up by one with every batch that adds something at
 * the end of a struct (no change of meaning, so RA_FAMILY_ABI stays). For logs and for code
 * that wants to say "built with revision N"; whether the OTHER side has an addition is told by
 * struct_size (RA_HAS_FIELD), never by this number.
 *   1  batches 4 and 6: the contract as first written
 *   2  batch 7: RaFrame.release_fence_handle and generation (Direct3D 12 frames);
 *      batch 9 prep: the motion service (RaHost.motion_tick, motion_depth)
 *   3  batch 7b: RaFrame.handle_type, format, memory_size, device_uuid, driver_uuid (Vulkan
 *      frames, RaHandleType); the host setting "adapter_luid"
 *   4  batch 12: RaHost.frame_targets (RaFrameTargetRequest, RaFrameTargets) and
 *      RA_HANDLE_AHARDWAREBUFFER (Android)
 *   5  batch 14: RA_BODY_CAMERA (RaMotionOut.source for a webcam player)
 *   6  consoles with two screens and touch: RaHost.set_screens, present_screens, touch
 *      (RaScreenInfo, RaScreenFrame, RaTouch)
 *   7  RaMotionTick.pad_port: which port's pad moves which player                   */
#define RA_FAMILY_REVISION 7

/* What most calls return. Below zero: it didn't happen. */
#define RA_OK 0
#define RA_ERR_UNSUPPORTED (-1) /* this host/family doesn't do that (yet): not an error to log loudly */
#define RA_ERR_FAILED (-2)      /* it was tried and failed; the log says why */
#define RA_ERR_ARGS (-3)        /* a bad argument (a null pointer, a port out of range, a too-small buffer) */

/* Whether a struct the other side gave you is new enough to hold a field:
 *   if (RA_HAS_FIELD(RaFrame, frame, done_us)) ... */
#define RA_HAS_FIELD(type, ptr, field) ((ptr)->struct_size >= offsetof(type, field) + sizeof((ptr)->field))

/* How a family DLL marks its one exported function (RA_FAMILY_GET_NAME at the end). */
#if defined(_WIN32)
#define RA_FAMILY_EXPORT __declspec(dllexport)
#else
#define RA_FAMILY_EXPORT __attribute__((visibility("default")))
#endif

typedef struct RaHost RaHost;     /* what the host gives a family (filled in by the host) */
typedef struct RaFamily RaFamily; /* what a family gives the host (a constant table)      */
typedef struct RaGame RaGame;     /* one running game; only the family knows what's inside */

/* ---------------------------------------------------------------------------------------- */
/* The game the host wants played                                                            */
/* ---------------------------------------------------------------------------------------- */

/* Handed to probe() and open(). Every path is a folder or file on this machine, UTF-8. */
typedef struct RaGameInfo
{
    uint32_t struct_size;
    const char* game_id;       /* the release's ID, e.g. "RBXE01" ("" if unknown)                 */
    const char* console;       /* the recipe's console folder: "gc", "wii", "x360", "xbox"; "" unknown */
    const char* core;          /* the recipe's core: "core_gc_wii", "core_x360", "core_xbox"; "" none */
    const char* install_dir;   /* the installed game data (games\<Name>\game\<ID>\)               */
    const char* disc_image;    /* a disc image to read instead, or ""                               */
    const char* game_code_lib; /* the game's code library built on this PC, or "" (gc_wii finds its own) */
    /* Options from the command line that only this family understands (test aids, the
     * crash-watch address...). The host passes them through untouched; NULL: none. Only a
     * family compiled into the exe may use it (its layout is that family's own business). */
    const void* family_options;
} RaGameInfo;

/* ---------------------------------------------------------------------------------------- */
/* Pictures (the frame contract)                                                             */
/* ---------------------------------------------------------------------------------------- */
/* The host owns where the picture goes: its own window, or the shared textures the hub shows
 * in its main window (runtime/platform/embed.h). Every finished frame of the game reaches the
 * player in one of two ways:
 *
 *  1. The family draws with the HOST'S renderer (gc_wii does: its renderer IS the host's
 *     Direct3D 11 / Vulkan / OpenGL backend). It then never calls present(); the host's
 *     renderer already publishes the frame. Nothing to copy.
 *  2. The family renders on its own (a software rasteriser's image in memory, or a texture of
 *     its own GPU device) and hands each finished frame to present() as an RaFrame. The host
 *     scales it to the game area keeping its shape (letterbox), draws the overlay on top and
 *     shows it. [RA_FRAME_CPU_BGRA8 and RA_FRAME_D3D11_NT since batch 6, RA_FRAME_D3D12_FENCED
 *     since batch 7, RA_FRAME_VULKAN_EXPORTED with RA_HANDLE_D3D_SHARED handles since batch 7b
 *     (Windows); opaque Vulkan handles and Linux / Android: batches 11 / 12]
 *
 * Size and shape: frame_target() tells the family how big the place it will be shown in is
 * (so it can choose an internal resolution) and whether it has keyboard focus. The family's
 * frame keeps its own size; `aspect` says what shape the picture should have on screen (4:3 or
 * 16:9 even if the image is 640x480), and the host letterboxes to that.
 *
 * Pacing: the family runs the game at the console's own speed and calls present() once per
 * finished frame from its own thread. present() never waits longer than the host's display
 * needs (VSync on: up to one refresh; off: it doesn't wait); if the host is still showing the
 * previous frame, the newer one replaces it (frames are dropped, never queued), so a slow
 * display never slows the game down. The host counts shown frames for the
 * "status: <fps> fps" line the hub shows. */

typedef enum RaFrameKind
{
    RA_FRAME_CPU_BGRA8 = 1,      /* pixels in memory, 4 bytes each: blue, green, red, alpha (ignored) */
    RA_FRAME_D3D11_NT = 2,       /* a Direct3D 11 texture shared by an NT handle (Windows)          */
    RA_FRAME_D3D12_FENCED = 3,   /* a Direct3D 12 resource + a shared fence to wait on (Windows)    */
    RA_FRAME_VULKAN_EXPORTED = 4 /* Vulkan image memory + semaphore exported as handles/fds (any OS) */
} RaFrameKind;

typedef struct RaFrame
{
    uint32_t struct_size;
    RaFrameKind kind;
    uint32_t width, height; /* the image's own size in pixels                                    */
    float aspect;           /* the shape it should have on screen (width / height); 0: width / height */
    /* RA_FRAME_CPU_BGRA8: the rows, top first; pitch = bytes from one row to the next. Only
     * read during the present() call: the family may reuse the memory as soon as it returns. */
    const void* pixels;
    uint32_t pitch;
    /* The GPU kinds: the shared handle of the image, and the fence/semaphore that is signalled
     * with fence_value when the image is finished (the host waits for it before reading). */
    void* shared_handle;
    void* fence_handle;
    uint64_t fence_value;
    uint64_t done_us; /* when the frame was finished (any steady microsecond clock; for latency logs) */
    /* Added in batch 7 (check with RA_HAS_FIELD before reading them):
     * RA_FRAME_D3D12_FENCED: a second shared fence that the HOST signals with fence_value once
     * its copy of the image is queued on the GPU, so the family knows when it may write that
     * image again (NULL: the family doesn't need to know). The family never waits for it: an
     * image not released yet is skipped by the family, never waited for, so the game never
     * slows down for the display.
     * generation: changes whenever the family made its shared images and fences again (a new
     * size); the host opens a handle once per generation and lets go of the old ones. */
    void* release_fence_handle;
    uint64_t generation;
    /* Added in batch 7b (check with RA_HAS_FIELD before reading them):
     * handle_type: what shared_handle, fence_handle and release_fence_handle are (RaHandleType;
     * 0 from an older family: RA_HANDLE_D3D_SHARED for the Direct3D kinds).
     * format: the image's format: a DXGI_FORMAT for RA_HANDLE_D3D_SHARED, a VkFormat otherwise.
     * memory_size, device_uuid, driver_uuid: RA_HANDLE_OPAQUE_*: the size of the image's own
     * (dedicated) memory and the Vulkan device it was made on, which an importer needs. */
    uint32_t handle_type;
    uint32_t format;
    uint64_t memory_size;
    uint8_t device_uuid[16];
    uint8_t driver_uuid[16];
} RaFrame;

/* What the GPU kinds' handles are (RaFrame.handle_type). The fences of RA_FRAME_D3D12_FENCED and
 * RA_FRAME_VULKAN_EXPORTED count up: the family signals fence_handle with fence_value when the
 * image is finished, the host signals release_fence_handle with the same value once its copy is
 * queued; the family writes that image again only after that, and never waits for it. */
typedef enum RaHandleType
{
    /* Windows NT handles of Direct3D objects: a texture shared by an NT handle (Direct3D 11 or
     * 12) and Direct3D 12 / 11.4 shared fences. The Xbox 360 on Direct3D 12, and on Vulkan on
     * Windows: there the family makes Direct3D 11 textures and fences on the host's graphics
     * card and the Vulkan driver imports them, so the host reads them like Direct3D 12 frames. */
    RA_HANDLE_D3D_SHARED = 1,
    /* Opaque Vulkan NT handles (Windows): only another Vulkan device can open them. */
    RA_HANDLE_OPAQUE_WIN32 = 2,
    /* Opaque file descriptors (Linux, Android), in the pointers as (intptr_t): a Vulkan image's
     * memory (VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT; 2D, `format`, optimal tiling, one
     * level and layer, dedicated, memory_size bytes; left in VK_IMAGE_LAYOUT_GENERAL and released
     * to VK_QUEUE_FAMILY_EXTERNAL) and timeline semaphores. They stay the family's: the host
     * imports a dup() of each, once per generation. */
    RA_HANDLE_OPAQUE_FD = 3,
    /* (4 is ReXGlue's "frames through memory", which a family hands on as RA_FRAME_CPU_BGRA8.) */
    /* Android (revision 4): images the HOST made with RaHost.frame_targets: shared_handle is an
     * AHardwareBuffer* (the host's; a family that keeps it acquires its own reference), the
     * fences the host's two timeline semaphores as opaque file descriptors (as
     * RA_HANDLE_OPAQUE_FD's). The family's device leaves each image in VK_IMAGE_LAYOUT_GENERAL,
     * released to VK_QUEUE_FAMILY_EXTERNAL, as with RA_HANDLE_OPAQUE_FD. */
    RA_HANDLE_AHARDWAREBUFFER = 5
} RaHandleType;

/* Revision 4: the images a family's GPU device should draw its frames into, made by the host
 * (RaHost.frame_targets). The family asks before its first frame and whenever the size changes;
 * the host then lets go of the images it gave before (after its own last use of them), so the
 * family must not use the old ones once it asks again. */
typedef struct RaFrameTargetRequest
{
    uint32_t struct_size;
    uint32_t width, height;
    uint32_t vk_format;   /* the images' VkFormat (the Xbox 360: VK_FORMAT_A2B10G10R10_UNORM_PACK32) */
    uint32_t image_count; /* how many (at most RA_FRAME_TARGETS_MAX)                                  */
    uint32_t vk_usage;    /* the VkImageUsageFlags the family's device needs on them                  */
} RaFrameTargetRequest;

#define RA_FRAME_TARGETS_MAX 4

typedef struct RaFrameTargets
{
    uint32_t struct_size;
    uint32_t handle_type; /* RaHandleType of everything below (Android: RA_HANDLE_AHARDWAREBUFFER) */
    uint32_t image_count;
    uint32_t reserved;
    void* images[RA_FRAME_TARGETS_MAX]; /* the host's; valid until the next frame_targets call      */
    /* the two timeline semaphores, starting at 0 (file descriptors as (intptr_t); the host's: the
     * family imports a dup()): fence_handle the family signals when an image is written,
     * release_fence_handle the host signals when it no longer reads it (family.h's RaFrame rules) */
    void* fence_handle;
    void* release_fence_handle;
    uint64_t generation; /* the host's number for this set (the frames carry the family's own) */
} RaFrameTargets;

/* Where the picture will be shown, for the family's choices. */
typedef struct RaFrameTarget
{
    uint32_t struct_size;
    uint32_t width, height; /* the game area (in the hub) or the window's inside, in pixels; 0 unknown yet */
    uint32_t focused;       /* 1: the game has keyboard focus                                 */
    uint32_t vsync;         /* 1: the player wants VSync (present waits for the display)      */
    uint32_t refresh_mhz;   /* the display's refresh rate in millihertz (60000 = 60 Hz), 0 unknown */
} RaFrameTarget;

/* ---------------------------------------------------------------------------------------- */
/* Consoles with more than one screen, and touch (revision 6)                                */
/* ---------------------------------------------------------------------------------------- */
/* The Nintendo DS, the 3DS and the Wii U show two pictures and are touched on one of them.
 * THE FAMILY SAYS WHAT ITS SCREENS ARE, THE HOST DECIDES WHERE THEY GO: the layout (stacked,
 * side by side, one large...), swapping screens, turning them and turning a finger or the mouse
 * back into a place on a screen are the host's (runtime/family/screens.h), the same for every
 * console. A family never asks where its screens are.
 *
 *   set_screens      once before the first picture, and again when a screen changes
 *   present_screens  instead of present(): one or more screens' pictures of one moment. They
 *                    are shown together. A screen that isn't in the call keeps its last picture
 *                    (the Wii U's TV may run at 60 and its GamePad at 30).
 *   touch            what is touched now, in the screen's own pixels, whatever the layout and
 *                    the internal resolution
 *
 * A host without them (RA_HAS_FIELD), or one that answers RA_ERR_UNSUPPORTED: the family hands
 * one picture with its screens stacked to present() instead.
 *
 * Lists of these structs are lists of POINTERS, and a picture is pointed to as well: every one of
 * them may grow at its end, and an array of a struct that has grown would have its second entry
 * at another place for each side. struct_size is set in each, by whoever made it. */

#define RA_SCREENS_MAX 4

typedef struct RaScreenInfo
{
    uint32_t struct_size;
    uint32_t width, height; /* the console's own pixels, never the internal resolution            */
    uint32_t touch;         /* 1: it can be touched                                               */
    uint32_t picture;       /* 0: a touch surface without a picture (the PlayStation Vita's back) */
    const char* name;       /* for menus: "Top screen", "GamePad"; read during the call only      */
} RaScreenInfo;

typedef enum RaScreenState
{
    RA_SCREEN_NEW = 0,      /* `frame` is a new picture                                        */
    RA_SCREEN_KEEP = 1,     /* as before (the same as leaving the screen out)                  */
    RA_SCREEN_OFF = 2,      /* the game has switched it off: an automatic layout leaves it out */
    RA_SCREEN_SAME_AS_0 = 3 /* it shows what screen 0 shows: likewise                          */
} RaScreenState;

typedef struct RaScreenFrame
{
    uint32_t struct_size;
    uint32_t screen;     /* its place in set_screens' list                                       */
    uint32_t eye;        /* 0: both eyes, or the left one of a stereo pair; 1: the right one     */
    RaScreenState state;
    const RaFrame* frame;/* RA_SCREEN_NEW: the picture, by the rules of present(); else may be null */
} RaScreenFrame;

typedef struct RaTouch
{
    uint32_t struct_size;
    uint32_t id;       /* the same finger keeps its number until it is lifted                   */
    float x, y;        /* the screen's own pixels, (0,0) the upper left; never quite the width or
                        * height: 0 <= x < width, 0 <= y < height                               */
    float pressure;    /* 0..1; 1 where the device can't tell                                   */
    uint64_t time_us;  /* when it was read (any steady microsecond clock)                       */
} RaTouch;

/* ---------------------------------------------------------------------------------------- */
/* Sound                                                                                     */
/* ---------------------------------------------------------------------------------------- */
/* The family hands its FINAL mix (everything the console would send to the TV) to the host.
 * The host owns the output device. It measures the loudest sample BEFORE it applies the
 * player's volume and mute, so a muted run (--mute, RECOMP_MUTE=1, every PC test run) still
 * reports real levels on the status line ("audio out ... frames/s, peak N"), the same way the
 * GameCube/Wii games do. Mute only silences the speakers; the mixing never stops.
 *
 * Push (audio_push): the family calls it from its own audio thread whenever a block is ready,
 * at the game's own pace. The host resamples to the device and keeps a short queue; if the
 * family is too fast the oldest sound is dropped, if too slow the host fills silence (both
 * are counted on the status line as "dropped" / "underruns").
 * Pull (RaFamily.audio_pull, optional): for a family that would rather be asked for sound by
 * the output's clock. [later: the host doesn't call it yet; families push] */

typedef enum RaSampleFormat
{
    RA_SAMPLES_S16 = 1, /* signed 16-bit integers      */
    RA_SAMPLES_F32 = 2  /* 32-bit floats, -1.0 to 1.0  */
} RaSampleFormat;

typedef struct RaAudioBlock
{
    uint32_t struct_size;
    RaSampleFormat format;
    const void* samples; /* interleaved: frame 0's channels, then frame 1's...                  */
    uint32_t frames;     /* how many frames (one frame = one sample for every channel)          */
    uint32_t channels;   /* 1 (mono), 2 (left, right) or 6 (5.1: L R C LFE SL SR); the host mixes down */
    uint32_t rate;       /* frames per second, e.g. 48000                                       */
} RaAudioBlock;

/* ---------------------------------------------------------------------------------------- */
/* Controllers and other input                                                               */
/* ---------------------------------------------------------------------------------------- */
/* The host owns every input device and the player's mappings (Options > Controllers,
 * profiles, hotkeys, the GameCube adapter, real Wii Remotes...). A family never opens a
 * device: it asks for the finished state of a port. */

/* A pad in the Xbox 360 controller's layout and ranges (XInput's): what every family that
 * expects a modern pad gets. Button bits are XInput's (0x1000 A, 0x2000 B, 0x0010 Start...). */
typedef struct RaPad
{
    uint32_t struct_size;
    uint32_t connected; /* 0: nothing plugged into this port          */
    uint16_t buttons;
    uint8_t lt, rt;     /* triggers, 0..255                            */
    int16_t lx, ly;     /* left stick, -32768..32767, up is positive   */
    int16_t rx, ry;     /* right stick                                 */
} RaPad;

/* A pointer on the game's picture (a Wii Remote's aim, a mouse, a touch, a light gun). */
typedef struct RaPointer
{
    uint32_t struct_size;
    uint32_t valid;   /* 0: pointing off the picture, or nothing to point with           */
    float x, y;       /* -1..1 across the picture, (0,0) the centre, y up                */
    uint32_t buttons; /* bit 0 primary (left / trigger), bit 1 secondary, bit 2 middle   */
} RaPointer;

/* BODY input, for Kinect games: where a player's joints are. Declared now so families and
 * games can be written against it; the host fills it from either source in a later batch:
 *  - POSED: built from the player's normal controls (a stick leans the body, a button
 *    jumps...) through the mapping window, for players without a sensor (batch 9);
 *  - SENSOR: from a real Kinect through an open driver (libfreenect / libfreenect2) or a
 *    separate helper program, never by linking Microsoft's proprietary Kinect runtime into
 *    the GPL program (owner decision D7; its own batch after batch 9).
 * Joints follow the Kinect for Xbox 360 skeleton (20 joints, metres, the sensor at 0,0,0,
 * looking along +z). The depth image is optional (some games read the player's outline). */
#define RA_BODY_JOINTS 20
#define RA_BODY_MAX 6

typedef enum RaBodySource
{
    RA_BODY_NONE = 0,
    RA_BODY_POSED = 1, /* made from the player's controls */
    RA_BODY_SENSOR = 2, /* a real sensor                    */
    /* (revision 5) a webcam: the skeleton found in a colour picture. It has no depth, so the
     * game's own depth-based recognisers can't see the player: a family answers the race from
     * RaMotionRace (the host reads those actions off the body) as it does for POSED. */
    RA_BODY_CAMERA = 3
} RaBodySource;

typedef struct RaJoint
{
    float x, y, z;  /* metres                                          */
    uint32_t state; /* 0 not tracked, 1 guessed (inferred), 2 tracked  */
} RaJoint;

typedef struct RaBody
{
    uint32_t tracked; /* 0: this slot is empty */
    RaJoint joint[RA_BODY_JOINTS];
} RaBody;

typedef struct RaBodyFrame
{
    uint32_t struct_size;
    RaBodySource source;
    uint64_t time_us;            /* when it was captured or made                              */
    uint32_t count;              /* bodies in use in body[]                                   */
    RaBody body[RA_BODY_MAX];
    const uint16_t* depth;       /* millimetres per pixel, rows top first, or NULL            */
    uint32_t depth_w, depth_h;   /* (depth and player_index stay valid until the next body() call) */
    const uint8_t* player_index; /* which body each depth pixel belongs to (0 none), or NULL  */
} RaBodyFrame;

/* ---------------------------------------------------------------------------------------- */
/* Motion (Kinect games without a sensor; revision 2)                                        */
/* ---------------------------------------------------------------------------------------- */
/* A Kinect game asks its Kinect library for skeleton frames, depth pictures, voice words and
 * gesture results. Without a sensor the host makes them from the player's ordinary controls
 * (a pad, the keyboard through the mappings, the mouse or a touch screen): one call of
 * motion_tick per sensor frame (30 a second) gives everything for that frame. The host does
 * no work at all for this until a family calls it, and opens no camera or microphone for it.
 *
 * The family turns what it gets into the game's own data (the per-title hooks: they know the
 * game's addresses and bit values; the host knows none of them).
 *
 * AT MOST TWO tracked skeletons, on every path (RA_MOTION_PLAYERS). The Kinect titles copy each
 * tracked skeleton into a list with room for two; a third or fourth overwrites the memory after
 * it (in Sonic Free Riders the Kinect thread's stop flag). The host never reports more.
 *
 * The skeleton frame below has the layout of the Kinect for Xbox 360 library's
 * NUI_SKELETON_FRAME (2736 bytes; each skeleton 448 bytes because the console's vectors are
 * 16-byte aligned), in the host's byte order. A family copies it to the console's memory 4
 * bytes at a time with each word byte-swapped (the 8-byte time stamp as one 8-byte swap). */

#define RA_MOTION_PLAYERS 2   /* the cap: never more tracked skeletons than this        */
#define RA_NUI_SKELETONS 6    /* slots in a skeleton frame                              */
#define RA_NUI_JOINTS 20      /* joints per skeleton (the Kinect v1 order, as RaBody)   */

/* Joint numbers (the Kinect v1 order): */
#define RA_JOINT_HIP_CENTER 0
#define RA_JOINT_SPINE 1
#define RA_JOINT_SHOULDER_CENTER 2
#define RA_JOINT_HEAD 3
#define RA_JOINT_SHOULDER_LEFT 4
#define RA_JOINT_ELBOW_LEFT 5
#define RA_JOINT_WRIST_LEFT 6
#define RA_JOINT_HAND_LEFT 7
#define RA_JOINT_SHOULDER_RIGHT 8
#define RA_JOINT_ELBOW_RIGHT 9
#define RA_JOINT_WRIST_RIGHT 10
#define RA_JOINT_HAND_RIGHT 11
#define RA_JOINT_HIP_LEFT 12
#define RA_JOINT_KNEE_LEFT 13
#define RA_JOINT_ANKLE_LEFT 14
#define RA_JOINT_FOOT_LEFT 15
#define RA_JOINT_HIP_RIGHT 16
#define RA_JOINT_KNEE_RIGHT 17
#define RA_JOINT_ANKLE_RIGHT 18
#define RA_JOINT_FOOT_RIGHT 19

/* Tracking states (skeletons and joints): */
#define RA_NUI_NOT_TRACKED 0
#define RA_NUI_POSITION_ONLY 1  /* a skeleton: position only; a joint: inferred */
#define RA_NUI_TRACKED 2

/* Enrolment index of a skeleton: not identified yet (the game then runs its identity check),
 * or identified as a guest with no profile. */
#define RA_NUI_UNIDENTIFIED 0xFFFFFFFFu
#define RA_NUI_GUEST 0xFFFFFFFEu

typedef struct RaNuiVector4
{
    float x, y, z, w; /* metres; w is 1 for a position */
} RaNuiVector4;

typedef struct RaNuiSkeletonData /* 448 bytes */
{
    uint32_t tracking_state;   /* RA_NUI_*                                          +0   */
    uint32_t tracking_id;      /* the player's id (1 and 2 for posed players)       +4   */
    uint32_t enrollment_index; /* RA_NUI_UNIDENTIFIED / RA_NUI_GUEST / a profile    +8   */
    uint32_t user_index;       /* the slot                                          +12  */
    RaNuiVector4 position;     /* the body's centre                                 +16  */
    RaNuiVector4 joint[RA_NUI_JOINTS];        /*                                    +32  */
    uint32_t joint_state[RA_NUI_JOINTS];      /* RA_NUI_*                           +352 */
    uint32_t quality_flags;    /* bits for a body cut off by the picture's edges    +432 */
    uint32_t padding[3];       /* the console's 16-byte alignment                   +436 */
} RaNuiSkeletonData;

typedef struct RaNuiSkeletonFrame /* 2736 bytes */
{
    uint64_t timestamp_ms;           /*                                            +0  */
    uint32_t frame_number;           /*                                            +8  */
    uint32_t flags;                  /*                                            +12 */
    RaNuiVector4 floor_clip_plane;   /* the floor as a plane (a, b, c, d)          +16 */
    RaNuiVector4 normal_to_gravity;  /*                                            +32 */
    RaNuiSkeletonData skeleton[RA_NUI_SKELETONS]; /*                               +48 */
} RaNuiSkeletonFrame;

/* What the game is showing, from the family (it knows the game's state). */
typedef enum RaMotionScene
{
    RA_MOTION_MENU = 0,            /* menus: the right hand is a cursor                  */
    RA_MOTION_RACE = 1,            /* playing: the body makes the race actions           */
    RA_MOTION_TWO_PLAYER_MENU = 2  /* a menu both players use (one forward hand each)   */
} RaMotionScene;

/* Things that happened in the game this frame, per player (bits of RaMotionTick.events). */
#define RA_MOTION_EVENT_TAKEOFF 0x001        /* the rider left the ground (opens the air-trick window) */
#define RA_MOTION_EVENT_PAGE_CHANGED 0x002   /* a new menu page: a cursor a pointer left on a button moves clear */
#define RA_MOTION_EVENT_IDENTIFIED 0x004     /* the game identified this player (as a guest) */
#define RA_MOTION_EVENT_FORGET 0x008         /* someone else steps in (a relay): not identified, hands down */
#define RA_MOTION_EVENT_NEW_CURSOR 0x010     /* the page wants a fresh hand raise before it shows a cursor */
#define RA_MOTION_EVENT_CENTRE_CURSOR 0x020  /* put the cursor in the middle (a SKIP button there) */
#define RA_MOTION_EVENT_CURSOR_PENDING 0x040 /* the game hasn't taken the raise yet: keep the hand raised */
#define RA_MOTION_EVENT_SKIP_HOLD 0x080      /* START held in a story scene: hand to the SKIP button */
#define RA_MOTION_EVENT_SKIP_RELEASE 0x100   /* START let go: the hand goes back */

#define RA_MOTION_NO_PAD 0xFFFFFFFFu
typedef struct RaMotionTick
{
    uint32_t struct_size;
    RaMotionScene scene;
    uint32_t players;                     /* local players the game has: 1 or 2 (more counts as 2) */
    uint32_t events[RA_MOTION_PLAYERS];   /* RA_MOTION_EVENT_* bits per player                     */
    float seconds;                        /* since the last tick; 0: one sensor frame (1/30 s)      */
    /* revision 7: the port whose pad moves each player, counted from 1 (RA_MOTION_NO_PAD: nobody's);
     * 0, or a family built before this field: the port of the player's own number */
    uint32_t pad_port[RA_MOTION_PLAYERS];
} RaMotionTick;

/* One player's race actions this frame, in the game's terms but not in its bits (the hook
 * writes those). Made from the controls by the host's tested default mapping:
 *   left stick: lean and steer; round in circles: a spin; up: lean forward
 *   A: hold to crouch (and fly with fly gear), let go to jump        X: kick dash (hold: paddle)
 *   B: hold to brake and grab        Y: switch stance        LB / RB: power skill left / right
 *   RT: item (held: shake; with the right stick: wipe the screen)
 *   right stick: up raises both hands, left / right reaches for rings at the side
 *   LT: hold hands (tag race: both players hold it) */
typedef struct RaMotionRace
{
    float lean;               /* -1 (left) .. 1 (right): the stick as held, NOT smoothed       */
    float stick_x, stick_y;   /* the left stick, -1..1 with dead zones (tricks, levers)        */
    float lean_forward;       /* 0..1: the stick pushed up                                     */
    uint32_t crouch;          /* 1 while A is held                                             */
    uint32_t jump;            /* 1 on the frame A is let go                                    */
    uint32_t fly;             /* 1 while A is held (fly gear's flap)                           */
    uint32_t kick_start;      /* 1 on the frame X is pressed                                   */
    uint32_t kick_release;    /* 1 on the frame X is let go (the dash fires)                   */
    float kick_held_seconds;  /* how long X has been held                                      */
    uint32_t paddle;          /* 1 every half second while X is held (swimming strokes)        */
    uint32_t brake_grab;      /* 1 while B is held                                             */
    float grab_held_seconds;
    uint32_t stance_switch;   /* 1 on the frame Y is pressed                                   */
    uint32_t power_left, power_right; /* 1 on the frame LB / RB is pressed                     */
    uint32_t item;            /* 1 while RT is held                                            */
    uint32_t shake;           /* 1 every third of a second while RT is held                    */
    float wipe_x, wipe_y;     /* the right stick while RT is held (else 0)                     */
    uint32_t raise_hands;     /* 1 while the right stick is pushed up                          */
    int32_t reach;            /* -1 left, 0 none, 1 right: the right stick, AT ANY TIME        */
    uint32_t hold_hands;      /* 1 while LT is held                                            */
    uint32_t hands_tracked;   /* 1 when a real body would show both hands (crouch, brake, stick pulled down) */
    uint32_t spinning;        /* 1 while the left stick goes round (270 degrees one way)        */
    float trick_turn_degrees; /* every turn of the left stick added up (the trick detector's total) */
    float turn_since_takeoff_degrees; /* the turn since the last take-off, including the quarter
                                         second before it (a spin started early still counts)  */
    uint32_t air_trick_window;/* 1 for a quarter second after a take-off (when tricks start)    */
    uint32_t bike_trick_hand; /* a bike's trick needs a raised hand: 0 none, 1 the right (a turn
                                 past +50 degrees), 2 the left (past -50)                       */
    uint32_t steer_direct;    /* 1: lean is from a control, skip the game's own lean smoothing
                                 (made for a real body; with a pad it lags)                     */
} RaMotionRace;

typedef struct RaMotionMenu
{
    uint32_t hand_raised;     /* 1: the right hand is up as a cursor; 0 down or still rising   */
    float cursor_x, cursor_y; /* where the game will put its cursor (1280x720 pixels), when up */
    uint32_t pointed;         /* 1: a mouse or a touch put it there                             */
    float still_seconds;      /* how long the cursor has rested (the game selects by resting)  */
} RaMotionMenu;

/* The menu's voice commands (pad buttons stand in for the words; RaMotionOut.voice_word). */
typedef enum RaVoiceWord
{
    RA_VOICE_NONE = 0,
    RA_VOICE_OK = 1,    /* A       */
    RA_VOICE_BACK = 2,  /* B       */
    RA_VOICE_START = 3, /* START   */
    RA_VOICE_PAUSE = 4, /* START while racing ("pause")      */
    RA_VOICE_UP = 5,    /* D-pad up                           */
    RA_VOICE_DOWN = 6,  /* D-pad down                         */
    RA_VOICE_NEXT = 7   /* X: a page with a Next button      */
} RaVoiceWord;

typedef struct RaMotionOut
{
    uint32_t struct_size;
    RaBodySource source;               /* RA_BODY_POSED                                       */
    uint32_t players;                  /* tracked skeletons in `frame` (never more than 2)    */
    RaNuiSkeletonFrame frame;          /* this frame's skeletons (host byte order)            */
    RaMotionRace race[RA_MOTION_PLAYERS];
    RaMotionMenu menu[RA_MOTION_PLAYERS];
    RaVoiceWord voice_word[RA_MOTION_PLAYERS]; /* a word "heard" this frame, per player       */
    int32_t ring_step[RA_MOTION_PLAYERS];      /* D-pad left / right: -1 / 1 (ring menus)     */
} RaMotionOut;

/* A Kinect v1 depth picture drawn from the last motion_tick's skeletons: each pixel is the
 * distance in millimetres shifted up 3 bits, with the player (1, 2; 0 none) in the low 3 bits,
 * rows top first, the sensor's own projection. The family gives the buffer. */
typedef struct RaMotionDepth
{
    uint32_t struct_size;
    uint32_t width, height;  /* 80x60, 320x240 or 640x480                                     */
    uint16_t* pixels;        /* width * height values, filled by the host                      */
    uint32_t pitch;          /* values from one row to the next (0: width)                     */
    uint32_t background_mm;  /* what pixels with no player show: 0 (no reading) or a far wall  */
} RaMotionDepth;

/* ---------------------------------------------------------------------------------------- */
/* Settings                                                                                  */
/* ---------------------------------------------------------------------------------------- */
/* A family lists its settings as rows. The hub shows them on that console's own pages
 * (Graphics, Controllers, Audio, System: the menus already split by console) next to the
 * rows every console shares (fullscreen, VSync, volume...), and stores them in the same
 * config.ini files: the hub's, with the game's own config.ini on top holding only what differs
 * for that game. The family reads the value in use with RaHost.setting(). [since batch 8:
 * the hub shows and stores the rows of the families it knows (Xbox 360, Xbox) in config.ini
 * sections named after the family's id, [x360] / [xbox]; a row it doesn't know gives its
 * default]
 *
 * The hub has to draw the rows before any game's library is loaded, so a family that wants its
 * rows shown keeps them in a header of their own that the hub includes too (the Xbox families:
 * cores/x360/host/x360_settings.h, cores/xbox/host/xbox_settings.h), and points `settings`
 * at the same array.
 *
 * gc_wii lists none: its settings are the hub's built-in rows, unchanged. */

typedef enum RaSettingType
{
    RA_SETTING_BOOL = 1,   /* "0" or "1"                                  */
    RA_SETTING_INT = 2,    /* a whole number between min and max          */
    RA_SETTING_FLOAT = 3,  /* a number between min and max                */
    RA_SETTING_CHOICE = 4, /* one of `choices` ("Off|Bilinear|Nearest")   */
    RA_SETTING_TEXT = 5    /* free text (a path, a server name)           */
} RaSettingType;

typedef struct RaSetting
{
    const char* key;     /* without the family's id: "resolution_scale" (stored as x360.resolution_scale) */
    const char* label;   /* what the row says                                                   */
    const char* help;    /* the tooltip: what it does, in plain words                           */
    const char* page;    /* "graphics", "controllers", "audio" or "system"                      */
    RaSettingType type;
    const char* def;     /* the default, as text                                                */
    const char* choices; /* RA_SETTING_CHOICE: the choices separated by '|'; else NULL. Each is
                          * "value" or "value=Label" (batch 8): the value is stored and is what
                          * setting() answers, the label is what the hub shows; def is a value */
    double min, max;     /* RA_SETTING_INT / FLOAT                                              */
    uint32_t live;       /* 1: apply_settings() takes it while playing; 0: "needs a restart"    */
} RaSetting;

/* ---------------------------------------------------------------------------------------- */
/* Folders, logs, crashes, notices, state                                                    */
/* ---------------------------------------------------------------------------------------- */

typedef enum RaPathKind
{
    RA_PATH_GAME = 1,        /* the game's own folder (games\<Name>\)                  */
    RA_PATH_SAVES = 2,       /* where its saves go (the family may make subfolders)    */
    RA_PATH_CACHE = 3,       /* things that can be made again (shader caches...)       */
    RA_PATH_LOGS = 4,        /* where logs and dumps go                                */
    RA_PATH_SCREENSHOTS = 5, /* where screenshots go                                   */
    RA_PATH_SYSTEM_CARD = 6  /* a file: the player's own System Card for the TurboGrafx-16's CDs; fails if there is none */
    /* (the installed game data: RaGameInfo.install_dir) */
} RaPathKind;

typedef enum RaLogLevel
{
    RA_LOG_DEBUG = 0,
    RA_LOG_INFO = 1,
    RA_LOG_WARN = 2,
    RA_LOG_ERROR = 3
} RaLogLevel;

typedef enum RaNoticeKind
{
    RA_NOTICE_INFO = 0,        /* blue border                                      */
    RA_NOTICE_ACHIEVEMENT = 1, /* gold border                                      */
    RA_NOTICE_WARNING = 2      /* amber border: something the player should know   */
} RaNoticeKind;

/* Whether the game is running or held (the hub shows it; Pause / Resume switch it). */
typedef enum RaRunState
{
    RA_STATE_STARTING = 0,
    RA_STATE_RUNNING = 1,
    RA_STATE_PAUSED = 2,
    RA_STATE_STOPPING = 3
} RaRunState;

/* ---------------------------------------------------------------------------------------- */
/* What the host gives a family                                                              */
/* ---------------------------------------------------------------------------------------- */
/* Every function may be called from any thread unless it says otherwise. `host` is the
 * table itself (pass it back). Strings the host returns stay valid as each call says. */
struct RaHost
{
    uint32_t struct_size;
    uint32_t abi; /* RA_FAMILY_ABI the host was built with */

    /* Folders: writes the folder for `kind` into out (zero-terminated). The folder exists
     * when this returns. */
    int (*path)(const RaHost* host, RaPathKind kind, char* out, size_t out_size);

    /* Settings: the value in use, as text, for one of this family's rows ("x360.vsync") or
     * one of the settings every console shares (their config.ini names: "vsync",
     * "fullscreen", "volume", "rumble", "internal_scale"...). On/off values are "1" / "0".
     * NULL: no such key. The text stays valid until the next apply_settings() call.
     * One key describes the host rather than a choice of the player's (batch 7b):
     * "adapter_luid": the graphics card the host's pictures are drawn on (Windows: the 8 bytes
     * of its LUID in memory order, as 16 lowercase hex digits; NULL where unknown). A family
     * that renders with a GPU device of its own uses that card, so present() can open its
     * images also on a computer with two graphics cards. */
    const char* (*setting)(const RaHost* host, const char* key);

    /* Pictures (see "Pictures" above). present: once per finished frame; frame_target: any
     * time (cheap). present returns RA_ERR_UNSUPPORTED for a kind this host can't show yet. */
    int (*present)(const RaHost* host, const RaFrame* frame);
    int (*frame_target)(const RaHost* host, RaFrameTarget* out);

    /* Sound (see "Sound" above): the final mix, pushed. */
    int (*audio_push)(const RaHost* host, const RaAudioBlock* block);

    /* Input: a port's pad after the player's mappings (port 0-3); the game's rumble back to the
     * device mapped to that port (0..65535 per motor, 0 0 = off; only with Rumble on); the
     * pointer; the body frame (RA_OK: one was written; RA_ERR_UNSUPPORTED: no body source); a
     * named game action from the recipe's input_actions (0..1, e.g. "lean_left"). Read them at
     * the console's polling rate; they are cheap. */
    int (*pad)(const RaHost* host, uint32_t port, RaPad* out);
    int (*rumble)(const RaHost* host, uint32_t port, uint16_t low, uint16_t high);
    int (*pointer)(const RaHost* host, uint32_t port, RaPointer* out); /* port 0: the mouse, a finger */
    int (*body)(const RaHost* host, RaBodyFrame* out);                 /* posed bodies of the last motion_tick (revision 2), at most 2 */
    float (*action)(const RaHost* host, const char* name);             /* [later: batch 9] */

    /* Logging: one line into the game's log, which the hub shows and every crash report
     * carries. category: a short word ("gpu", "apu") put in front, or NULL. */
    void (*log)(const RaHost* host, RaLogLevel level, const char* category, const char* text);

    /* Crash context: a fact a crash report should carry ("title_update" = "3"). The host's
     * crash handler catches every crash in the process and writes the report; a family that
     * installs a crash/fault handler of its own (e.g. for memory-mapped hardware) must pass
     * on everything that isn't its own, so the host's handler still sees real crashes. */
    void (*crash_note)(const RaHost* host, const char* key, const char* value);

    /* Overlay notice: a short message over the game for a few seconds (a toast on Android;
     * always a log line too). */
    void (*notice)(const RaHost* host, RaNoticeKind kind, const char* title, const char* text);

    /* ---- revision 2 (check with RA_HAS_FIELD(RaHost, host, motion_tick)) ---- */

    /* Motion (see "Motion" above): one call per sensor frame from the family's Kinect hook;
     * fills `out` for this frame. The first call starts the host's motion code; a game that
     * never calls it costs nothing. RA_ERR_UNSUPPORTED: this host has no motion support. */
    int (*motion_tick)(const RaHost* host, const RaMotionTick* tick, RaMotionOut* out);
    /* The depth picture of the last motion_tick (RA_ERR_ARGS for another size). */
    int (*motion_depth)(const RaHost* host, RaMotionDepth* io);

    /* ---- revision 4 (check with RA_HAS_FIELD(RaHost, host, frame_targets)) ---- */

    /* Pictures from a family's own GPU device: the host makes the images (and fences) it draws
     * its frames into (RaFrameTargets above); the frames then go to present() as
     * RA_FRAME_VULKAN_EXPORTED with out->handle_type. Called on the family's rendering thread,
     * rarely (a new size); it may take a few milliseconds. RA_ERR_UNSUPPORTED: this host
     * doesn't (Windows and Linux: the family makes them; an Android graphics driver that can't
     * share timeline semaphores), so the family makes and exports its own as before. A request
     * with image_count 0 only asks whether the host would (RA_OK or RA_ERR_UNSUPPORTED; nothing
     * is made). */
    int (*frame_targets)(const RaHost* host, const RaFrameTargetRequest* request, RaFrameTargets* out);

    /* ---- revision 6 (check with RA_HAS_FIELD(RaHost, host, touch)) ---- */

    /* Two screens and touch (see "Consoles with more than one screen" above).
     * This host takes pictures in memory (RA_FRAME_CPU_BGRA8) and no pictures in depth yet;
     * the player's "<id>.display" setting says how they are shown (family/screens_host.h) */
    int (*set_screens)(const RaHost* host, uint32_t count, const RaScreenInfo* const* screens);
    int (*present_screens)(const RaHost* host, uint32_t count, const RaScreenFrame* const* frames);
    /* Fills *out[0] .. *out[max - 1] for one screen and returns how many fingers there are (0:
     * none), or an RA_ERR_ value. Each out[i]->struct_size is set by the caller; the host writes
     * no field that lies beyond it. */
    int (*touch)(const RaHost* host, uint32_t screen, RaTouch* const* out, uint32_t max);
};

/* ---------------------------------------------------------------------------------------- */
/* What a family gives the host                                                              */
/* ---------------------------------------------------------------------------------------- */
/* The life of one game, in the order the host calls things:
 *
 *   probe   "is this game yours?"            cheap, no side effects, may be asked about any game
 *   open    load everything, ready to run    the game doesn't run yet; errors go into err
 *   start   run                              may never return on desktops: the main thread
 *                                            becomes the window's loop and the process ends
 *                                            with the game
 *   pause   hold / let go (1 / 0)            from the hub's Pause, the Android game menu
 *   state   running or paused?               polled twice a second for the hub
 *   reset   back to the console's power-on   optional (NULL: the hub restarts the child)
 *   apply_settings  the hub saved settings   take what can change while playing
 *   stop    the player pressed Stop          save what must be saved, quickly; the host ends
 *                                            the process right after (forcibly after 5 s)
 *
 * One game per process: there is never a second open() in the same process. pause, state,
 * apply_settings and stop may come from the host's pipe thread while the game runs. */
struct RaFamily
{
    uint32_t struct_size;
    uint32_t abi;              /* RA_FAMILY_ABI the family was built with                 */
    const char* id;            /* "gc_wii", "xbox", "x360": also its settings' prefix     */
    const char* name;          /* for logs and the hub: "GameCube / Wii"                  */
    const RaSetting* settings; /* its settings rows (see "Settings"), or NULL             */
    uint32_t setting_count;

    int (*probe)(const RaHost* host, const RaGameInfo* game); /* 1 yours, 0 not */
    RaGame* (*open)(const RaHost* host, const RaGameInfo* game, char* err, size_t err_size);
    int (*start)(RaGame* game);
    int (*pause)(RaGame* game, int paused);
    RaRunState (*state)(RaGame* game);
    int (*reset)(RaGame* game);          /* optional (NULL)                                 */
    int (*apply_settings)(RaGame* game); /* optional                                        */
    int (*stop)(RaGame* game);
    /* Optional: one extra part for the hub's status line (e.g. "GPU 3.1 ms"), into out. The
     * host writes the fps and audio parts itself. RA_ERR_UNSUPPORTED: nothing to add. */
    int (*status)(RaGame* game, char* out, size_t out_size);
    /* Optional: sound by the output's clock instead of audio_push. [later] */
    int (*audio_pull)(RaGame* game, RaAudioBlock* out, uint32_t frames_wanted);
    /* Optional: called by the host's crash handler before it writes a report, to flush a log
     * or note what the console was doing. Must not allocate or take locks: the process is
     * already broken. (Called by the Windows crash handler since batch 6.) */
    void (*on_crash)(RaGame* game);
};

/* A family in a DLL / .so exports one function with this shape under this name (the host
 * looks it up). host_abi: the host's RA_FAMILY_ABI; a family that can't serve that version
 * returns NULL. A family compiled into the exe has a function of the same shape under its
 * own name (gc_wii: GcWii_Family). */
typedef const RaFamily* (*RaFamilyGetFn)(uint32_t host_abi);
#define RA_FAMILY_GET_NAME "ra_family_get"

#ifdef __cplusplus
}
#endif

#endif /* RECOMPARCH_FAMILY_H */

/* MIT License
 *
 * Copyright (c) 2026 Flankrat and the RecompArch contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy of this
 * software and associated documentation files (the "Software"), to deal in the Software
 * without restriction, including without limitation the rights to use, copy, modify, merge,
 * publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons
 * to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or
 * substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR
 * PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE
 * FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
 * OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */
