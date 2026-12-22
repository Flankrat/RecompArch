// SPDX-License-Identifier: MIT (recipes/x360/LICENSE)
// Sonic Free Riders without a Kinect sensor: the Kinect library's functions, the menus' voice
// words and hand-only dialogs, and the system panels a Kinect game opens. See kinect.h for how
// the parts fit; the race is kinect_race.cpp. RecompArch's own code.
//
// What each hook answers (the game's function addresses; "NUI" is the Kinect library):
//   8276FD88 NuiInitialize            success (there is nothing to open)
//   8276DF30 NuiShutdown              stops the skeleton frame signal
//   82770668 skeleton tracking on     signals the game's "next frame" event 30 times a second
//   8276FEE0 skeleton tracking off    stops it
//   827707B0 next skeleton frame      one call of the host's motion_tick: the posed skeletons
//                                     (at most two, K4), byte-swapped into the game's frame
//   82764620 identify a skeleton      at once, as a guest with no profile
//   82764728 a skeleton's profile     "none" for a guest, where the profile loader asks
//   82768C40 / 82767148 / 82767458    the depth camera (the host's picture drawn from the
//                                     skeletons); no colour camera
//   827701A0 NuiTransformSmooth       nothing to smooth: a posed skeleton is exact
//   824D0D70 device status            a sensor is connected
//   824D0CE0                          the storage device panel: the hard disk, at once
//   824578F0                          (the menus' update: only noted, for the START rule below)
//   824D0CE8 / 824D0CB0 / 824D0CA8 / 824D0CC0 / 82764490   the system panels (message box,
//                                     Kinect sign-in, Kinect Guide, "controller required",
//                                     troubleshooter): answered at once, as a player would
//   82494658 input update             the word the pad "said" this frame (voice commands)
//   823EF348 hand-only dialog         A / B choose its buttons directly
//   8246A6D0 ring menu step           D-pad left / right turn the ring
//   8244C7A8 start-up logos           A, B, START or BACK skip them
#include <rex/kernel/object/event_object.h>
#include <rex/kernel/object/notification_broadcaster.h>
#include <rex/kernel/object/object_table.h>
#include <rex/kernel/heap.h>
#include <rex/kernel/title_runtime.h>
#include <rex/ppc/hook.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include "kinect.h"

using namespace fr;

namespace fr {
namespace {

// ---------------------------------------------------------------- switches and logging
bool EnvOff(const char* name) {
  const char* v = std::getenv(name);
  return v && *v == '0';
}

std::once_flag g_decided;
bool g_emulating = false;

void Decide() {
  std::call_once(g_decided, [] {
    g_emulating = recomparch::x360::GameMotionHost() != nullptr && !EnvOff("RECOMP_FR_KINECT");
    if (g_emulating)
      recomparch::x360::GameLog(RA_LOG_INFO,
                                "Free Riders: Kinect made from the controls (posed body from the host's motion "
                                "service; no camera, sensor or microphone). RECOMP_FR_KINECT=0 turns it off.");
  });
}

}  // namespace

bool Emulating() {
  Decide();
  return g_emulating;
}
const RaHost* Motion() { return Emulating() ? recomparch::x360::GameMotionHost() : nullptr; }

void Logf(RaLogLevel level, const char* format, ...) {
  char text[512];
  va_list args;
  va_start(args, format);
  std::vsnprintf(text, sizeof(text), format, args);
  va_end(args);
  recomparch::x360::GameLog(level, text);
}

// ---------------------------------------------------------------- the race actions, per game frame
namespace {
std::mutex g_raceLock;
RaMotionRace g_raceLatest[RA_MOTION_PLAYERS]{};   // the last sensor frame's
RaMotionRace g_raceEdges[RA_MOTION_PLAYERS]{};    // one-frame actions not yet taken by the game
FrameRace g_raceFrame;
u32 g_players = 1;
std::atomic<u32> g_gameFrame{0};

// the one-frame actions of RaMotionRace (everything else is a level: as held now)
void AddEdges(RaMotionRace& into, const RaMotionRace& r) {
  into.jump |= r.jump;
  into.kick_start |= r.kick_start;
  into.kick_release |= r.kick_release;
  into.paddle |= r.paddle;
  into.stance_switch |= r.stance_switch;
  into.power_left |= r.power_left;
  into.power_right |= r.power_right;
  into.shake |= r.shake;
}
void TakeEdges(RaMotionRace& into, const RaMotionRace& edges) {
  into.jump = edges.jump;
  into.kick_start = edges.kick_start;
  into.kick_release = edges.kick_release;
  into.paddle = edges.paddle;
  into.stance_switch = edges.stance_switch;
  into.power_left = edges.power_left;
  into.power_right = edges.power_right;
  into.shake = edges.shake;
}
}  // namespace

void PublishRace(const RaMotionRace race[RA_MOTION_PLAYERS], u32 players) {
  std::lock_guard g(g_raceLock);
  for (u32 i = 0; i < RA_MOTION_PLAYERS; i++) {
    g_raceLatest[i] = race[i];
    AddEdges(g_raceEdges[i], race[i]);
  }
  g_players = players;
}

void TakeRaceFrame() {
  const u32 frame = g_gameFrame.fetch_add(1, std::memory_order_relaxed) + 1;
  std::lock_guard g(g_raceLock);
  for (u32 i = 0; i < RA_MOTION_PLAYERS; i++) {
    RaMotionRace r = g_raceLatest[i];
    TakeEdges(r, g_raceEdges[i]);
    g_raceEdges[i] = RaMotionRace{};
    g_raceFrame.crouchFrames[i] = r.crouch ? g_raceFrame.crouchFrames[i] + 1 : 0;
    g_raceFrame.r[i] = r;
  }
  g_raceFrame.frame = frame;
}

FrameRace RaceFrame() {
  std::lock_guard g(g_raceLock);
  return g_raceFrame;
}

u32 PlayersInFrame() {
  std::lock_guard g(g_raceLock);
  return g_players;
}

u32 GameFrame() { return g_gameFrame.load(std::memory_order_relaxed); }

namespace {
std::atomic<bool> g_sensorBody{false};   // the last skeleton frame came from a real sensor
}
bool SensorBody() { return g_sensorBody.load(); }
bool SetSensorBody(bool on) { return g_sensorBody.exchange(on); }

}  // namespace fr

