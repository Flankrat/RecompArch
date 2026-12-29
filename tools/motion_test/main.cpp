// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_motion_test: checks runtime/motion (Kinect input made from the controls, batch 9
// prep) without a game or a window: the skeleton frame's layout against the Kinect for Xbox 360
// library's NUI_SKELETON_FRAME (2736 bytes, 448 per skeleton), the race actions of every button
// of the pad table, a pose for each action, the two-skeleton cap on every path, the menu hand
// cursor (stick, mouse, touch, page changes), the voice-command buttons, smoothing and the
// depth picture. Also Free Riders' menu rules (menu_rules.h). Exit code 0: every check passed.
#include "family/family.h"
#include "motion/motion_body.h"
#include "motion/motion_depth.h"
#include "motion/motion_race.h"
#include "motion/motion_service.h"
#include "motion/motion_slots.h"
#include "motion/motion_smooth.h"
#include "motion/motion_voice.h"
#include "../../cores/x360/host/pad_players.h"
#include "../../recipes/x360/freeriders/hooks/menu_rules.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

using namespace motion;

// sensor_test.cpp: the real-Kinect half (batch 13), with this file's Check
void TestSensors(void (*check)(bool, const std::string&), const char* argv0);

namespace
{
int s_failures = 0, s_checks = 0;
void Check(bool ok, const std::string& what)
{
    s_checks++;
    if (!ok)
    {
        std::printf("FAIL: %s\n", what.c_str());
        s_failures++;
    }
}
bool Near(float a, float b, float tol) { return std::fabs(a - b) <= tol; }
std::string F(float v) { return std::to_string(v); }

// ---- a fake pad per port, and a service around it
Pad s_pads[4];
MotionService MakeService()
{
    return MotionService([](uint32_t port, Pad& out) {
        if (port >= 4 || !s_pads[port].connected) return false;
        out = s_pads[port];
        return true;
    });
}
RaMotionTick Tick(RaMotionScene scene, uint32_t players = 1, uint32_t ev0 = 0, uint32_t ev1 = 0)
{
    RaMotionTick t{};
    t.struct_size = sizeof(t);
    t.scene = scene;
    t.players = players;
    t.events[0] = ev0, t.events[1] = ev1;
    t.seconds = 1.0f / 30.0f;
    return t;
}
RaMotionOut NewOut()
{
    RaMotionOut o{};
    o.struct_size = sizeof(o);
    return o;
}
// n ticks of one scene with the pads as they are; returns the last output
RaMotionOut Run(MotionService& s, RaMotionScene scene, int n, uint32_t players = 1)
{
    RaMotionOut o = NewOut();
    for (int i = 0; i < n; i++)
    {
        const RaMotionTick t = Tick(scene, players);
        Check(s.Tick(t, o) == RA_OK, "tick ok");
    }
    return o;
}
Vec3 J(const RaMotionOut& o, uint32_t slot, uint32_t j)
{
    const RaNuiVector4& v = o.frame.skeleton[slot].joint[j];
    return {v.x, v.y, v.z};
}
void ResetPads()
{
    for (Pad& p : s_pads)
    {
        p = Pad{};
        p.connected = true;
    }
}

uint32_t Swap32(uint32_t v) { return (v >> 24) | ((v >> 8) & 0xFF00) | ((v << 8) & 0xFF0000) | (v << 24); }
uint32_t BigEndianWord(const std::vector<uint8_t>& be, size_t at)
{
    return (uint32_t(be[at]) << 24) | (uint32_t(be[at + 1]) << 16) | (uint32_t(be[at + 2]) << 8) | be[at + 3];
}
float BigEndianFloat(const std::vector<uint8_t>& be, size_t at)
{
    const uint32_t w = BigEndianWord(be, at);
    float f;
    std::memcpy(&f, &w, 4);
    return f;
}
// a stick at `degrees` (0 = right, 90 = up), nearly full
void StickAt(Pad& p, float degrees)
{
    const float a = degrees * 3.14159265f / 180.0f;
    p.lx = int16_t(32000 * std::cos(a)), p.ly = int16_t(32000 * std::sin(a));
}

// ------------------------------------------------------------------------------------------
void TestLayout()
{
    // NUI_SKELETON_FRAME as the Xbox 360 library copies it (2736 bytes; the getter copies exactly
    // that many: our Free Riders build at 827707B0 loads 2736 into r5 before its memcpy)
    Check(sizeof(RaNuiVector4) == 16, "vector4 is 16 bytes");
    Check(sizeof(RaNuiSkeletonData) == 448, "NUI_SKELETON_DATA is 448 bytes");
    Check(sizeof(RaNuiSkeletonFrame) == 2736, "NUI_SKELETON_FRAME is 2736 bytes");
    Check(offsetof(RaNuiSkeletonFrame, timestamp_ms) == 0, "frame +0 time stamp");
    Check(offsetof(RaNuiSkeletonFrame, frame_number) == 8, "frame +8 frame number");
    Check(offsetof(RaNuiSkeletonFrame, flags) == 12, "frame +12 flags");
    Check(offsetof(RaNuiSkeletonFrame, floor_clip_plane) == 16, "frame +16 floor plane");
    Check(offsetof(RaNuiSkeletonFrame, normal_to_gravity) == 32, "frame +32 gravity");
    Check(offsetof(RaNuiSkeletonFrame, skeleton) == 48, "frame +48 skeletons");
    Check(offsetof(RaNuiSkeletonData, tracking_state) == 0, "skeleton +0 state");
    Check(offsetof(RaNuiSkeletonData, tracking_id) == 4, "skeleton +4 tracking id");
    Check(offsetof(RaNuiSkeletonData, enrollment_index) == 8, "skeleton +8 enrollment");
    Check(offsetof(RaNuiSkeletonData, user_index) == 12, "skeleton +12 user index");
    Check(offsetof(RaNuiSkeletonData, position) == 16, "skeleton +16 position");
    Check(offsetof(RaNuiSkeletonData, joint) == 32, "skeleton +32 joints");
    Check(offsetof(RaNuiSkeletonData, joint_state) == 352, "skeleton +352 joint states");
    Check(offsetof(RaNuiSkeletonData, quality_flags) == 432, "skeleton +432 quality");
    Check(RA_JOINT_HAND_RIGHT == joint::hand_right && RA_JOINT_FOOT_RIGHT == joint::foot_right, "joint numbers agree");

    // A built frame, byte-swapped word by word the way a family copies it to the console: the
    // big-endian bytes land where the game reads them.
    Body b;
    b.tracking_id = 1;
    b.joints = StandingPose({-0.25f, -0.15f, 2.45f}, {0.25f, -0.15f, 2.45f});
    b.states.fill(RA_NUI_TRACKED);
    b.position = b.joints[joint::hip_center];
    b.enrollment = RA_NUI_GUEST;
    const Body* list[] = {&b};
    RaNuiSkeletonFrame f;
    Check(BuildSkeletonFrame(f, 77, 123456789012ull, list, 1) == 1, "one body tracked");
    std::vector<uint8_t> be(sizeof(f));
    std::vector<uint32_t> words(sizeof(f) / 4);
    std::memcpy(words.data(), &f, sizeof(f));
    const uint64_t ts = f.timestamp_ms;   // the 8-byte time stamp as one 8-byte swap
    for (int i = 0; i < 8; i++) be[i] = uint8_t(ts >> (56 - 8 * i));
    for (size_t w = 2; w < words.size(); w++)
    {
        const uint32_t s = Swap32(words[w]);
        std::memcpy(&be[w * 4], &s, 4);
    }
    Check(be[7] == uint8_t(123456789012ull & 0xFF) && be[3] == uint8_t(123456789012ull >> 32), "time stamp big-endian at +0");
    Check(BigEndianWord(be, 8) == 77, "frame number at +8");
    Check(BigEndianFloat(be, 20) == 1.0f && BigEndianFloat(be, 28) == 1.0f, "floor plane (0, 1, 0, 1) at +16");
    Check(BigEndianFloat(be, 36) == 1.0f, "gravity's y at +36");
    Check(BigEndianWord(be, 48) == RA_NUI_TRACKED, "slot 0 tracked at +48");
    Check(BigEndianWord(be, 52) == 1, "tracking id at +52");
    Check(BigEndianWord(be, 56) == RA_NUI_GUEST, "enrollment at +56");
    Check(BigEndianWord(be, 60) == 0, "user index 0 at +60");
    Check(Near(BigEndianFloat(be, 48 + 16 + 4), -0.05f, 1e-6f), "position = hip centre at +64");
    Check(Near(BigEndianFloat(be, 48 + 32 + 16 * joint::head + 4), 0.62f, 1e-6f), "head's y at +32 + 16 x 3 + 4");
    Check(BigEndianFloat(be, 48 + 32 + 16 * joint::head + 12) == 1.0f, "joint w = 1");
    Check(BigEndianWord(be, 48 + 352) == RA_NUI_TRACKED && BigEndianWord(be, 48 + 352 + 4 * 19) == RA_NUI_TRACKED, "joint states at +352");
    Check(BigEndianWord(be, 48 + 448) == RA_NUI_NOT_TRACKED, "slot 1 empty at +496");
}

// ------------------------------------------------------------------------------------------
void TestRaceTable()
{
    RaceInput r;
    Pad p;
    p.connected = true;
    auto step = [&](float seconds = 1.0f / 30.0f) { r.Update(p, seconds, false); return r.Actions(); };

    RaMotionRace a = step();
    Check(a.lean == 0 && !std::signbit(a.lean), "centred stick: lean +0 (a -0 reads as a lean in the game)");
    Check(a.steer_direct == 1, "pad lean skips the game's smoothing");
    // A: hold crouch + fly, release jump
    p.buttons = button::a;
    a = step();
    Check(a.crouch && a.fly && !a.jump, "A held: crouch and fly");
    Check(a.hands_tracked, "crouching shows both hands");
    p.buttons = 0;
    a = step();
    Check(!a.crouch && a.jump, "A released: jump");
    a = step();
    Check(!a.jump, "jump lasts one frame");
    // X: kick start / release, paddle every half second (0.03 s steps keep clear of the edge)
    p.buttons = button::x;
    a = step(0.03f);
    Check(a.kick_start && !a.kick_release, "X pressed: kick starts");
    int paddles = 0;
    for (int i = 0; i < 34; i++) paddles += step(0.03f).paddle;
    Check(paddles == 2, "X held about a second: two paddle strokes (got " + std::to_string(paddles) + ")");
    Check(r.Actions().kick_held_seconds > 0.9f, "kick held time counts");
    p.buttons = 0;
    a = step();
    Check(a.kick_release && !a.kick_start, "X released: kick dash");
    // B, Y, LB, RB
    p.buttons = button::b;
    a = step();
    Check(a.brake_grab && a.hands_tracked, "B held: brake and grab");
    p.buttons = button::y;
    a = step();
    Check(a.stance_switch && !a.brake_grab, "Y: stance switch");
    a = step();
    Check(!a.stance_switch, "stance switch is a press");
    p.buttons = button::lb;
    a = step();
    Check(a.power_left && !a.power_right, "LB: power skill left");
    p.buttons = button::rb;
    a = step();
    Check(a.power_right && !a.power_left, "RB: power skill right");
    p.buttons = 0;
    // RT: item, a shake every third of a second, wipe with the right stick
    p.rt = 255;
    p.rx = 32767, p.ry = -32767;
    int shakes = 0;
    for (int i = 0; i < 36; i++) shakes += step(0.03f).shake;
    a = r.Actions();
    Check(a.item, "RT: item");
    Check(shakes == 3, "RT held about a second: three shakes (got " + std::to_string(shakes) + ")");
    Check(a.wipe_x == 1.0f && a.wipe_y == -1.0f, "RT + right stick: wipe");
    p.rt = 0;
    a = step();
    Check(!a.item && a.wipe_x == 0, "RT let go: no item, no wipe");
    // right stick: reach at any time (also while crouching and braking), raise hands
    p.buttons = button::a | button::b;
    p.rx = -20000, p.ry = 0;
    a = step();
    Check(a.reach == -1, "right stick left: reach left, even while crouching and braking");
    p.rx = 20000;
    a = step();
    Check(a.reach == 1, "right stick right: reach right");
    p.rx = 5000;
    a = step();
    Check(a.reach == 0, "right stick in the dead zone: no reach");
    p.buttons = 0, p.rx = 0, p.ry = 30000;
    a = step();
    Check(a.raise_hands, "right stick up: raise hands");
    p.ry = 0;
    // LT: hold hands
    p.lt = 200;
    a = step();
    Check(a.hold_hands, "LT: hold hands");
    p.lt = 0;
    // left stick: lean (no smoothing: full on the first frame), lean forward
    p.lx = 32767;
    a = step();
    Check(a.lean == 1.0f, "left stick right: full lean at once");
    p.lx = -32767;
    a = step();
    Check(a.lean == -1.0f, "left stick left: full lean left at once");
    p.lx = 0, p.ly = 32767;
    a = step();
    Check(a.lean_forward == 1.0f, "left stick up: lean forward");
    p.ly = -32767;
    a = step();
    Check(a.hands_tracked && a.lean_forward == 0, "left stick pulled down: hands shown");
    // a pad that goes away: everything let go
    p.connected = false;
    a = step();
    Check(!a.crouch && a.lean == 0 && !a.item, "no pad: nothing held");
}

void TestSpinAndAirTricks()
{
    RaceInput r;
    Pad p;
    p.connected = true;
    const float first = r.Actions().trick_turn_degrees;
    for (int i = 0; i <= 12; i++)   // the stick round once, 30 degrees a frame
    {
        StickAt(p, i * 30.0f);
        r.Update(p, 1.0f / 30.0f, false);
    }
    Check(r.Actions().spinning == 1, "stick round 360 degrees: spinning");
    Check(Near(r.Actions().trick_turn_degrees - first, 360.0f, 1.0f), "trick turn adds up the turn");
    for (int i = 0; i < 8; i++) r.Update(p, 1.0f / 30.0f, false);
    Check(r.Actions().spinning == 0, "stick still a fifth of a second: the spin ends");

    // The air-trick window: a quarter second after take-off; the turn of the quarter second
    // before it counts (pre-roll).
    RaceInput t;
    p = Pad{};
    p.connected = true;
    for (int i = 0; i < 6; i++)   // 0.2 s before take-off, 20 degrees a frame
    {
        StickAt(p, i * 20.0f);
        t.Update(p, 1.0f / 30.0f, false);
    }
    Check(t.Actions().air_trick_window == 0, "no window before take-off");
    t.Update(p, 1.0f / 30.0f, true);   // take-off, stick held where it is
    Check(t.Actions().air_trick_window == 1, "take-off opens the window");
    // (0 to 100 degrees on the stick reads as 0 to 90: each axis has its own dead zone, so at 100
    // degrees the small x is inside it and the stick reads straight up)
    Check(Near(t.Actions().turn_since_takeoff_degrees, 90.0f, 0.5f),
          "the turn just before take-off counts (got " + F(t.Actions().turn_since_takeoff_degrees) + ")");
    Check(t.Actions().bike_trick_hand == 1, "a turn past +50 degrees: bike trick hand 1");
    for (int i = 0; i < 8; i++) t.Update(p, 1.0f / 30.0f, false);
    Check(t.Actions().air_trick_window == 0, "the window closes after a quarter second");
    Check(BikeTrickHand(-60) == 2 && BikeTrickHand(30) == 0, "bike trick hand: 2 past -50, none under 50");
    // a jump (A let go) opens the window when the game doesn't say
    RaceInput j;
    p = Pad{};
    p.connected = true;
    p.buttons = button::a;
    j.Update(p, 1.0f / 30.0f, false);
    p.buttons = 0;
    j.Update(p, 1.0f / 30.0f, false);
    Check(j.Actions().air_trick_window == 1, "a jump opens the window too");
    Check(RaceReach(-0.31f) == -1 && RaceReach(0.31f) == 1 && RaceReach(0.29f) == 0, "reach threshold 0.3");
}

// ------------------------------------------------------------------------------------------
void TestPoses()
{
    // Each race action poses the body (through the service: posing + easing; 20 frames lets the
    // easing settle)
    MotionService s = MakeService();
    ResetPads();
    const RaMotionOut stand = Run(s, RA_MOTION_RACE, 20);
    const Vec3 head0 = J(stand, 0, joint::head), hip0 = J(stand, 0, joint::hip_center);
    const Vec3 lhand0 = J(stand, 0, joint::hand_left), rhand0 = J(stand, 0, joint::hand_right);
    Check(stand.players == 1 && stand.frame.skeleton[0].tracking_state == RA_NUI_TRACKED, "a race body is tracked");
    Check(Near(head0.x, 0, 0.01f) && Near(head0.y, 0.62f, 0.01f) && Near(head0.z, 2.5f, 0.01f), "standing: head at (0, 0.62, 2.5)");

    auto pose = [&](auto set, int frames) {
        ResetPads();
        set(s_pads[0]);
        RaMotionOut o = Run(s, RA_MOTION_RACE, frames);
        ResetPads();
        Run(s, RA_MOTION_RACE, 25);   // back to standing (and any timers over)
        return o;
    };
    RaMotionOut o;
    o = pose([](Pad& p) { p.lx = 32767; }, 20);
    Check(J(o, 0, joint::head).x > head0.x + 0.15f, "lean right: head to the right");
    o = pose([](Pad& p) { p.lx = -32767; }, 20);
    Check(J(o, 0, joint::head).x < head0.x - 0.15f, "lean left: head to the left");
    o = pose([](Pad& p) { p.ly = 32767; }, 20);
    Check(J(o, 0, joint::head).z < head0.z - 0.2f, "lean forward: head towards the sensor");
    o = pose([](Pad& p) { p.buttons = button::a; }, 20);
    Check(J(o, 0, joint::head).y < head0.y - 0.25f && J(o, 0, joint::knee_left).z < 2.4f, "crouch: body down, knees forward");
    {   // jump: crouch, let go, the hips rise and come back down
        ResetPads();
        s_pads[0].buttons = button::a;
        Run(s, RA_MOTION_RACE, 20);
        s_pads[0].buttons = 0;
        float top = -10;
        for (int i = 0; i < 25; i++) top = std::max(top, J(Run(s, RA_MOTION_RACE, 1), 0, joint::hip_center).y);
        Check(top > hip0.y + 0.1f, "jump: the hips go up (top " + F(top) + ")");
        Check(Near(J(Run(s, RA_MOTION_RACE, 20), 0, joint::hip_center).y, hip0.y, 0.01f), "jump: and land again");
    }
    o = pose([](Pad& p) { p.buttons = button::x; }, 10);
    Check(J(o, 0, joint::foot_right).y > J(stand, 0, joint::foot_right).y + 0.1f, "kick held: the kicking (back) foot comes up");
    {
        ResetPads();
        s_pads[0].buttons = button::x;
        Run(s, RA_MOTION_RACE, 10);
        s_pads[0].buttons = 0;
        o = Run(s, RA_MOTION_RACE, 4);
        Check(J(o, 0, joint::foot_right).z > J(stand, 0, joint::foot_right).z + 0.2f, "kick released: the foot pushes back");
        Run(s, RA_MOTION_RACE, 25);
    }
    o = pose([](Pad& p) { p.buttons = button::b; }, 20);
    Check(J(o, 0, joint::hand_left).z < 2.25f && J(o, 0, joint::hand_right).z < 2.25f, "brake / grab: both hands forward");
    o = pose([](Pad& p) { p.rt = 255; }, 20);
    Check(J(o, 0, joint::hand_right).z < 2.2f && J(o, 0, joint::hand_right).y > 0.1f, "item: the right hand forward and up");
    o = pose([](Pad& p) { p.rx = 32767; }, 20);
    Check(J(o, 0, joint::hand_right).x > 0.6f, "reach right: the right arm out");
    o = pose([](Pad& p) { p.rx = -32767; }, 20);
    Check(J(o, 0, joint::hand_left).x < -0.6f, "reach left: the left arm out");
    o = pose([](Pad& p) { p.ry = 32767; }, 20);
    Check(J(o, 0, joint::hand_left).y > 0.7f && J(o, 0, joint::hand_right).y > 0.7f, "raise hands: both up");
    o = pose([](Pad& p) { p.buttons = button::lb; }, 3);
    Check(J(o, 0, joint::hand_left).x < lhand0.x - 0.2f, "power skill left: left arm out");
    o = pose([](Pad& p) { p.buttons = button::rb; }, 3);
    Check(J(o, 0, joint::hand_right).x > rhand0.x + 0.2f, "power skill right: right arm out");
    o = pose([](Pad& p) { p.lt = 255; }, 20);
    Check(J(o, 0, joint::hand_right).x > 0.45f, "hold hands (player 1): right hand out towards the partner");
    {   // stance: Y flips the front foot
        const float before = J(stand, 0, joint::foot_left).z;
        ResetPads();
        s_pads[0].buttons = button::y;
        Run(s, RA_MOTION_RACE, 1);
        s_pads[0].buttons = 0;
        o = Run(s, RA_MOTION_RACE, 20);
        Check(J(o, 0, joint::foot_left).z > before + 0.1f, "stance switch: the other foot in front");
        s_pads[0].buttons = button::y;   // and back
        Run(s, RA_MOTION_RACE, 1);
        s_pads[0].buttons = 0;
        Run(s, RA_MOTION_RACE, 20);
    }
    {   // a spin turns the body round with the stick
        ResetPads();
        for (int i = 0; i <= 12; i++)
        {
            StickAt(s_pads[0], i * 30.0f);
            Run(s, RA_MOTION_RACE, 1);
        }
        StickAt(s_pads[0], -90.0f);   // stick down: facing away from the sensor
        o = Run(s, RA_MOTION_RACE, 3);
        const Vec3 l = J(o, 0, joint::shoulder_left), r = J(o, 0, joint::shoulder_right);
        Check(o.race[0].spinning && l.x > r.x, "spin: the body turned round (left shoulder now on the right)");
        ResetPads();
        Run(s, RA_MOTION_RACE, 30);
    }
    {   // bike trick hand: a hand goes up in the air-trick window
        ResetPads();
        for (int i = 0; i < 6; i++)
        {
            StickAt(s_pads[0], i * 20.0f);
            Run(s, RA_MOTION_RACE, 1);
        }
        RaMotionOut t = NewOut();
        s.Tick(Tick(RA_MOTION_RACE, 1, RA_MOTION_EVENT_TAKEOFF), t);
        Check(t.race[0].air_trick_window == 1 && t.race[0].bike_trick_hand == 1, "take-off event: window open, bike hand 1");
        o = Run(s, RA_MOTION_RACE, 3);
        // (hand 1 is the right one: Free Riders' own arms-up detector reads the right arm as 1)
        Check(J(o, 0, joint::hand_right).y > J(o, 0, joint::hand_left).y + 0.3f, "bike trick hand 1: the right hand rises in the window");
        ResetPads();
        Run(s, RA_MOTION_RACE, 30);
    }
    // the race actions reach the family unsmoothed while the picture eases
    ResetPads();
    s_pads[0].lx = 32767;
    o = Run(s, RA_MOTION_RACE, 1);
    Check(o.race[0].lean == 1.0f, "race lean is not smoothed");
    Check(J(o, 0, joint::head).x < 0.2f, "the posed picture eases into the lean");
    // a menu: standing, hands at rest, no easing
    ResetPads();
    o = Run(s, RA_MOTION_MENU, 1);
    Check(Near(J(o, 0, joint::head).x, 0, 1e-6f) && Near(J(o, 0, joint::hand_right).y, -0.15f, 1e-6f), "menu: standing, hands at rest");
}

// ------------------------------------------------------------------------------------------
void TestTwoSkeletonCap()
{
    // the frame writer: four bodies in, two tracked out, the rest empty
    std::vector<Body> bodies(4);
    for (uint32_t i = 0; i < 4; i++)
    {
        bodies[i].tracking_id = i + 1;
        bodies[i].states.fill(RA_NUI_TRACKED);
    }
    const Body* list[] = {&bodies[0], &bodies[1], &bodies[2], &bodies[3]};
    RaNuiSkeletonFrame f;
    Check(BuildSkeletonFrame(f, 1, 0, list, 4) == 2, "frame writer: 4 bodies -> 2 tracked");
    Check(CountTracked(f) == 2, "frame: exactly 2 tracked slots");
    for (int sl = 2; sl < RA_NUI_SKELETONS; sl++)
        Check(f.skeleton[sl].tracking_state == RA_NUI_NOT_TRACKED && f.skeleton[sl].tracking_id == 0, "slot " + std::to_string(sl) + " empty");
    RaBodyFrame bf{};
    bf.struct_size = sizeof(bf);
    Check(BuildBodyFrame(bf, 0, list, 4) == 2 && bf.count == 2 && !bf.body[2].tracked, "body frame: 4 bodies -> 2");
    // the slots: a body keeps its slot; extras and a repeated id are dropped
    PlayerSlots slots;
    std::vector<Body> v = bodies;
    v.push_back(bodies[0]);   // a repeated id (a source shortening its ids)
    const size_t dropped = slots.Retain(v);
    Check(v.size() == 2 && dropped == 3, "slots keep two of five (one a repeat)");
    std::vector<Body> w = {bodies[1], bodies[3]};   // player 1 (id 1) left; id 2 stays in slot 1
    const auto chosen = slots.Assign(w);
    Check(chosen[1] && chosen[1]->tracking_id == 2, "a body keeps its slot");
    Check(chosen[0] && chosen[0]->tracking_id == 4, "a new body takes the free slot");
    // expiry after half a second
    std::vector<Body> e = {bodies[0]};
    Check(!ExpireBodies(e, 1000000, 1400000) && e.size() == 1, "bodies kept within half a second");
    Check(ExpireBodies(e, 1000000, 1600000) && e.empty(), "bodies gone after half a second");
    // the service: whatever the family says, never more than two
    MotionService s = MakeService();
    ResetPads();
    RaMotionOut o = NewOut();
    for (const uint32_t players : {1u, 2u, 3u, 4u, 6u, 100u})
    {
        const RaMotionTick t = Tick(RA_MOTION_RACE, players);
        s.Tick(t, o);
        Check(o.players == std::min(players, 2u) && CountTracked(o.frame) == std::min(players, 2u),
              "service with " + std::to_string(players) + " players: " + std::to_string(o.players) + " tracked");
    }
    RaBodyFrame body{};
    body.struct_size = sizeof(body);
    Check(s.BodyFrame(body) == RA_OK && body.count == 2 && body.source == RA_BODY_POSED, "body(): two posed bodies");
    Check(o.frame.skeleton[0].tracking_id == 1 && o.frame.skeleton[1].tracking_id == 2, "players' tracking ids 1 and 2");
    Check(J(o, 0, joint::hip_center).x < -0.3f && J(o, 1, joint::hip_center).x > 0.3f, "two racers stand apart, player 1 on the -x side");
    o = Run(s, RA_MOTION_TWO_PLAYER_MENU, 2, 4);
    Check(o.players == 2 && CountTracked(o.frame) == 2, "two-player menu: two tracked");
    Check(J(o, 0, joint::hip_center).x < -0.3f && J(o, 1, joint::hip_center).x > 0.3f, "two-player menu: the same sides");
}

// ------------------------------------------------------------------------------------------
void TestCursor()
{
    // the measured law, both ways
    for (float x = 100; x <= 1180; x += 120)
        for (float y = 40; y <= 680; y += 80)
        {
            const auto h = MenuHand::HandForCursor(x, y);
            const auto c = MenuHand::CursorForHand(h[0], h[1]);
            Check(Near(c[0], x, 1.0f) && Near(c[1], y, 1.0f), "cursor law round trip at " + F(x) + "," + F(y));
        }

    MotionService s = MakeService();
    ResetPads();
    RaMotionOut o = Run(s, RA_MOTION_MENU, 5);
    Check(!o.menu[0].hand_raised, "menu: the hand rests until used");
    Check(o.frame.skeleton[0].enrollment_index == RA_NUI_UNIDENTIFIED, "not identified before the game's check");
    // the stick's first push raises the hand (a second), then the cursor is at the centre
    s_pads[0].rx = 20000;
    Run(s, RA_MOTION_MENU, 1);
    s_pads[0].rx = 0;
    o = Run(s, RA_MOTION_MENU, 15);
    Check(!o.menu[0].hand_raised && J(o, 0, joint::hand_right).y > 0.4f, "raising: the hand up above the shoulder first");
    o = Run(s, RA_MOTION_MENU, 20);
    Check(o.menu[0].hand_raised && Near(o.menu[0].cursor_x, 640, 20) && Near(o.menu[0].cursor_y, 416, 10),
          "raised: cursor at the centre (" + F(o.menu[0].cursor_x) + "," + F(o.menu[0].cursor_y) + ")");
    // the stick moves it
    s_pads[0].rx = 32767;
    o = Run(s, RA_MOTION_MENU, 5);
    Check(o.menu[0].cursor_x > 700, "right stick moves the cursor right");
    s_pads[0].rx = 0;
    o = Run(s, RA_MOTION_MENU, 10);
    Check(o.menu[0].still_seconds > 0.25f, "a resting cursor counts its still time (select by hovering)");
    // BACK lowers the hand
    s_pads[0].buttons = button::back;
    o = Run(s, RA_MOTION_MENU, 1);
    s_pads[0].buttons = 0;
    Check(!o.menu[0].hand_raised && J(o, 0, joint::hand_right).y < 0, "BACK lowers the hand");

    // a mouse: resting moves nothing; moving points the hand there (raised first)
    Pointer m;
    m.valid = true, m.x = 300, m.y = 200;
    s.SetPointer(0, m);
    o = Run(s, RA_MOTION_MENU, 3);
    Check(!o.menu[0].hand_raised, "a mouse resting over the picture moves nothing");
    m.x = 302;
    s.SetPointer(0, m);
    o = Run(s, RA_MOTION_MENU, 35);
    Check(o.menu[0].hand_raised && o.menu[0].pointed && Near(o.menu[0].cursor_x, 302, 3) && Near(o.menu[0].cursor_y, 200, 3),
          "mouse: cursor where it points (" + F(o.menu[0].cursor_x) + "," + F(o.menu[0].cursor_y) + ")");
    // a few pixels of wobble stay put (menu steadying); a real move is followed
    m.x = 305;
    s.SetPointer(0, m);
    o = Run(s, RA_MOTION_MENU, 2);
    Check(Near(o.menu[0].cursor_x, 302, 3), "a few pixels of wobble don't move the cursor (" + F(o.menu[0].cursor_x) + ")");
    m.x = 900, m.y = 500;
    s.SetPointer(0, m);
    o = Run(s, RA_MOTION_MENU, 2);
    Check(Near(o.menu[0].cursor_x, 900, 4) && Near(o.menu[0].cursor_y, 500, 4), "a real mouse move is followed at once");
    // a page change parks a pointed cursor in the corner, clear of buttons
    RaMotionOut p = NewOut();
    s.Tick(Tick(RA_MOTION_MENU, 1, RA_MOTION_EVENT_PAGE_CHANGED), p);
    Check(p.menu[0].cursor_x < 120 && p.menu[0].cursor_y < 120, "page change: the pointed cursor parks top-left");
    // a touch tap shorter than a frame still counts
    Pointer t;
    t.valid = true, t.touch = true, t.down = true, t.x = 1000, t.y = 300;
    s.SetPointer(0, t);
    t.down = false, t.valid = false;
    s.SetPointer(0, t);
    o = Run(s, RA_MOTION_MENU, 2);
    Check(Near(o.menu[0].cursor_x, 1000, 4) && Near(o.menu[0].cursor_y, 300, 4), "a short touch tap moves the cursor");
    // identification, and a SKIP hold / release
    s.Tick(Tick(RA_MOTION_MENU, 1, RA_MOTION_EVENT_IDENTIFIED), o);
    Check(o.frame.skeleton[0].enrollment_index == RA_NUI_GUEST, "identified as a guest");
    s.Tick(Tick(RA_MOTION_MENU, 1, RA_MOTION_EVENT_SKIP_HOLD), o);
    Check(Near(o.menu[0].cursor_x, 640, 20) && Near(o.menu[0].cursor_y, 416, 10), "SKIP hold: cursor to the centre");
    s.Tick(Tick(RA_MOTION_MENU, 1, RA_MOTION_EVENT_SKIP_RELEASE), o);
    Check(Near(o.menu[0].cursor_x, 1000, 4), "SKIP release: cursor back where it was");
    s.Tick(Tick(RA_MOTION_MENU, 1, RA_MOTION_EVENT_FORGET), o);
    Check(o.frame.skeleton[0].enrollment_index == RA_NUI_UNIDENTIFIED && !o.menu[0].hand_raised, "forget: unidentified, hands down");
    // a race puts the hands down
    o = Run(s, RA_MOTION_RACE, 2);
    Check(!o.menu[0].hand_raised, "racing: no cursor");
    // identified with the hand still down: the hand rises and parks top-left (clear of buttons)
    MotionService q = MakeService();
    ResetPads();
    Run(q, RA_MOTION_MENU, 1);
    q.Tick(Tick(RA_MOTION_MENU, 1, RA_MOTION_EVENT_IDENTIFIED), o);
    o = Run(q, RA_MOTION_MENU, 32);
    Check(o.menu[0].hand_raised && o.menu[0].cursor_x < 120, "identified: the hand rises and parks top-left");
    MotionService c = MakeService();
    c.SetStartCentred(true);
    Run(c, RA_MOTION_MENU, 1);
    c.Tick(Tick(RA_MOTION_MENU, 1, RA_MOTION_EVENT_IDENTIFIED), o);
    o = Run(c, RA_MOTION_MENU, 32);
    Check(o.menu[0].hand_raised && Near(o.menu[0].cursor_x, 640, 20), "test runs: the hand rises to the centre");
}

// ------------------------------------------------------------------------------------------
void TestVoice()
{
    VoiceButtons v;
    int32_t ring = 0;
    Check(v.Update(button::start, false, ring) == RA_VOICE_START, "START: start");
    Check(v.Update(button::start, false, ring) == RA_VOICE_NONE, "held: no repeat");
    v.Update(0, false, ring);
    Check(v.Update(button::start, true, ring) == RA_VOICE_PAUSE, "START in a race: pause");
    v.Update(0, false, ring);
    Check(v.Update(button::a, false, ring) == RA_VOICE_OK, "A: ok");
    Check(v.Update(button::b, false, ring) == RA_VOICE_BACK, "B: back");
    Check(v.Update(button::x, false, ring) == RA_VOICE_NEXT, "X: next");
    Check(v.Update(button::dpad_up, false, ring) == RA_VOICE_UP, "up: up");
    Check(v.Update(button::dpad_down, false, ring) == RA_VOICE_DOWN, "down: down");
    v.Update(0, false, ring);
    Check(v.Update(button::a, true, ring) == RA_VOICE_OK, "A in a race says ok too (a menu over the race listens)");
    Check(v.Update(button::dpad_left, false, ring) == RA_VOICE_NONE && ring == -1, "left: ring step -1");
    Check(v.Update(button::dpad_right, false, ring) == RA_VOICE_NONE && ring == 1, "right: ring step +1");
    Check(std::strcmp(VoiceWordText(RA_VOICE_NEXT), "next") == 0, "word text");
    // through the service
    MotionService s = MakeService();
    ResetPads();
    Run(s, RA_MOTION_MENU, 1);
    s_pads[0].buttons = button::a;
    RaMotionOut o = Run(s, RA_MOTION_MENU, 1);
    Check(o.voice_word[0] == RA_VOICE_OK, "service: A says ok");
}

// ------------------------------------------------------------------------------------------
void TestSmoothing()
{
    Joints a{}, b{};
    for (auto& v : b) v = {1, 1, 1};
    PoseSmoother sm(0.06f);
    sm.Step(a, 1.0f / 30);
    const float one = sm.Step(b, 1.0f / 30)[0].x;
    Check(one > 0.3f && one < 0.6f, "smoothing: part of the way in one frame (" + F(one) + ")");
    for (int i = 0; i < 20; i++) sm.Step(b, 1.0f / 30);
    Check(Near(sm.Step(b, 1.0f / 30)[0].x, 1, 0.001f), "smoothing: arrives");
    PoseSmoother off(0);
    off.Step(a, 1.0f / 30);
    Check(off.Step(b, 1.0f / 30)[0].x == 1, "smoothing off: at once");

    const Joints j = StandingPose({-0.25f, 0.2f, 2.3f}, {0.2f, 0.2f, 2.3f});
    MenuHandSteadying st;
    Joints first = j;
    st.Steady(first, true);
    Joints k = j;
    k[joint::hand_right].x += 0.005f;   // 5 mm wobble
    st.Steady(k, true);
    Check(Near(k[joint::hand_right].x, j[joint::hand_right].x, 1e-5f), "steadying: 5 mm wobble stays put");
    Joints m = j;
    m[joint::hand_right].x += 0.1f;     // 10 cm move
    st.Steady(m, true);
    Check(Near(m[joint::hand_right].x, j[joint::hand_right].x + 0.1f, 1e-4f), "steadying: a real move is followed at once");
    Joints q = j;
    st.Steady(q, false);
    Check(q[joint::hand_right].x == j[joint::hand_right].x, "steadying: off in races");
}

// ------------------------------------------------------------------------------------------
void TestDepth()
{
    const Joints body = StandingPose({-0.25f, -0.15f, 2.45f}, {0.25f, -0.15f, 2.45f});
    const Joints* one[] = {&body};
    std::vector<uint16_t> px(320 * 240);
    Check(DrawDepth(px.data(), 320, 240, 0, 0, one, 1), "draws at 320x240");
    float x, y;
    ProjectToDepth(body[joint::spine], 320, 240, x, y);
    const uint16_t v = px[(size_t)y * 320 + (size_t)x];
    Check(DepthPlayer(v) == 1 && DepthMm(v) > 2300 && DepthMm(v) < 2500, "the trunk: player 1 at about 2.4 m (" + std::to_string(DepthMm(v)) + " mm)");
    Check(Near(x, 160, 1) && y > 100 && y < 120, "the spine lands near the middle (" + F(x) + "," + F(y) + ")");
    Check(px[0] == 0 && px[319] == 0, "no body in the corners: no reading");
    ProjectToDepth(body[joint::head], 320, 240, x, y);
    Check(DepthPlayer(px[(size_t)y * 320 + (size_t)x]) == 1, "the head is drawn");
    size_t count = 0;
    for (uint16_t pv : px) count += DepthPlayer(pv) == 1;
    Check(count > 2000 && count < 20000, "silhouette size plausible (" + std::to_string(count) + " pixels)");
    Check(DrawDepth(px.data(), 320, 240, 0, 4000, one, 1) && DepthMm(px[0]) == 4000 && DepthPlayer(px[0]) == 0, "background wall at 4 m");
    Joints second = body;
    for (Vec3& p : second) p.x += 0.9f;
    const Joints* two[] = {&body, &second};
    Check(DrawDepth(px.data(), 320, 240, 0, 0, two, 2), "two bodies");
    ProjectToDepth(second[joint::spine], 320, 240, x, y);
    Check(DepthPlayer(px[(size_t)y * 320 + (size_t)x]) == 2, "the second body is player 2");
    std::vector<uint16_t> small(80 * 60), big(640 * 480);
    Check(DrawDepth(small.data(), 80, 60, 0, 0, one, 1) && DrawDepth(big.data(), 640, 480, 0, 0, one, 1), "80x60 and 640x480");
    Check(!DrawDepth(px.data(), 100, 100, 0, 0, one, 1), "other sizes refused");
    // through the service
    MotionService s = MakeService();
    ResetPads();
    RaMotionDepth d{};
    d.struct_size = sizeof(d);
    d.width = 320, d.height = 240, d.pixels = px.data();
    RaBodyFrame bf{};
    bf.struct_size = sizeof(bf);
    Check(s.BodyFrame(bf) == RA_ERR_UNSUPPORTED, "no body before the first tick");
    Run(s, RA_MOTION_RACE, 3);
    Check(s.Depth(d) == RA_OK, "service depth");
    ProjectToDepth({0, 0.1f, 2.5f}, 320, 240, x, y);
    Check(DepthPlayer(px[(size_t)y * 320 + (size_t)x]) == 1, "service depth shows the player");
    RaMotionTick bad = Tick(RA_MOTION_RACE);
    bad.struct_size = 4;
    RaMotionOut o = NewOut();
    Check(s.Tick(bad, o) == RA_ERR_ARGS, "a too-small tick is refused");
}
}  // namespace

