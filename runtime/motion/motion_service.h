// SPDX-License-Identifier: GPL-3.0-or-later
// The motion service behind family.h's RaHost.motion_tick / motion_depth / body (revision 2):
// Kinect input for games played without a sensor, made from the player's controls. RecompArch's
// own code; it uses the FRR-derived parts of this folder (motion_types.h lists them).
//
// Per player (at most two, owner ruling K4) it keeps: the race actions from the pad
// (motion_race), the hands and menu cursor (motion_body's MenuHand, driven by the right stick, a
// mouse or a touch), the posed body (BodyPoser) eased by PoseSmoother, the menu hand steadying
// for pointed cursors, and the voice-command buttons. Each Tick is one sensor frame.
//
// The service does nothing until the first Tick (the host creates it on a family's first
// motion_tick call): a game that isn't a Kinect game never starts it. It never opens a camera,
// a sensor or a microphone itself; in the Webcam mode (batch 14) the host hands it the camera,
// in a Kinect mode (batch 13) the sensor (SetSensor).
#pragma once

#include "family/family.h"
#include "motion/camera_player.h"
#include "motion/camera_race.h"
#include "motion/motion_body.h"
#include "motion/motion_race.h"
#include "motion/motion_slots.h"
#include "motion/motion_smooth.h"
#include "motion/motion_types.h"
#include "motion/motion_voice.h"
#include "motion/sensor_kinect.h"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

namespace motion
{
class MotionService
{
public:
    // Reads pad `port` after the player's mappings; false: nothing there.
    using PadSource = std::function<bool(uint32_t port, Pad& out)>;
    explicit MotionService(PadSource pads);

    // A mouse or a finger on the game's picture for player `port` (0 or 1), from any thread. A
    // tap that comes and goes between two ticks is kept for the next tick (not lost).
    void SetPointer(uint32_t port, const Pointer& pointer);
    // One sensor frame. RA_ERR_ARGS for a bad or too-small struct.
    int Tick(const RaMotionTick& tick, RaMotionOut& out);
    // The depth picture of the last tick's bodies.
    int Depth(RaMotionDepth& io);
    // The last tick's bodies as RaBodyFrame (RA_ERR_UNSUPPORTED before the first tick).
    int BodyFrame(RaBodyFrame& out);

    // Player 1's body from a webcam (batch 14; null: back to the controls). While the camera has a
    // body (newer than half a second) and no control was touched for 1.5 s, player 1's skeleton is
    // the camera's and the race actions are read from it (camera_race.h); otherwise the posed body
    // as before. The two-skeleton cap holds either way. The service never opens the camera itself:
    // the host does, only in the Webcam mode (camera_gate.h).
    void SetCamera(std::shared_ptr<CameraPlayer> camera);
    // Whether the last tick's player 1 came from the camera.
    bool CameraDriving() const { return m_cameraDriving.load(); }

    // Test runs: an identified player's hand rises to the centre, not the corner.
    void SetStartCentred(bool on);
    // The body's easing between poses (seconds; 0 off).
    void SetSmoothing(float seconds);

    // A real sensor (batch 13: a Kinect on its open driver, sensor_kinect.h), or null for none.
    // While one is set, its skeletons (at most two, through the same slots and frame writers) and
    // its depth picture replace the posed ones, and the frame says RA_BODY_SENSOR, so the game's
    // own gesture detectors read the real body; the pad still gives the voice-command buttons.
    void SetSensor(std::shared_ptr<BodySensor> sensor);
    bool HasSensor();

    // Two players stand this far apart (metres either side of the middle, player 1 on the -x
    // side), so their depth silhouettes and hands don't overlap and a game can tell who is first.
    static constexpr float kPlayerSpacing = 0.45f;

private:
    struct Player
    {
        RaceInput race;
        MenuHand hand;
        BodyPoser poser;
        PoseSmoother smoother;
        MenuHandSteadying steadying;
        VoiceButtons voice;
        Joints joints{};
        // pointer state: the latest from SetPointer, a tap kept for the next tick, the last
        // position that moved the cursor
        Pointer pointer;
        bool tapLatched = false;
        float tapX = 0, tapY = 0;
        float lastPointerX = -1, lastPointerY = -1;
        std::array<float, 2> lastCursor{-1, -1};
        float stillSeconds = 0;
    };

    std::mutex m_lock;
    PadSource m_pads;
    std::array<Player, RA_MOTION_PLAYERS> m_players;
    PlayerSlots m_slots;
    std::vector<Body> m_bodies;   // the last tick's bodies (at most two)
    std::shared_ptr<BodySensor> m_sensor;
    bool m_sensorTick = false;    // the last tick's bodies came from the sensor
    std::vector<uint16_t> m_sensorDepth;
    uint32_t m_frameNumber = 0;
    uint64_t m_timeUs = 0;
    bool m_ticked = false;
    // the webcam (player 1)
    std::shared_ptr<CameraPlayer> m_camera;
    CameraInputSelection m_cameraSelect;
    CameraRaceInput m_cameraRace;
    std::atomic<bool> m_cameraDriving{false};
};
}  // namespace motion