// ---------------------------------------------------------------- the console's kernel, from here
namespace {

// Signals a guest event by its handle (any thread). False: no such event.
bool SetGuestEvent(u32 handle) {
  rex::kernel::TitleRuntime* rt = REX_RUNTIME();
  if (!rt || !handle) return false;
  auto ev = rt->GetObjectTable().Get<rex::kernel::EventObject>(handle);
  if (!ev) return false;
  ev->Set();
  return true;
}

// A system panel opened (1) or closed (0): the game counts on seeing both, in two different
// frames (its notification pump reads everything queued at once, and one page waits for the
// "open" before it looks for the "close").
constexpr u32 kSystemUiNotification = 9;   // XN_SYS_UI
std::atomic<u32> g_closePanelAfter{0};      // 0, or the skeleton frame after which "closed" is sent
std::atomic<u32> g_skeletonFrames{0};

void Broadcast(u32 id, u32 data) {
  if (rex::kernel::TitleRuntime* rt = REX_RUNTIME()) rt->GetNotificationBroadcaster().BroadcastNotification(id, data);
}
void PanelShownAndClosed() {
  Broadcast(kSystemUiNotification, 1);
  // closed two sensor frames (~66 ms, several game frames) later: NuiSkeletonGetNextFrame's hook
  g_closePanelAfter.store(g_skeletonFrames.load() + 2);
}
void SendPendingPanelClose() {
  u32 after = g_closePanelAfter.load();
  if (after && g_skeletonFrames.load() >= after && g_closePanelAfter.compare_exchange_strong(after, 0))
    Broadcast(kSystemUiNotification, 0);
}

// An asynchronous system call finished at once: its XOVERLAPPED (+0 result, +4 length,
// +12 event handle, +24 extended error) says so and its event is signalled.
void CompleteOverlapped(u8* base, u32 overlapped, u32 result) {
  Store32(base, overlapped + 0, result);
  Store32(base, overlapped + 4, 0);
  Store32(base, overlapped + 24, result);
  if (const u32 ev = Load32(base, overlapped + 12)) SetGuestEvent(ev);
}

// UTF-16 (big-endian) words in guest memory, made once, for the voice field
u32 GuestWideString(u8* base, const char* text) {
  rex::kernel::TitleRuntime* rt = REX_RUNTIME();
  if (!rt) return 0;
  const size_t n = std::strlen(text);
  const u32 at = rt->GetGuestHeap().SystemHeapAlloc(u32((n + 1) * 2));
  if (!at) return 0;
  for (size_t i = 0; i <= n; i++) Store16(base, at + u32(i * 2), u16(u8(text[i])));
  return at;
}

// ---------------------------------------------------------------- the skeleton frame signal
// The game waits on the event it gave NuiSkeletonTrackingEnable before it asks for a frame; a
// sensor sets it 30 times a second.
struct FrameSignal {
  std::mutex lock;
  std::thread thread;
  std::atomic<bool> stop{false};
  std::atomic<u32> handle{0};

  void Start(u32 h) {
    Stop();
    std::lock_guard g(lock);
    handle = h;
    stop = false;
    thread = std::thread([this] {
      using clock = std::chrono::steady_clock;
      auto next = clock::now();
      while (!stop.load()) {
        next += std::chrono::microseconds(33333);
        std::this_thread::sleep_until(next);
        if (stop.load()) break;
        if (!SetGuestEvent(handle.load())) {
          // (the runtime is gone, or the game closed the event: nothing more to signal)
          if (!REX_RUNTIME()) break;
        }
        // a late wake (the PC was busy) doesn't make a burst of catch-up frames
        if (clock::now() - next > std::chrono::milliseconds(100)) next = clock::now();
      }
    });
  }
  void Stop() {
    std::lock_guard g(lock);
    stop = true;
    if (thread.joinable()) thread.join();
  }
  ~FrameSignal() { Stop(); }
};
FrameSignal g_signal;

}  // namespace

// ---------------------------------------------------------------- the Kinect library
REX_EXTERN(__imp__sub_8276FD88);
REX_EXTERN(__imp__sub_8276DF30);
REX_EXTERN(__imp__sub_82770668);
REX_EXTERN(__imp__sub_8276FEE0);
REX_EXTERN(__imp__sub_827707B0);
REX_EXTERN(__imp__sub_82764620);
REX_EXTERN(__imp__sub_82764728);
REX_EXTERN(__imp__sub_827701A0);

// NuiInitialize(flags, ...): nothing to open, it succeeds
REX_HOOK_RAW(sub_8276FD88) {
  if (!Emulating()) return __imp__sub_8276FD88(ctx, base);
  Logf(RA_LOG_INFO, "Free Riders: NuiInitialize flags 0x%X: answered (no sensor needed)", ctx.r3.u32);
  ctx.r3.u64 = 0;
}

// NuiShutdown()
REX_HOOK_RAW(sub_8276DF30) {
  if (!Emulating()) return __imp__sub_8276DF30(ctx, base);
  g_signal.Stop();
  ctx.r3.u64 = 0;
}

// NuiSkeletonTrackingEnable(next frame event, flags)
REX_HOOK_RAW(sub_82770668) {
  if (!Emulating()) return __imp__sub_82770668(ctx, base);
  Logf(RA_LOG_INFO, "Free Riders: skeleton tracking on (event 0x%X, flags 0x%X): 30 frames a second", ctx.r3.u32,
       ctx.r4.u32);
  if (ctx.r3.u32) g_signal.Start(ctx.r3.u32);
  ctx.r3.u64 = 0;
}

// NuiSkeletonTrackingDisable()
REX_HOOK_RAW(sub_8276FEE0) {
  if (!Emulating()) return __imp__sub_8276FEE0(ctx, base);
  g_signal.Stop();
  ctx.r3.u64 = 0;
}

// NuiTransformSmooth(frame, parameters): the library's own filter needs the library opened by
// the original NuiInitialize; a posed skeleton needs no smoothing anyway (the host eases it), and
// a real Kinect's skeletons are smoothed once by the host with the same filter (batch 13).
REX_HOOK_RAW(sub_827701A0) {
  if (!Emulating()) return __imp__sub_827701A0(ctx, base);
  ctx.r3.u64 = 0;
}