// ---- Sonic Free Riders' menus (recipes/x360/freeriders/hooks/menu_rules.h), on made-up guest memory
struct MadeUpMemory
{
    mutable std::map<uint32_t, uint32_t> words;
    mutable std::map<uint32_t, uint8_t> bytes;
    uint32_t Load32(uint32_t at) const { return words[at]; }
    uint8_t Load8(uint32_t at) const { return bytes[at]; }
    void Store8(uint32_t at, uint8_t v) const { bytes[at] = v; }
};

void TestFreeRidersMenus()
{
    // the menus noted in the frame after the one the sensor's thread read: just now, not long ago
    Check(fr::FramesSince(100, 101) == 0, "a menu noted one frame later is no frames ago");
    Check(fr::FramesSince(100, 100) == 0 && fr::FramesSince(131, 100) == 31, "frames since a menu");
    Check(fr::FramesSince(3, 0xFFFFFFFEu) == 5 && fr::FramesSince(0xFFFFFFFFu, 0) == 0, "frames since a menu, over the end of the count");

    // an item (1000) of a page (2000, the manager's second part) with a ring (3000) that is deaf
    const uint32_t menus = 100, list = 500, item = 1000, page = 2000, ring = 3000;
    for (int what = 0; what < 5; what++)
    {
        MadeUpMemory m;
        m.words = { { menus + 80, list }, { menus + 84, list + 16 }, { list, 1500 }, { list + 8, page },
                    { page + 344, 6 }, { 1500 + 344, 2 }, { item + 284, ring } };
        m.bytes[ring + 389] = 1;
        Check(fr::MenuPage(m, menus) == page && fr::MenuPage(m, 0) == 0, "the menu page is found");
        const bool updating = what != 4;
        fr::WithRingListening(m, updating ? menus : 0, item, [&] {
            Check(m.bytes[ring + 389] == 0, "the ring listens while the item updates");
            if (what == 0) return;                                   // nothing chosen
            m.bytes[ring + 389] = 77;                                // the ring is freed, and used by something else
            if (what == 1) m.words[menus + 84] = list + 8;           // the page left the list; the item, freed too, still names it
            if (what == 2) m.words[list + 8] = 0;                    // the same, its place emptied
            if (what >= 3) m.words[item + 284] = 0;                  // the item gave the ring up
        });
        Check(m.bytes[ring + 389] == (what == 0 ? 1 : 77),
              what == 0 ? "the ring is deaf again" : "nothing is written into a freed ring (" + std::to_string(what) + ")");
    }
}

