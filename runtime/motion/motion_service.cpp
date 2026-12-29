// SPDX-License-Identifier: GPL-3.0-or-later
// The motion service (motion_service.h). RecompArch's own code.
#include "motion/motion_service.h"
#include "motion/motion_depth.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace motion
{
MotionService::MotionService(PadSource pads) : m_pads(std::move(pads)) {}

void MotionService::SetStartCentred(bool on)
{
    std::lock_guard g(m_lock);
    for (Player& p : m_players) p.hand.SetStartCentred(on);
}

void MotionService::SetSmoothing(float seconds)
{
    std::lock_guard g(m_lock);
    for (Player& p : m_players) p.smoother.SetTimeConstant(seconds);
}

void MotionService::SetCamera(std::shared_ptr<CameraPlayer> camera)
{
    std::lock_guard g(m_lock);
    m_camera = std::move(camera);
    m_cameraRace = CameraRaceInput{};
    m_cameraSelect = CameraInputSelection{};
    if (!m_camera) m_cameraDriving = false;
}

void MotionService::SetPointer(uint32_t port, const Pointer& pointer)
{
    if (port >= RA_MOTION_PLAYERS) return;
    std::lock_guard g(m_lock);
    Player& p = m_players[port];
    // A finger down (or a mouse click) is kept until a tick has seen it: a tap shorter than a
    // sensor frame still moves the cursor there.
    if (pointer.valid && pointer.down) p.tapLatched = true, p.tapX = pointer.x, p.tapY = pointer.y;
    p.pointer = pointer;
}

int MotionService::Tick(const RaMotionTick& tick, RaMotionOut& out)
{
    if (tick.struct_size < offsetof(RaMotionTick, pad_port) || out.struct_size < sizeof(RaMotionOut)) return RA_ERR_ARGS;
    std::lock_guard g(m_lock);
    const float seconds = tick.seconds > 0 ? std::min(tick.seconds, 0.5f) : 1.0f / 30.0f;
    const uint32_t players = std::clamp<uint32_t>(tick.players, 1, RA_MOTION_PLAYERS);
    const bool racing = tick.scene == RA_MOTION_RACE, twoPlayerMenu = tick.scene == RA_MOTION_TWO_PLAYER_MENU;
    m_timeUs += (uint64_t)std::llround(seconds * 1e6);
    m_ticked = true;

    const uint32_t size = out.struct_size;
    std::memset(&out, 0, sizeof(RaMotionOut));
    out.struct_size = size;
    out.source = RA_BODY_POSED;

    m_bodies.clear();
    bool cameraUsed = false;
    for (uint32_t i = 0; i < RA_MOTION_PLAYERS; i++)
    {
        Player& p = m_players[i];
        Pad pad;
        // (an Xbox 360 game's players needn't be the ports of their numbers: cores/x360/host/pad_players.h)
        const uint32_t from = RA_HAS_FIELD(RaMotionTick, &tick, pad_port) && tick.pad_port[i] ? tick.pad_port[i] - 1 : i;
        if (i >= players || !m_pads || !m_pads(from, pad)) pad = Pad{};
        const uint32_t ev = tick.events[i];

        // what the game says happened
        if (ev & RA_MOTION_EVENT_FORGET) p.hand.Forget();
        if (ev & RA_MOTION_EVENT_IDENTIFIED) p.hand.Identify();
        if (ev & RA_MOTION_EVENT_NEW_CURSOR) p.hand.RearmMenu();
        if (ev & RA_MOTION_EVENT_CENTRE_CURSOR) p.hand.CentreCursor();
        if (ev & RA_MOTION_EVENT_SKIP_HOLD) p.hand.HoldSkip();
        if (ev & RA_MOTION_EVENT_SKIP_RELEASE) p.hand.ReleaseSkip();
        if (ev & RA_MOTION_EVENT_PAGE_CHANGED) p.hand.ParkPointed();

        // the controls
        p.race.Update(pad, seconds, (ev & RA_MOTION_EVENT_TAKEOFF) != 0);
        p.hand.Update(pad, racing, twoPlayerMenu, (ev & RA_MOTION_EVENT_CURSOR_PENDING) != 0);
        if (!racing)
        {
            // A mouse moves the cursor by hovering (when it moved); a finger by touching. A
            // stick push after a pointer takes the hand back (MenuHand clears "pointed").
            const Pointer& ptr = p.pointer;
            bool point = false;
            float px = 0, py = 0;
            if (p.tapLatched) point = true, px = p.tapX, py = p.tapY;
            else if (ptr.valid && !ptr.touch && p.lastPointerX < 0)
                p.lastPointerX = ptr.x, p.lastPointerY = ptr.y;   // first seen: a mouse merely resting over the picture moves nothing
            else if (ptr.valid && !ptr.touch && (std::fabs(ptr.x - p.lastPointerX) >= 1.0f || std::fabs(ptr.y - p.lastPointerY) >= 1.0f))
                point = true, px = ptr.x, py = ptr.y;
            else if (ptr.valid && ptr.touch && ptr.down) point = true, px = ptr.x, py = ptr.y;
            if (point)
            {
                p.hand.PointRight(px, py);
                p.lastPointerX = px, p.lastPointerY = py;
            }
            p.tapLatched = false;
        }
        else p.tapLatched = false;

        if (i >= players)
        {
            p.smoother.Reset();
            continue;
        }

        // player 1 from the webcam (batch 14), when it sees a body and no control was touched
        if (i == 0 && m_camera)
        {
            const CameraBody cam = m_camera->Latest();
            m_cameraRace.Update(cam.joints, cam.sequence, seconds, racing);
            if (m_cameraSelect.Update(pad, cam.sequence ? cam.ageMs : -1, double(m_timeUs) / 1e6))
            {
                cameraUsed = true;
                p.smoother.Reset();
                p.joints = cam.joints;
                // a menu hand is a cursor: steadied (motion_smooth.h); racing hands pass through
                p.steadying.Steady(p.joints, !racing, 3);
                Body b;
                b.tracking_id = i + 1;
                b.joints = p.joints;
                b.states.fill(RA_NUI_TRACKED);
                b.position = p.joints[joint::hip_center];
                b.enrollment = p.hand.Enrollment();
                m_bodies.push_back(b);
                out.race[i] = m_cameraRace.Actions();
                RaMotionMenu& m = out.menu[i];
                const Vec3 h = p.joints[joint::hand_right], e = p.joints[joint::elbow_right], hip = p.joints[joint::hip_center];
                m.hand_raised = h.y > e.y && h.y > hip.y + 0.2f ? 1 : 0;
                if (m.hand_raised)
                {
                    const auto c = MenuHand::CursorForHand(h.x, h.y);
                    m.cursor_x = c[0], m.cursor_y = c[1];
                    const bool still = std::fabs(c[0] - p.lastCursor[0]) < 1.0f && std::fabs(c[1] - p.lastCursor[1]) < 1.0f;
                    p.stillSeconds = still ? p.stillSeconds + seconds : 0.0f;
                    p.lastCursor = c;
                }
                else p.stillSeconds = 0, p.lastCursor = {-1, -1};
                m.still_seconds = p.stillSeconds;
                int32_t ring = 0;
                out.voice_word[i] = p.voice.Update(pad.connected ? pad.buttons : 0, racing, ring);
                out.ring_step[i] = ring;
                continue;
            }
        }

        // the body: posed, then eased (races) or steadied (a pointed menu hand)
        Joints pose = p.poser.Pose(tick.scene, p.race.Actions(), p.hand, i, seconds);
        // two players stand side by side, player 1 on the -x side: a game that sorts people by
        // where they stand takes that one as its first player (Free Riders does: its body records
        // hold x mirrored, and of two the greater is first; with both in one spot it took player 2)
        const float dx = players < 2 ? 0.0f : i == 0 ? -kPlayerSpacing : kPlayerSpacing;
        for (Vec3& v : pose) v.x += dx;
        if (racing) p.joints = p.smoother.Step(pose, seconds);
        else
        {
            p.smoother.Reset();
            p.joints = pose;
        }
        p.steadying.Steady(p.joints, !racing && p.hand.Pointed(), 2);

        Body b;
        b.tracking_id = i + 1;
        b.joints = p.joints;
        b.states.fill(RA_NUI_TRACKED);
        b.position = p.joints[joint::hip_center];
        b.enrollment = p.hand.Enrollment();
        m_bodies.push_back(b);

        // what the family hands on
        out.race[i] = p.race.Actions();
        RaMotionMenu& m = out.menu[i];
        m.hand_raised = p.hand.Raised() ? 1 : 0;
        m.pointed = p.hand.Pointed() ? 1 : 0;
        if (m.hand_raised)
        {
            const Vec3 h = p.joints[joint::hand_right];
            const auto c = MenuHand::CursorForHand(h.x - dx, h.y);   // (the law is for a body at x 0)
            m.cursor_x = c[0], m.cursor_y = c[1];
            const bool still = std::fabs(c[0] - p.lastCursor[0]) < 1.0f && std::fabs(c[1] - p.lastCursor[1]) < 1.0f;
            p.stillSeconds = still ? p.stillSeconds + seconds : 0.0f;
            p.lastCursor = c;
        }
        else p.stillSeconds = 0, p.lastCursor = {-1, -1};
        m.still_seconds = p.stillSeconds;
        int32_t ring = 0;
        out.voice_word[i] = p.voice.Update(pad.connected ? pad.buttons : 0, racing, ring);
        out.ring_step[i] = ring;
    }

    // a webcam's body (no depth: the race comes from RaMotionRace, as for a posed body; a real
    // sensor's RA_BODY_SENSOR lets the game's own recognisers decide, batch 13)
    if (cameraUsed) out.source = RA_BODY_CAMERA;
    m_cameraDriving = cameraUsed;

    // A real sensor's bodies replace the posed ones (batch 13): the game's own detectors read them
    // (race[] stays empty: nothing is answered from the pad), and its depth picture is the sensor's.
    // A sensor that sees nobody gives no skeleton, as a real Kinect would.
    m_sensorTick = false;
    if (m_sensor)
    {
        std::vector<Body> seen;
        uint64_t seenUs = 0;
        if (!m_sensor->Bodies(seen, seenUs)) seen.clear();
        ExpireBodies(seen, seenUs, SensorNowUs());
        const auto chosen = m_slots.Assign(seen);
        m_bodies.clear();
        for (uint32_t slot = 0; slot < RA_MOTION_PLAYERS; slot++)
            if (chosen[slot])
            {
                Body b = *chosen[slot];
                b.enrollment = m_players[slot].hand.Enrollment();
                m_bodies.push_back(b);
            }
        for (uint32_t i = 0; i < RA_MOTION_PLAYERS; i++)
        {
            out.race[i] = RaMotionRace{};
            out.menu[i] = RaMotionMenu{};
        }
        out.source = RA_BODY_SENSOR;
        m_sensorTick = true;
    }

    // At most two tracked skeletons, whatever happened above (K4).
    m_slots.Retain(m_bodies);
    std::array<const Body*, RA_MOTION_PLAYERS> list{};
    for (size_t i = 0; i < m_bodies.size() && i < list.size(); i++) list[i] = &m_bodies[i];
    out.players = BuildSkeletonFrame(out.frame, ++m_frameNumber, m_timeUs / 1000, list.data(), m_bodies.size());
    return RA_OK;
}

int MotionService::Depth(RaMotionDepth& io)
{
    if (io.struct_size < sizeof(RaMotionDepth)) return RA_ERR_ARGS;
    std::lock_guard g(m_lock);
    if (m_sensorTick)
    {
        // the sensor's own picture (320x240), as the game asks for it (80x60 / 320x240 / 640x480:
        // nearest pixel); before its first picture, an empty one (no reading anywhere)
        const bool size = (io.width == 80 && io.height == 60) || (io.width == 320 && io.height == 240) ||
                          (io.width == 640 && io.height == 480);
        if (!io.pixels || !size) return RA_ERR_ARGS;
        if (!m_sensor->Depth(m_sensorDepth) || m_sensorDepth.size() != size_t(sensor::kDepthWidth) * sensor::kDepthHeight)
            m_sensorDepth.assign(size_t(sensor::kDepthWidth) * sensor::kDepthHeight, 0);
        const uint32_t pitch = io.pitch ? io.pitch : io.width;
        for (uint32_t y = 0; y < io.height; y++)
            for (uint32_t x = 0; x < io.width; x++)
                io.pixels[size_t(y) * pitch + x] =
                    m_sensorDepth[size_t(y * sensor::kDepthHeight / io.height) * sensor::kDepthWidth + x * sensor::kDepthWidth / io.width];
        return RA_OK;
    }
    std::array<const Joints*, RA_MOTION_PLAYERS> list{};
    size_t n = 0;
    for (const Body& b : m_bodies)
        if (n < list.size()) list[n++] = &b.joints;
    // (player numbers in the picture follow the frame's slots: the first body is player 1)
    return DrawDepth(io.pixels, io.width, io.height, io.pitch, io.background_mm, list.data(), n) ? RA_OK : RA_ERR_ARGS;
}

int MotionService::BodyFrame(RaBodyFrame& out)
{
    if (out.struct_size < sizeof(RaBodyFrame)) return RA_ERR_ARGS;
    std::lock_guard g(m_lock);
    if (!m_ticked) return RA_ERR_UNSUPPORTED;
    std::array<const Body*, RA_MOTION_PLAYERS> list{};
    for (size_t i = 0; i < m_bodies.size() && i < list.size(); i++) list[i] = &m_bodies[i];
    BuildBodyFrame(out, m_timeUs, list.data(), m_bodies.size());
    if (m_sensorTick) out.source = RA_BODY_SENSOR;
    return RA_OK;
}

void MotionService::SetSensor(std::shared_ptr<BodySensor> sensor)
{
    std::lock_guard g(m_lock);
    m_sensor = std::move(sensor);
    if (!m_sensor) m_sensorDepth.clear();
}

bool MotionService::HasSensor()
{
    std::lock_guard g(m_lock);
    return m_sensor != nullptr;
}
}  // namespace motion