// ---------------------------------------------------------------- skeleton frames
namespace {
// What the game did that the host's posing needs to know (RA_MOTION_EVENT_*), per player,
// collected between two sensor frames.
std::atomic<u32> g_events[RA_MOTION_PLAYERS];
}  // namespace
void fr::AddEvent(u32 player, u32 bits) {
  if (player < RA_MOTION_PLAYERS) g_events[player].fetch_or(bits);
}
namespace {

// ---- who the first player is
// The game saves only for a player it knows by a gamer profile, and it learns the profile from
// the Kinect's identity check: an enrolment number (0..7) that belongs to a signed-in user (0..3).
// The console the game runs on here has one local profile signed in (ReXGlue's, user 0), so the
// first player is recognised as its owner: enrolment 0, user 0. The game then keeps its save file
// (records, story progress, gear) for them. Everybody else is a guest, as is the first player with
// RECOMP_FR_PROFILE=0 or without a signed-in profile.
constexpr u32 kOwnerEnrollment = 0, kOwnerUser = 0, kNoUser = 254;
bool OwnerPlays(PPCContext& ctx, u8* base) {
  static const bool wanted = !EnvOff("RECOMP_FR_PROFILE");
  // (824D0708: the game's own "is this user signed in", XamUserGetSigninState)
  return wanted && CallGuest(ctx, base, 0x824D0708u, kOwnerUser) - 1 < 2u;
}
std::atomic<bool> g_ownerIdentified{false};

// ---- START in a story scene
// The story's scenes (World Grand Prix) offer SKIP to a hand held in the middle of the picture.
// While START is held there the host puts the hand on it, and back when it is let go. A story
// scene is known by what is missing: no race, and neither the menus nor the title nor a dialog
// have run for half a second (START means something else in all of those).
std::atomic<u32> g_menuFrame{0};     // the game frame the menus or the title last ran
bool g_skipHeld[RA_MOTION_PLAYERS] = {};
bool StoryScene(u8* base) { return !Racing(base) && GameFrame() - g_menuFrame.load() > 30; }
void SkipEvents(u8* base, const RaHost* h, u32 players) {
  const bool story = StoryScene(base);
  for (u32 i = 0; i < RA_MOTION_PLAYERS; i++) {
    RaPad p{};
    p.struct_size = sizeof(p);
    const bool held = story && i < players && h->pad(h, i, &p) == RA_OK && p.connected && (p.buttons & 0x0010);
    if (held == g_skipHeld[i]) continue;
    g_skipHeld[i] = held;
    AddEvent(i, held ? RA_MOTION_EVENT_SKIP_HOLD : RA_MOTION_EVENT_SKIP_RELEASE);
    Logf(RA_LOG_INFO, "Free Riders: story scene, START %s (player %u)", held ? "held: hand to SKIP" : "let go", i + 1);
  }
}

// ---- a new menu page: a cursor a mouse or finger left on a button moves clear of the next
// page's buttons
std::atomic<int> g_menuPage{-1};     // the menus' page now (its kind), noted by the menus' update
void PageEvents(u8* base) {
  static u32 lastScene = 0;
  static int lastPage = -1;
  const u32 manager = Load32(base, kSceneManager);
  const u32 scene = manager ? Load32(base, manager + 8740) : 0;
  const int page = g_menuPage.load();
  if (scene == lastScene && page == lastPage) return;
  lastScene = scene, lastPage = page;
  for (u32 i = 0; i < RA_MOTION_PLAYERS; i++) AddEvent(i, RA_MOTION_EVENT_PAGE_CHANGED);
  Logf(RA_LOG_INFO, "Free Riders: scene %d, menu page %d%s", int32_t(scene), page, Load8(base, kTwoPlayerMenu) ? " (two players)" : "");
}

// The menus' last voice word and ring step per player, from the sensor frame, kept until the
// game's input update takes them.
std::atomic<u32> g_wordPending[RA_MOTION_PLAYERS];
std::atomic<int> g_ringPending[RA_MOTION_PLAYERS];

// The tracking id of the skeleton that plays as the game's player `slot`, 0 for nobody
u32 SeatedSkeleton(u8* base, u32 slot) {
  const u32 box = Load32(base, kKinectBox);
  const u32 record = box ? Load32(base, box + kBoxPlayers + slot * 4) : 0;
  const u32 skeleton = record ? Load32(base, record + kRecordSkeleton) : 0;
  return skeleton ? Load32(base, skeleton + 4) : 0;
}

// 1 or 2 players: a second skeleton steps in while a second controller is connected
// (RECOMP_FR_PLAYERS=1 or 2 decides instead).
// The game's first player is whoever it notices first; of two people noticed together, the one
// further to -x in the sensor's space (the host stands controller 1's there). With both in
// one spot it was the second controller's: player 2 had the left half of the screen, the profile's
// owner was "player 2" and nothing was saved. So the second skeleton comes only once the first is
// the game's first player, and steps back if it ever has that place itself.
u32 ConnectedPlayers(const RaHost* h);
u32 Players(u8* base, const RaHost* h) {
  static bool firstSeated = false;
  const u32 first = SeatedSkeleton(base, 0);
  if (first) firstSeated = first != 2;
  const u32 n = ConnectedPlayers(h);
  return n == 2 && firstSeated ? 2 : 1;
}
u32 ConnectedPlayers(const RaHost* h) {
  static const int forced = [] {
    const char* v = std::getenv("RECOMP_FR_PLAYERS");
    return v && (*v == '1' || *v == '2') ? *v - '0' : 0;
  }();
  if (forced) return u32(forced);
  RaPad p{};
  p.struct_size = sizeof(p);
  return h->pad(h, 1, &p) == RA_OK && p.connected ? 2 : 1;
}

// The game's skeleton frame (big-endian) from the host's (host byte order): every 4-byte word
// swapped, the 8-byte time stamp as one value.
void CopyFrame(u8* base, u32 to, const RaNuiSkeletonFrame& f) {
  static_assert(sizeof(RaNuiSkeletonFrame) == 2736, "the console's NUI_SKELETON_FRAME");
  u8* dst = Host(base, to);
  const uint64_t ts = __builtin_bswap64(f.timestamp_ms);
  std::memcpy(dst, &ts, 8);
  const u8* src = reinterpret_cast<const u8*>(&f);
  for (size_t at = 8; at < sizeof(f); at += 4) {
    u32 w;
    std::memcpy(&w, src + at, 4);
    w = __builtin_bswap32(w);
    std::memcpy(dst + at, &w, 4);
  }
}

// ---- the relay race: one Kinect, the racers taking turns
// The game waits for the racer in front of the sensor to walk off and for somebody new to step in
// (on the menus' "swap out" pages: the menu manager's +104 bit 8; in the race at the gate that ends
// a leg: kRelayRace). With controllers A or BACK on any of them is the swap: no skeleton for a
// second and a half, then one under a new tracking id, which the game identifies as another guest.
// After the relay the first player comes back the same way, as themselves.
constexpr u32 kSwapFrames = 45;
std::atomic<u32> g_menuFlags{0};     // the menu manager's +104, noted by the menus' update
struct Relay {
  u32 id = 1, next = 3;   // the tracking id of the racer in front of the sensor, and the next one's
  u32 away = 0;           // sensor frames until somebody stands there again
  bool gateDone = false;  // (one swap for each arrival at the gate)
  bool held = true;       // A or BACK was down in the last frame
};
Relay g_relay;
std::atomic<u32> g_relayId{1};
void Swap(u32 id) {
  g_relay.id = id;
  g_relay.away = kSwapFrames;
  g_relayId.store(id);
  AddEvent(0, RA_MOTION_EVENT_FORGET);
  Logf(RA_LOG_INFO, "Free Riders: relay: the racer walks off, the next one (skeleton %u) comes", id);
}
bool RelayMode(u8* base) { return Load8(base, kTeamMode) == 3; }
void RelayTick(u8* base, const RaHost* h) {
  bool down = false;
  for (u32 i = 0; i < 4; i++) {
    RaPad p{};
    p.struct_size = sizeof(p);
    if (h->pad(h, i, &p) == RA_OK && p.connected && (p.buttons & 0x1020)) down = true;
  }
  const bool pressed = down && !g_relay.held;
  g_relay.held = down;
  if (g_relay.away) {
    g_relay.away--;
    return;
  }
  if (!RelayMode(base)) {
    if (g_relay.id != 1) Swap(1);
    return;
  }
  const u32 race = Racing(base) ? Load32(base, kRelayRace) : 0;
  const bool gate = race && Load32(base, race + 452) == 3;
  if (!gate) g_relay.gateDone = false;
  const bool page = !Racing(base) && GameFrame() - g_menuFrame.load() < 5 && (g_menuFlags.load() & 8);
  if (!pressed || !(page || (gate && !g_relay.gateDone))) return;
  g_relay.gateDone = gate;
  Swap(g_relay.next++);
}

}  // namespace