// ---- which controller moves which player (RaMotionTick.pad_port), as Free Riders' hook fills it in by the Xbox 360
// core's rule (cores/x360/host/pad_players.h)
void TestPadPorts()
{
    recomparch::PadPlayers players;
    MotionService s = MakeService();
    const auto play = [&](unsigned there, uint32_t count, int jumps) {   // (a bit for each port; the port that jumps)
        for (int p = 0; p < 4; p++) s_pads[p] = Pad{}, s_pads[p].connected = there >> p & 1u;
        RaMotionOut o = Run(s, RA_MOTION_RACE, 3, count);
        for (int i = 0; i < 12; i++)
        {
            s_pads[jumps].buttons = i >= 2 && i < 6 ? 0x1000 : 0;   // (held, then let go: a jump at one of the two)
            players.Update(there, s_pads[jumps].buttons ? 1u << jumps : 0, 0);
            RaMotionTick t = Tick(RA_MOTION_RACE, count);
            fr::SetPadPorts(t, [&](int player) { return players.PortOf(player); });
            RaMotionOut now = NewOut();
            Check(s.Tick(t, now) == RA_OK, "tick with ports ok");
            for (int k = 0; k < 2; k++) o.race[k].jump |= now.race[k].jump, o.race[k].crouch |= now.race[k].crouch;
        }
        return (o.race[0].jump || o.race[0].crouch ? 1 : 0) | (o.race[1].jump || o.race[1].crouch ? 2 : 0);
    };
    Check(play(0b0010, 1, 1) == 1, "a controller only on port 2 moves player 1");
    Check(play(0b0110, 2, 1) == 1 && play(0b0110, 2, 2) == 2, "controllers on ports 2 and 3 move players 1 and 2");
    players = {};
    Check(play(0b0011, 2, 0) == 1 && play(0b0011, 2, 1) == 2, "controllers on ports 1 and 2 move players 1 and 2");
    players = {};
    Check(play(0b0010, 2, 1) == 1, "nobody's controller moves player 2, not player 1's");
    // a family built before the field: the port of the player's number, whatever lies behind its struct
    RaMotionTick old = Tick(RA_MOTION_RACE);
    old.struct_size = offsetof(RaMotionTick, pad_port);
    old.pad_port[0] = 3;
    ResetPads();
    s_pads[0].buttons = 0x1000;
    RaMotionOut o = NewOut();
    bool moved = false;
    for (int i = 0; i < 12; i++)
    {
        if (i == 6) s_pads[0].buttons = 0;
        Check(s.Tick(old, o) == RA_OK, "a tick of an older family is taken");
        moved |= o.race[0].jump || o.race[0].crouch;
    }
    Check(moved, "an older family's player 1 is port 1");
    ResetPads();
}

int main(int, char** argv)
{
    TestLayout();
    TestRaceTable();
    TestSpinAndAirTricks();
    TestPoses();
    TestTwoSkeletonCap();
    TestCursor();
    TestVoice();
    TestSmoothing();
    TestDepth();
    TestFreeRidersMenus();
    TestPadPorts();
    TestSensors(Check, argv[0]);   // (sensor_test.cpp: a real Kinect's side, batch 13)
    std::printf("%s: %d checks, %d failed\n", s_failures ? "FAILED" : "PASSED", s_checks, s_failures);
    return s_failures ? 1 : 0;
}