// NuiSkeletonGetNextFrame(wait ms, frame): one sensor frame from the host
REX_HOOK_RAW(sub_827707B0) {
  const RaHost* h = Motion();
  if (!h) return __imp__sub_827707B0(ctx, base);
  const u32 frame = ctx.r4.u32;
  if (!frame) {
    ctx.r3.u64 = 0x80070057u;   // E_INVALIDARG, as the library answers
    return;
  }
  static thread_local RaMotionOut out;
  static auto last = std::chrono::steady_clock::now();
  const auto now = std::chrono::steady_clock::now();
  const float seconds = std::chrono::duration<float>(now - last).count();
  last = now;

  RaMotionTick tick{};
  tick.struct_size = sizeof(tick);
  RelayTick(base, h);
  tick.players = RelayMode(base) ? 1 : Players(base, h);
  const bool twoPlayerMenu = tick.players == 2 && !Racing(base) && Load8(base, kTwoPlayerMenu);
  tick.scene = Racing(base) ? RA_MOTION_RACE : twoPlayerMenu ? RA_MOTION_TWO_PLAYER_MENU : RA_MOTION_MENU;
  SkipEvents(base, h, tick.players);
  PageEvents(base);
  for (u32 i = 0; i < RA_MOTION_PLAYERS; i++) tick.events[i] = g_events[i].exchange(0);
  tick.seconds = seconds > 0.25f ? 0.0f : seconds;   // (a long gap: one plain sensor frame)
  out = RaMotionOut{};
  out.struct_size = sizeof(out);
  if (h->motion_tick(h, &tick, &out) != RA_OK) {
    ctx.r3.u64 = 0x83010001u;   // E_NUI_FRAME_NO_DATA: the game asks again later
    return;
  }
  CopyFrame(base, frame, out.frame);
  // Who each skeleton is (448 bytes each from +48: +0 state, +4 tracking id, +8 enrolment, +12 the
  // signed-in user): the first player, once recognised, carries the profile's enrolment and user;
  // everybody else is no user (254). The title saves for the last skeleton it finds with a user,
  // so a guest who said "user 1" made it wait for that user's save for good.
  // The game asks who somebody is only while the frame says "not identified yet", and forgets the
  // answer when they leave the picture or it starts over: so the frame says who they are only while
  // the game itself knows it. (A second player it had forgotten was never let into a menu again.)
  const u32 sensorOwner = Load32(base, kSensorOwner);
  const u32 identities = sensorOwner ? sensorOwner + kIdentity : 0;
  const bool ownerThere = g_ownerIdentified.load() && g_relay.id == 1;
  for (u32 at = frame + 48; at < frame + 48 + 6 * 448; at += 448) {
    const bool owner = ownerThere && Load32(base, at) == 2 && Load32(base, at + 4) == 1 &&
                       Load32(base, at + 8) == u32(RA_NUI_GUEST);
    if (owner) Store32(base, at + 8, kOwnerEnrollment);
    if (identities && Load32(base, at) == 2 && Load32(base, identities + (at - frame - 48) / 448 * 4) != 2)
      Store32(base, at + 8, u32(RA_NUI_UNIDENTIFIED));
    Store32(base, at + 12, owner ? kOwnerUser : kNoUser);
  }
  // (a relay: nobody there, or the racer whose turn it is)
  if (g_relay.away || g_relay.id != 1)
    for (u32 at = frame + 48; at < frame + 48 + 6 * 448; at += 448) {
      if (g_relay.away)
        std::memset(Host(base, at), 0, 448);
      else if (Load32(base, at) == 2 && Load32(base, at + 4) == 1)
        Store32(base, at + 4, g_relay.id);
    }
  const bool sensor = out.source == RA_BODY_SENSOR;
  if (SetSensorBody(sensor) != sensor)
    Logf(RA_LOG_INFO, "Free Riders: skeletons from %s", sensor ? "a real Kinect (the game's own detectors decide)" : "the controls");
  PublishRace(out.race, std::min<u32>(out.players ? out.players : 1, RA_MOTION_PLAYERS));
  for (u32 i = 0; i < RA_MOTION_PLAYERS; i++) {
    if (out.voice_word[i] != RA_VOICE_NONE) g_wordPending[i].store(u32(out.voice_word[i]));
    if (out.ring_step[i]) g_ringPending[i].store(out.ring_step[i]);
  }
  const u32 n = g_skeletonFrames.fetch_add(1) + 1;
  SendPendingPanelClose();
  if (n == 1) Logf(RA_LOG_INFO, "Free Riders: first skeleton frame (%u player(s), %u tracked)", tick.players, out.players);
  ctx.r3.u64 = 0;
}

// NuiIdentityIdentify(tracking id, flags, callback, context): the game asks who a new skeleton
// is before it lets them play. Answered at once: the profile's owner (OwnerPlays) or a guest. The
// callback gets the finished operation (+0 1: identity done, +4 the tracking id, +8 the result
// S_OK, +12 the enrolment), and the call says "pending" as the library's does.
REX_HOOK_RAW(sub_82764620) {
  if (!Emulating()) return __imp__sub_82764620(ctx, base);
  const u32 trackingId = ctx.r3.u32, flags = ctx.r4.u32, callback = ctx.r5.u32, context = ctx.r6.u32;
  if (flags) {
    ctx.r3.u64 = 0x80070057u;
    return;
  }
  // the message on the guest stack below the caller's frame; the callback's own frame below it
  const u32 callerSp = ctx.r1.u32;
  const u32 message = (callerSp - 0x80) & ~15u;
  for (u32 i = 0; i < 32; i += 4) Store32(base, message + i, 0);
  Store32(base, message + 0, 1);
  Store32(base, message + 4, trackingId);
  const bool owner = trackingId == 1 && OwnerPlays(ctx, base);
  if (trackingId == 1) g_ownerIdentified.store(owner);
  Store32(base, message + 12, owner ? kOwnerEnrollment : u32(RA_NUI_GUEST));
  if (trackingId == g_relayId.load()) AddEvent(0, RA_MOTION_EVENT_IDENTIFIED);
  else if (trackingId >= 1 && trackingId <= RA_MOTION_PLAYERS) AddEvent(trackingId - 1, RA_MOTION_EVENT_IDENTIFIED);
  Logf(RA_LOG_INFO, "Free Riders: skeleton %u identified as %s", trackingId, owner ? "the profile's owner" : "a guest");
  if (callback) {
    ctx.r1.u64 = message - 0x10;
    CallGuest(ctx, base, callback, context, message);
    ctx.r1.u64 = callerSp;
  }
  ctx.r3.u64 = 0x8000000Au;   // E_PENDING
}

// The identity's profile (enrolment, out: out+0 the user it signed in as, 254 none; out+4 bit 0
// when the enrolment is somebody's, bit 30 when they aren't signed in). The owner's enrolment
// is user 0; no other is taken. The game's profile loader (82491458..82491C78) asks with a guest's enrolment and
// would wait ten seconds for a refusal to time out: a guest has none, answered at once.
REX_HOOK_RAW(sub_82764728) {
  const u32 enrollment = ctx.r3.u32, out = ctx.r4.u32, caller = u32(ctx.lr);
  if (Emulating() && out && enrollment < 8 && g_ownerIdentified.load()) {
    const bool owner = enrollment == kOwnerEnrollment;
    Store32(base, out, owner ? kOwnerUser : kNoUser);
    Store32(base, out + 4, owner ? 1 : 0);
    ctx.r3.u64 = 0;
    return;
  }
  if (!Emulating() || enrollment < 8 || !out || caller < 0x82491458u || caller >= 0x82491C78u)
    return __imp__sub_82764728(ctx, base);
  Store32(base, out, 254);
  Store32(base, out + 4, 0);
  ctx.r3.u64 = 0;
}

// The Kinect manager's list of tracked skeletons (82438EB0, the manager's skeleton part: it
// reads the frame copy at its +16 and writes the slot of each TRACKED skeleton from its +7740
// on, with room for two and no bound: a third lands on +7748, a fourth on +7752, the skeleton
// thread's stop flag). The host never tracks more than two (K4); logged now and then as the
// in-game check of that.
REX_EXTERN(__imp__sub_82438EB0);
REX_HOOK_RAW(sub_82438EB0) {
  const u32 skel = ctx.r3.u32;
  __imp__sub_82438EB0(ctx, base);
  if (!Emulating() || !skel) return;
  static auto last = std::chrono::steady_clock::time_point{};
  const auto now = std::chrono::steady_clock::now();
  if (now - last < std::chrono::seconds(10)) return;
  last = now;
  Logf(RA_LOG_INFO, "Free Riders: tracked list (0x%08X +7740): slots %d %d; +7748 %08X; stop flag +7752 %08X", skel,
       int32_t(Load32(base, skel + kSkelTracked)), int32_t(Load32(base, skel + kSkelTracked + 4)),
       Load32(base, skel + kSkelTracked + 8), Load32(base, skel + kSkelStopFlag));
}

// ---------------------------------------------------------------- the cameras
// The game's image stream objects open the depth camera (type 0, resolution 1: 320x240, each
// pixel the distance in mm shifted up 3 bits with the player in the low 3; a race opens it as
// it loads) and the colour camera (type 1, resolution 2: 640x480), then every few frames ask for
// the newest picture, copy it out of the frame's texture and release it. The depth picture feeds
// the game's depth view (the silhouettes, and the left / right pixel counts its lean is made
// from). Here it is the host's picture drawn from the posed skeletons (RaHost.motion_depth). The
// stream's frame (NUI_IMAGE_FRAME: +0 time stamp, +8 frame number, +12 type, +16 resolution,
// +20 texture; +32 the locked rectangle: pitch, bits) and its texture come from the game's own
// allocator and texture maker, as the object makes its own.
// RECOMP_FR_DEPTH=0: no depth camera (its open fails, as a missing sensor's would).
//
// Only the depth camera is answered. The colour camera stays the library's own: its open fails
// without a sensor and the game does without it (nothing a pad player sees needs it). The
// game's texture calls (make, LockRect, UnlockRect) can write the graphics command buffer, so
// they are made only where the game makes its own: when the stream opens, on the thread that
// opens it. The picture is then written straight into the locked memory each time (the game
// reads it back the same way, LockRect for reading, on its depth worker). (The library's own
// depth open crashes without its sensor, so with RECOMP_FR_DEPTH=0 it is answered with a
// failure instead of run.)
namespace {
constexpr u32 kStreamHandle = 0x52414900u;   // our depth stream's handle
constexpr u32 kDepthFormat = 0x28280044u;
struct Stream {
  u32 resolution = 0, width = 0, height = 0;
  u32 frame = 0, texture = 0, number = 0;
  u32 bits = 0, pitch = 0;   // the texture's memory, as LockRect gave it at the open
};
Stream g_depthStream;
std::vector<uint16_t> g_depth;

bool DepthWanted() {
  static const bool on = !EnvOff("RECOMP_FR_DEPTH");
  return Emulating() && on;
}

Stream* StreamOf(u32 handle) {
  return handle == kStreamHandle && g_depthStream.texture ? &g_depthStream : nullptr;
}
}  // namespace

REX_EXTERN(__imp__sub_82768C40);
REX_EXTERN(__imp__sub_82767148);
REX_EXTERN(__imp__sub_82767458);

// NuiImageStreamOpen(type, resolution, frame flags, frame limit, next frame event, handle out)
REX_HOOK_RAW(sub_82768C40) {
  const u32 type = ctx.r3.u32, resolution = ctx.r4.u32, handleOut = ctx.r8.u32;
  if (!Emulating() || type != 0) return __imp__sub_82768C40(ctx, base);
  // (resolutions as the stream object reads them: 0 80x60, 1 320x240, 2 640x480)
  const bool ours = DepthWanted() && handleOut && resolution <= 2;
  Logf(RA_LOG_INFO, "Free Riders: depth camera asked for (resolution %u)%s", resolution, ours ? "" : ": none (RECOMP_FR_DEPTH=0)");
  if (!ours) {
    // (the library's own open can't run without its sensor: it fails here as it would)
    ctx.r3.u64 = 0x8007000Eu;
    return;
  }
  Stream& s = g_depthStream;
  if (!s.texture || s.resolution != resolution) {
    s = Stream{};
    s.resolution = resolution;
    s.width = resolution == 0 ? 80 : resolution == 1 ? 320 : 640;
    s.height = resolution == 0 ? 60 : resolution == 1 ? 240 : 480;
    // 64 bytes from the game's allocator (vtable +16: allocate(heap, size, alignment))
    const u32 heap = Load32(base, kTitleHeap);
    const u32 allocate = heap ? Load32(base, Load32(base, heap) + 16) : 0;
    s.frame = allocate ? CallGuest(ctx, base, allocate, heap, 64, 16) : 0;
    if (s.frame == 0xFFFFFFFFu) s.frame = 0;
    if (s.frame) {
      for (u32 i = 0; i < 64; i += 4) Store32(base, s.frame + i, 0);
      // the game's texture maker (width, height, levels, usage, 0, format, pool, flags)
      s.texture = CallGuest(ctx, base, 0x824F3EA0u, s.width, s.height, 1, 1, 0, kDepthFormat, 1, 3);
      if (s.texture == 0xFFFFFFFFu) s.texture = 0;
    }
    if (s.texture) {
      // where the picture goes: LockRect (texture, level, rect out (+32: pitch, bits), rect,
      // flags), then UnlockRect, once
      const u32 rect = s.frame + 32;
      CallGuest(ctx, base, 0x824F3CF0u, s.texture, 0, rect, 0, 0);
      s.pitch = Load32(base, rect), s.bits = Load32(base, rect + 4);
      CallGuest(ctx, base, 0x824F22A0u, s.texture, 0);
      if (!s.bits || s.pitch < s.width * 2) s.texture = 0;
    }
    Logf(RA_LOG_INFO, "Free Riders: depth camera %ux%u opened (frame 0x%08X, texture 0x%08X, memory 0x%08X, pitch %u)",
         s.width, s.height, s.frame, s.texture, s.bits, s.pitch);
  }
  if (!s.texture) {
    ctx.r3.u64 = 0x8007000Eu;   // E_OUTOFMEMORY
    return;
  }
  Store32(base, handleOut, kStreamHandle);
  ctx.r3.u64 = 0;
}

// NuiImageStreamGetNextFrame(stream, wait ms, frame out): the host's newest drawn picture
REX_HOOK_RAW(sub_82767148) {
  Stream* s = StreamOf(ctx.r3.u32);
  if (!s) return __imp__sub_82767148(ctx, base);
  const u32 out = ctx.r5.u32;
  if (!out) {
    ctx.r3.u64 = 0x80004003u;   // E_POINTER
    return;
  }
  const RaHost* h = Motion();
  g_depth.resize(size_t(s->width) * s->height);
  RaMotionDepth d{};
  d.struct_size = sizeof(d);
  d.width = s->width, d.height = s->height;
  d.pixels = g_depth.data();
  d.pitch = s->width;
  d.background_mm = 0;   // nothing behind the players: no reading, as a sensor in an open room
  if (!h || h->motion_depth(h, &d) != RA_OK) {
    ctx.r3.u64 = 0x83010001u;   // E_NUI_FRAME_NO_DATA (no skeleton frame yet)
    return;
  }
  for (u32 y = 0; y < s->height; y++) {
    const u32 row = s->bits + y * s->pitch;
    for (u32 x = 0; x < s->width; x++) Store16(base, row + x * 2, g_depth[size_t(y) * s->width + x]);
  }
  const uint64_t ms = uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now().time_since_epoch()).count());
  Store32(base, s->frame + 0, u32(ms >> 32));
  Store32(base, s->frame + 4, u32(ms));
  Store32(base, s->frame + 8, ++s->number);
  Store32(base, s->frame + 12, 0);
  Store32(base, s->frame + 16, s->resolution);
  Store32(base, s->frame + 20, s->texture);
  Store32(base, out, s->frame);
  if (s->number == 1) Logf(RA_LOG_INFO, "Free Riders: first depth picture given");
  ctx.r3.u64 = 0;
}

// NuiImageStreamReleaseFrame(stream, frame): the stream keeps its one frame
REX_HOOK_RAW(sub_82767458) {
  if (!StreamOf(ctx.r3.u32)) return __imp__sub_82767458(ctx, base);
  ctx.r3.u64 = 0;
}

// ---------------------------------------------------------------- the sensor's status and the system panels
// The game reaches these system calls through small functions of its own; those are answered
// here (the console's system panels don't exist under ReXGlue: its stubs answer nothing, and
// the game would wait for a panel forever).
REX_EXTERN(__imp__sub_824D0D70);
REX_EXTERN(__imp__sub_824D0CE8);
REX_EXTERN(__imp__sub_824D0CB0);
REX_EXTERN(__imp__sub_824D0CA8);
REX_EXTERN(__imp__sub_824D0CC0);
REX_EXTERN(__imp__sub_82764490);

// The sensor's status (XamNuiGetDeviceStatus' status word): 3, connected and working
REX_HOOK_RAW(sub_824D0D70) {
  if (!Emulating()) return __imp__sub_824D0D70(ctx, base);
  ctx.r3.u64 = 3;
}

namespace {
// The first characters of a UTF-16 (big-endian) guest string, as ASCII
std::string Narrow(u8* base, u32 at, size_t max = 64) {
  std::string s;
  for (size_t i = 0; at && i < max; i++) {
    const u16 c = Load16(base, at + u32(i * 2));
    if (!c) break;
    s += c < 128 ? char(c) : '?';
  }
  return s;
}
}  // namespace

// XamShowNuiMessageBoxUI(tracking id, user, title, text, button count, buttons, focus button,
// flags; on the stack: +84 result out, +92 XOVERLAPPED): a player confirms the focused button at
// once. With no profiles, "Sign in..." would only open an empty sign-in panel: the next button
// is chosen instead.
REX_HOOK_RAW(sub_824D0CE8) {
  if (!Emulating()) return __imp__sub_824D0CE8(ctx, base);
  const u32 count = ctx.r7.u32, buttons = ctx.r8.u32;
  u32 chosen = ctx.r9.u32 < count ? ctx.r9.u32 : 0;
  if (count > 1 && buttons && Narrow(base, Load32(base, buttons + chosen * 4)).rfind("Sign in", 0) == 0)
    chosen = (chosen + 1) % count;
  const u32 result = Load32(base, ctx.r1.u32 + 84), overlapped = Load32(base, ctx.r1.u32 + 92);
  Logf(RA_LOG_INFO, "Free Riders: message box \"%s\": button %u of %u (\"%s\") chosen", Narrow(base, ctx.r6.u32).c_str(),
       chosen, count, buttons ? Narrow(base, Load32(base, buttons + chosen * 4)).c_str() : "");
  if (result) Store32(base, result, chosen);
  if (overlapped) {
    CompleteOverlapped(base, overlapped, 0);
    ctx.r3.u64 = 997;   // ERROR_IO_PENDING: the XOVERLAPPED says it finished
  } else
    ctx.r3.u64 = 0;
}

// XamShowNuiDeviceSelectorUI(tracking id, user, content type, content flags, bytes needed, device
// id out, XOVERLAPPED): where the game keeps its save. There is one device, the hard disk (1).
REX_EXTERN(__imp__sub_824D0CE0);
REX_HOOK_RAW(sub_824D0CE0) {
  if (!Emulating()) return __imp__sub_824D0CE0(ctx, base);
  const u32 deviceOut = ctx.r8.u32, overlapped = ctx.r9.u32;
  Logf(RA_LOG_INFO, "Free Riders: storage device asked for: the hard disk");
  if (deviceOut) Store32(base, deviceOut, 1);
  if (overlapped) {
    CompleteOverlapped(base, overlapped, 0);
    ctx.r3.u64 = 997;   // ERROR_IO_PENDING
  } else
    ctx.r3.u64 = 0;
}

// XamShowNuiSigninUI(panes, flags): no profiles to sign in; the panel opens and closes
REX_HOOK_RAW(sub_824D0CB0) {
  if (!Emulating()) return __imp__sub_824D0CB0(ctx, base);
  PanelShownAndClosed();
  Logf(RA_LOG_INFO, "Free Riders: Kinect sign-in panel shown and closed (no profiles)");
  ctx.r3.u64 = 0;
}

// XamShowNuiGuideUI: the Kinect Guide opens and closes
REX_HOOK_RAW(sub_824D0CA8) {
  if (!Emulating()) return __imp__sub_824D0CA8(ctx, base);
  PanelShownAndClosed();
  ctx.r3.u64 = 0;
}

// XamShowNuiControllerRequiredUI: the controller is in hand already
REX_HOOK_RAW(sub_824D0CC0) {
  if (!Emulating()) return __imp__sub_824D0CC0(ctx, base);
  ctx.r3.u64 = 0;
}

// The Kinect troubleshooter: shown and closed
REX_HOOK_RAW(sub_82764490) {
  if (!Emulating()) return __imp__sub_82764490(ctx, base);
  ctx.r3.u64 = 0;
}

// ---------------------------------------------------------------- voice commands and menus
// The game listens for spoken words through the Kinect's microphones; the menus take a word
// where a hand would hover (the game's own vocabulary: "ok", "back", "start", "pauseopen" in a
// race, "up", "down", "next", ...). The pad buttons stand in for the words (the host's
// RaMotionOut.voice_word), written where the game's recogniser leaves the word it heard: the
// input object's +5440 (pointer to the word, UTF-16), +5444 (score, 1.0) and +5448 (confidence:
// 2, high), after the input update ran.
namespace {
u32 g_words[8] = {};   // by RaVoiceWord, in guest memory (made at the first word)
const char* const kWordText[8] = {nullptr, "ok", "back", "start", "pauseopen", "up", "down", "next"};

// The hand-only dialog (823EF348) asked lately, and its layout (+124: 4 = yes / no in slots
// 0 / 1, 3 = one button in slot 2): its words are its own while it is up
std::atomic<u32> g_dialogFrame{0}, g_dialogLayout{0};
// the words of this game frame, for the dialog to take (RaVoiceWord per player)
std::atomic<u32> g_frameWord[RA_MOTION_PLAYERS];

bool DialogUp() {
  const u32 f = g_dialogFrame.load();
  return f && GameFrame() - f <= 2;
}
bool DialogTakes(u32 word) {
  return word == RA_VOICE_OK || word == RA_VOICE_NEXT || (word == RA_VOICE_BACK && g_dialogLayout.load() == 4);
}
}  // namespace

REX_EXTERN(__imp__sub_82494658);
REX_EXTERN(__imp__sub_823EF348);
REX_EXTERN(__imp__sub_8246A6D0);
REX_EXTERN(__imp__sub_8244C7A8);
REX_EXTERN(__imp__sub_824578F0);
REX_EXTERN(__imp__sub_8244F880);

// The menu page: the menu manager's list (+80 .. +84, 8 bytes each) holds the picture's parts;
// the page itself is the (first) one of type 6 (+344). 0: none now.
u32 MenuPage(u8* base, u32 menus) {
  const u32 end = Load32(base, menus + 84);
  for (u32 at = Load32(base, menus + 80), n = 0; at && at != end && n < 64; at += 8, n++)
    if (const u32 part = Load32(base, at); part && Load32(base, part + 344) == 6) return part;
  return 0;
}

// The menus' update (the menu manager's +36) and the title's: noted, so that a story scene can be
// told from them, with the page's kind (its +336).
REX_HOOK_RAW(sub_824578F0) {
  g_menuFrame.store(GameFrame());
  if (Emulating() && ctx.r3.u32) {
    const u32 menus = ctx.r3.u32 - 36;
    const u32 page = MenuPage(base, menus);
    g_menuPage.store(page ? int(Load32(base, page + 336)) : -1);
    g_menuFlags.store(Load32(base, menus + 104));
  }
  __imp__sub_824578F0(ctx, base);
}
REX_HOOK_RAW(sub_8244F880) {
  g_menuFrame.store(GameFrame());
  __imp__sub_8244F880(ctx, base);
}

// The input update (input object), once a game frame
REX_HOOK_RAW(sub_82494658) {
  const u32 input = ctx.r3.u32;
  __imp__sub_82494658(ctx, base);
  if (!Emulating() || !input) return;
  TakeRaceFrame();
  const bool racing = Racing(base);
  u32 word[RA_MOTION_PLAYERS];
  for (u32 i = 0; i < RA_MOTION_PLAYERS; i++) {
    word[i] = g_wordPending[i].exchange(RA_VOICE_NONE);
    g_frameWord[i].store(word[i]);
  }
  // One recogniser for the room: the first player's word, else (in a race: the pause menu; in a
  // menu both players use: B) the second player's. "ok" on such a page is each player's own
  // choice (82464BD0 below), so the second player's isn't said for the whole room.
  u32 said = word[0];
  if (said == RA_VOICE_NONE && (racing || (Load8(base, kTwoPlayerMenu) && word[1] != RA_VOICE_OK))) said = word[1];
  if (said == RA_VOICE_NONE || said >= 8) return;
  if (DialogUp() && DialogTakes(said)) return;   // (the dialog's: answered by 823EF348 below)
  if (!g_words[said]) g_words[said] = GuestWideString(base, kWordText[said]);
  if (!g_words[said]) return;
  Store32(base, input + 5440, g_words[said]);
  StoreF(base, input + 5444, 1.0f);
  Store32(base, input + 5448, 2);
  Logf(RA_LOG_DEBUG, "Free Riders: said \"%s\"%s", kWordText[said], racing ? " (race)" : "");
}

// The hand-only dialog's choice (dialog, hand: nonzero while a hand cursor exists): the slot
// whose button a hand rested on long enough, or 3. Words don't reach it, so A / B (the words
// "ok" / "back") choose here: layout 4 A yes (0), B no (1); layout 3 A or X its one button (2).
// The choice plays the dialog's own confirm (16) or cancel (8) sound (8222FA18).
REX_HOOK_RAW(sub_823EF348) {
  if (!Emulating()) return __imp__sub_823EF348(ctx, base);
  const u32 dialog = ctx.r3.u32;
  const u32 layout = Load32(base, dialog + 124);
  if (ctx.r4.u32) g_dialogFrame.store(std::max(1u, GameFrame())), g_dialogLayout.store(layout);
  g_menuFrame.store(GameFrame());
  int slot = -1;
  if (ctx.r4.u32) {
    const u32 w = g_frameWord[0].load();
    if (layout == 4 && w == RA_VOICE_OK) slot = 0;
    else if (layout == 4 && w == RA_VOICE_BACK) slot = 1;
    else if (layout == 3 && (w == RA_VOICE_OK || w == RA_VOICE_NEXT)) slot = 2;
  }
  if (slot < 0) return __imp__sub_823EF348(ctx, base);
  g_frameWord[0].store(RA_VOICE_NONE);   // one choice per press
  CallGuest(ctx, base, 0x8222FA18u, Load32(base, kSoundOwner), slot == 1 ? 8 : 16, 1);
  Logf(RA_LOG_INFO, "Free Riders: dialog (layout %u) button %d chosen", layout, slot);
  ctx.r3.u64 = uint64_t(slot);
}

// A menu item's update (item: +284 its ring, whose +320 bit 4 is the player it belongs to). The
// item in front takes the word "ok". On a page both players use there is a ring for each, and
// the game doesn't listen for words there (ring +389: deaf), as one spoken "ok" would choose for
// both. With controllers it is clear whose "ok" it is: each ring hears its own player's A.
REX_EXTERN(__imp__sub_82464BD0);
REX_HOOK_RAW(sub_82464BD0) {
  const u32 item = ctx.r3.u32, input = Load32(base, kInput);
  if (!Emulating() || !item || !input || !Load8(base, kTwoPlayerMenu) || PlayersInFrame() < 2)
    return __imp__sub_82464BD0(ctx, base);
  const u32 ring = Load32(base, item + 284);
  const u32 player = ring ? (Load32(base, ring + 320) >> 4) & 1 : 0;
  const u32 heard = Load32(base, input + 5440);
  const bool ok = ring && g_frameWord[player].load() == RA_VOICE_OK;
  if (ok && !g_words[RA_VOICE_OK]) g_words[RA_VOICE_OK] = GuestWideString(base, kWordText[RA_VOICE_OK]);
  if (!ok) {
    if (heard && heard == g_words[RA_VOICE_OK]) Store32(base, input + 5440, 0);
    __imp__sub_82464BD0(ctx, base);
    Store32(base, input + 5440, heard);
    return;
  }
  const u8 deaf = Load8(base, ring + 389);
  Store32(base, input + 5440, g_words[RA_VOICE_OK]);
  Store8(base, ring + 389, 0);
  __imp__sub_82464BD0(ctx, base);
  Store8(base, ring + 389, deaf);
  Store32(base, input + 5440, heard);
}

// The menus' other words (manager): "back" among them. A page both players use is deaf to them
// too (its +389); B on either controller goes back there.
REX_EXTERN(__imp__sub_824633C0);
REX_HOOK_RAW(sub_824633C0) {
  const u32 menus = ctx.r3.u32, input = Load32(base, kInput);
  u32 page = 0;
  if (Emulating() && menus && input && Load8(base, kTwoPlayerMenu) && g_words[RA_VOICE_BACK] &&
      Load32(base, input + 5440) == g_words[RA_VOICE_BACK])
    page = MenuPage(base, menus);
  const u8 deaf = page ? Load8(base, page + 389) : 0;
  if (page) Store8(base, page + 389, 0);
  __imp__sub_824633C0(ctx, base);
  if (page && MenuPage(base, menus) == page) Store8(base, page + 389, deaf);
}

// A ring menu's step for one player (the ring's first word: the player, 0 or 1 for the first,
// 2 for the second): the hand's swipe as a number of items. D-pad left / right (the host's
// ring_step) turn it one item when the hand didn't. In a race (the pause menu's ring) either
// pad turns the first player's.
REX_HOOK_RAW(sub_8246A6D0) {
  const u32 ring = ctx.r3.u32;
  __imp__sub_8246A6D0(ctx, base);
  if (!Emulating() || ctx.r3.u32) return;
  const u32 player = Load32(base, ring);
  if (player > 2) return;
  int step = g_ringPending[player == 2 ? 1 : 0].exchange(0);
  if (!step && player < 2 && Racing(base)) step = g_ringPending[1].exchange(0);
  if (step) ctx.r3.s64 = step;
}

// The start-up logos (ESRB, SEGA, Sonic Team; the object's +20: 2..5 while one shows): A, B,
// START or BACK on the first controller skips them
REX_HOOK_RAW(sub_8244C7A8) {
  const RaHost* h = Motion();
  const u32 logos = ctx.r3.u32;
  if (h && logos) {
    const u32 step = Load32(base, logos + 20);
    RaPad p{};
    p.struct_size = sizeof(p);
    if (step >= 2 && step <= 5 && h->pad(h, 0, &p) == RA_OK && p.connected && (p.buttons & 0x3030))
      Store32(base, logos + 20, 0);   // (0x1000 A, 0x2000 B, 0x0010 START, 0x0020 BACK)
  }
  __imp__sub_8244C7A8(ctx, base);
}
