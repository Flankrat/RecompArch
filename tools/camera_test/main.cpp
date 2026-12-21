// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_camera_test: webcam body tracking (runtime/motion, batch 14) without a webcam. It
// never opens a camera: pictures come from a file (person_arms_out_cc0.ppm, CC0, README.md) or
// are made up here. Checks, in this order:
//   1. the camera rules: Controller mode (and an unknown mode) runs no camera or model code: no
//      device listing, no permission, no ONNX Runtime, no model, no Media Foundation (Windows)
//      -- checked before anything else in this program could have loaded them;
//   2. the picture converters (YUY2, NV12, Android's YUV_420_888 turned upright), the camera
//      choice by name;
//   3. the MediaPipe pre/post-processing (anchors, detector decode, inputs, landmark decode);
//   4. the skeleton from the model's points (scale, sides, mirror), the derived joints;
//   5. the 1-Euro smoothing and the limb stabiliser;
//   6. the race actions from a body (calibration, lean both ways, crouch then jump, lean forward,
//      brake, both hands up, reach);
//   7. the pose model itself on the recorded picture (when cmake/pose.cmake downloaded ONNX
//      Runtime and the models): a body found, its shape believable, none in an empty picture;
//   8. a camera player end to end (recorded pictures in, the motion service's skeleton frame out),
//      the pad taking over, the "Camera on" state and the off switch, and the TWO-skeleton cap
//      with a camera player and two pads.
// Exit code 0: every check passed (a missing model is reported, not failed, unless
// RECOMP_CAMERA_TEST_NEED_MODEL=1).
#include "family/family.h"
#include "motion/camera_capture.h"
#include "motion/camera_gate.h"
#include "motion/camera_player.h"
#include "motion/camera_race.h"
#include "motion/motion_body.h"
#include "motion/motion_service.h"
#include "motion/pose_estimator.h"
#include "motion/pose_filter.h"
#include "motion/pose_mediapipe.h"
#include "motion/pose_skeleton.h"
#ifdef RECOMP_HAS_POSE
#include "motion/pose_onnx.h"
#endif

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <thread>
#include <vector>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

using namespace motion;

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

// whether a library is in this process
bool Loaded(const char* name)
{
#ifdef _WIN32
    return GetModuleHandleA(name) != nullptr;
#else
    std::ifstream maps("/proc/self/maps");
    std::string line;
    while (std::getline(maps, line))
        if (line.find(name) != std::string::npos) return true;
    return false;
#endif
}

// a binary PPM (P6) as BGRA
bool LoadPpm(const std::string& path, PoseImage& out)
{
    std::ifstream f(path, std::ios::binary);
    std::string magic;
    int w = 0, h = 0, max = 0;
    if (!(f >> magic >> w >> h >> max) || magic != "P6" || max != 255 || w <= 0 || h <= 0) return false;
    f.get();
    std::vector<uint8_t> rgb(size_t(w) * h * 3);
    if (!f.read((char*)rgb.data(), rgb.size())) return false;
    out.width = w, out.height = h;
    out.bgra.resize(size_t(w) * h * 4);
    for (size_t i = 0; i < size_t(w) * h; i++)
    {
        out.bgra[i * 4 + 0] = rgb[i * 3 + 2];
        out.bgra[i * 4 + 1] = rgb[i * 3 + 1];
        out.bgra[i * 4 + 2] = rgb[i * 3 + 0];
        out.bgra[i * 4 + 3] = 255;
    }
    out.number = 1;
    return true;
}
PoseImage Mirrored(const PoseImage& in)
{
    PoseImage out = in;
    for (uint32_t y = 0; y < in.height; y++)
        for (uint32_t x = 0; x < in.width; x++)
            std::memcpy(&out.bgra[(size_t(y) * in.width + x) * 4], &in.bgra[(size_t(y) * in.width + (in.width - 1 - x)) * 4], 4);
    return out;
}

// ---- a made-up body in the model's world space (hip-relative metres, +x the picture's right,
// +y down, +z away): a person facing the camera, arms out (T pose); their right side is on the
// picture's LEFT (-x)
PoseLandmarks TPoseLandmarks(float armsUpY = 0.0f)
{
    PoseLandmarks l{};
    const auto set = [&](uint32_t i, float x, float y, float z) {
        l[i].world = {x, y, z};
        l[i].has_world = true;
        l[i].score = 0.95f;
        l[i].x = 320 + x * 300, l[i].y = 240 + y * 300;
    };
    using namespace pose_point;
    set(nose, 0, -0.62f, -0.05f);
    set(eye_left, 0.03f, -0.65f, -0.04f), set(eye_right, -0.03f, -0.65f, -0.04f);
    set(ear_left, 0.07f, -0.63f, 0), set(ear_right, -0.07f, -0.63f, 0);
    set(shoulder_left, 0.18f, -0.45f, 0), set(shoulder_right, -0.18f, -0.45f, 0);
    set(elbow_left, 0.45f, -0.45f + armsUpY * 0.5f, 0), set(elbow_right, -0.45f, -0.45f + armsUpY * 0.5f, 0);
    set(wrist_left, 0.70f, -0.45f + armsUpY, 0), set(wrist_right, -0.70f, -0.45f + armsUpY, 0);
    set(hip_left, 0.1f, 0, 0), set(hip_right, -0.1f, 0, 0);
    set(knee_left, 0.1f, 0.45f, 0), set(knee_right, -0.1f, 0.45f, 0);
    set(ankle_left, 0.1f, 0.9f, 0), set(ankle_right, -0.1f, 0.9f, 0);
    return l;
}

// ---- a made-up skeleton in sensor space for the race checks: standing, leaning `roll` radians
// to the player's right about the hips, `pitch` towards the sensor, hips `drop` metres lower
Joints Body(float roll = 0, float pitch = 0, float drop = 0, bool armsUp = false, int reach = 0, bool facing = false)
{
    Joints j{};
    const float hipY = 0.0f - drop, ankleY = -0.9f;
    const auto upper = [&](float x, float y, float z) {
        // turn about the hips: roll in x/y, pitch in z/y
        const float ry = y * std::cos(roll) - 0, rx = x + y * std::sin(roll);
        const float pz = z - ry * std::sin(pitch), py = ry * std::cos(pitch);
        return Vec3{rx, hipY + py, 2.5f + pz};
    };
    // shoulders turned 50 degrees (riding stance) unless facing the camera square on
    const float sx = facing ? 0.18f : 0.18f * std::cos(0.87f), sz = facing ? 0.0f : 0.18f * std::sin(0.87f);
    j[joint::hip_center] = {0, hipY, 2.5f};
    j[joint::hip_left] = {-(facing ? 0.1f : 0.064f), hipY, 2.5f + (facing ? 0 : 0.077f)};
    j[joint::hip_right] = {(facing ? 0.1f : 0.064f), hipY, 2.5f - (facing ? 0 : 0.077f)};
    j[joint::spine] = upper(0, 0.25f, 0);
    j[joint::shoulder_center] = upper(0, 0.45f, 0);
    j[joint::head] = upper(0, 0.65f, 0);
    j[joint::shoulder_left] = upper(-sx, 0.45f, sz);
    j[joint::shoulder_right] = upper(sx, 0.45f, -sz);
    j[joint::elbow_left] = upper(-sx - 0.05f, armsUp ? 0.7f : 0.2f, sz);
    j[joint::elbow_right] = upper(sx + 0.05f, armsUp ? 0.7f : 0.2f, -sz);
    j[joint::hand_left] = upper(-sx - (reach < 0 ? 0.6f : 0.05f), armsUp ? 0.95f : (reach < 0 ? 0.35f : -0.05f), sz);
    j[joint::hand_right] = upper(sx + (reach > 0 ? 0.6f : 0.05f), armsUp ? 0.95f : (reach > 0 ? 0.35f : -0.05f), -sz);
    j[joint::wrist_left] = j[joint::hand_left], j[joint::wrist_right] = j[joint::hand_right];
    // legs: bent knees when the hips drop (the ankles stay on the floor)
    for (int side = 0; side < 2; side++)
    {
        const float x = side ? 0.1f : -0.1f;
        j[side ? joint::knee_right : joint::knee_left] = {x, (hipY + ankleY) / 2, 2.5f - drop * 0.6f};
        j[side ? joint::ankle_right : joint::ankle_left] = {x, ankleY, 2.5f};
        j[side ? joint::foot_right : joint::foot_left] = {x, ankleY - 0.05f, 2.42f};
    }
    return j;
}

// ---- a camera that hands over the same recorded picture again and again (never a device)
class RecordedCamera final : public CameraCapture
{
public:
    explicit RecordedCamera(PoseImage picture) : m_picture(std::move(picture)) {}
    bool Next(CameraFrame& frame) override
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(33));   // (30 pictures a second)
        frame = m_picture;
        frame.number = ++m_number;
        return true;
    }
    const std::string& Name() const override { return m_name; }

private:
    PoseImage m_picture;
    uint64_t m_number = 0;
    std::string m_name = "recorded picture (test)";
};
// a model that always finds the T pose (when the real one isn't here)
class FixedPose final : public PoseEstimator
{
public:
    bool Estimate(const PoseImage&, PoseLandmarks& out) override
    {
        out = TPoseLandmarks();
        return true;
    }
};

Pad s_pads[4];
RaMotionTick Tick(RaMotionScene scene, uint32_t players = 1)
{
    RaMotionTick t{};
    t.struct_size = sizeof(t);
    t.scene = scene;
    t.players = players;
    t.seconds = 1.0f / 30.0f;
    return t;
}
RaMotionOut Out()
{
    RaMotionOut o{};
    o.struct_size = sizeof(o);
    return o;
}
uint32_t Tracked(const RaNuiSkeletonFrame& f)
{
    uint32_t n = 0;
    for (const auto& s : f.skeleton) n += s.tracking_state == RA_NUI_TRACKED;
    return n;
}

// ================================================================ 1. the camera rules
void OffByDefault()
{
    CameraGate::ResetCountsForTest();
    for (const char* mode : {"controller", "", "kinect3", "Webcam ", "off"})
        Check(StartCameraFor(mode, {}) == nullptr, std::string("no camera player for body_input '") + mode + "'");
    // a Controller-mode game: the motion service on its own, menus and races, one and two players
    MotionService service([](uint32_t port, Pad& out) {
        if (port >= 4 || !s_pads[port].connected) return false;
        out = s_pads[port];
        return true;
    });
    s_pads[0] = {true, 0, 0, 0, 0, 0, 0, 0};
    for (int i = 0; i < 300; i++)
    {
        RaMotionOut o = Out();
        s_pads[0].lx = int16_t(i % 60 < 30 ? 20000 : -20000);
        service.Tick(Tick(i < 150 ? RA_MOTION_MENU : RA_MOTION_RACE, i % 2 ? 2 : 1), o);
        if (o.source != RA_BODY_POSED) Check(false, "Controller mode: a posed body, never a sensor's");
    }
    Check(!service.CameraDriving(), "Controller mode: the camera never drives");
    Check(CameraGate::TotalCount() == 0, "Controller mode: no camera step ran (listing, open, permission, runtime, model): " +
                                             std::to_string(CameraGate::TotalCount()));
    Check(PoseEstimator::OpenCalls() == 0, "Controller mode: no pose estimator opened");
    Check(!CameraGate::IsOn(), "Controller mode: no \"Camera on\"");
#ifdef RECOMP_HAS_POSE
    Check(!OnnxRuntimeLoaded(), "Controller mode: ONNX Runtime not loaded");
#endif
#ifdef _WIN32
    Check(!Loaded("onnxruntime.dll"), "Controller mode: onnxruntime.dll not in the process");
    Check(!Loaded("mfplat.dll") && !Loaded("mfreadwrite.dll"), "Controller mode: Media Foundation not in the process");
#else
    Check(!Loaded("libonnxruntime"), "Controller mode: libonnxruntime not in the process");
#endif
}

// ================================================================ 2. pictures
void Pictures()
{
    // YUY2: white, black (studio range 235 / 16)
    std::vector<uint8_t> yuy2 = {235, 128, 16, 128, 235, 128, 16, 128};
    CameraFrame f;
    Check(ConvertCameraPixels(CameraPixels::yuy2, yuy2, 2, 2, 0, f), "YUY2 converts");
    Check(f.width == 2 && f.bgra.size() == 16 && f.bgra[0] == 255 && f.bgra[1] == 255 && f.bgra[2] == 255 && f.bgra[4] == 0 &&
              f.bgra[3] == 255,
          "YUY2: white then black, alpha 255");
    // NV12: pure red-ish chroma (V high)
    std::vector<uint8_t> nv12 = {128, 128, 128, 128, 128, 240};
    Check(ConvertCameraPixels(CameraPixels::nv12, nv12, 2, 2, 0, f) && f.bgra[2] > 200 && f.bgra[1] < 128, "NV12: V high is red");
    Check(!ConvertCameraPixels(CameraPixels::nv12, std::vector<uint8_t>(5), 2, 2, 0, f), "NV12: too short refused");
    Check(!ConvertCameraPixels(CameraPixels::bgra, std::vector<uint8_t>(16), 3, 2, 0, f), "odd width refused");
    // YUV_420_888 4x2, turned 90: 2x4
    std::vector<uint8_t> y(8, 128), u(2, 128), v(2, 128);
    y[0] = 235;   // top-left white
    CameraYuvPlanes planes{y, u, v, 4, 2, 1};
    Check(ConvertCameraYuv420(planes, 4, 2, 90, f) && f.width == 2 && f.height == 4, "YUV420 turned 90: sideways size");
    Check(f.bgra[(0 * 2 + 1) * 4] == 255, "YUV420 turned 90: the top-left pixel lands top-right");
    Check(CameraUprightRotation(270, true, 90) == 0 && CameraUprightRotation(90, false, 90) == 0 && CameraUprightRotation(90, false, 0) == 90,
          "upright rotation for front / back cameras");
    const std::vector<std::string> names = {"Integrated Camera", "Live Gamer Portable 2", "OBS Virtual Camera"};
    Check(CameraDeviceIndex(names, "OBS Virtual Camera") == 2 && CameraDeviceIndex(names, "Gamer") == 1 && CameraDeviceIndex(names, "2") == 2 &&
              CameraDeviceIndex(names, "nope") == 0 && CameraDeviceIndex(names, "") == 0,
          "camera chosen by name, part of a name, place; else the first");
}

// ================================================================ 3. MediaPipe
void MediaPipe()
{
    Check(Near(PersonAnchor(0)[0], 0.5f / 28, 1e-4f) && PersonAnchor(0) == PersonAnchor(1), "detector anchors: first cell twice");
    Check(Near(PersonAnchor(1568)[0], 0.5f / 14, 1e-4f) && Near(PersonAnchor(2253)[0], 6.5f / 7, 1e-4f), "detector anchor strides");
    std::vector<float> boxes(kPersonAnchors * 12), scores(kPersonAnchors, -100);
    const size_t at = 800;
    const auto a = PersonAnchor(at);
    scores[at] = 10;
    boxes[at * 12 + 4] = (0.5f - a[0]) * 224, boxes[at * 12 + 5] = (0.5f - a[1]) * 224;
    boxes[at * 12 + 6] = (0.5f - a[0]) * 224, boxes[at * 12 + 7] = (0.125f - a[1]) * 224;
    auto region = DecodePerson(boxes, scores, 640, 480, .5f);
    Check(region && Near(region->x, 320, .01f) && Near(region->y, 240, .01f), "detection: letterbox removed");
    Check(region && Near(region->radius, 300, .01f) && Near(region->angle, 0, 1e-4f), "detection: hip / full-body crop upright");
    scores[at] = -100;
    Check(!DecodePerson(boxes, scores, 640, 480, .5f), "nobody confident: no crop");
    Check(!DecodePerson({}, scores, 640, 480, .5f), "malformed detector output refused");
    PoseImage img;
    img.width = img.height = 2;
    img.bgra = {0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 255};
    const PoseRegion r{1, 1, 1, 0};
    auto pose = MediaPipeInput(img, r, false);
    const size_t p = (128 * 256 + 128) * 3;
    Check(pose.size() == 256 * 256 * 3 && Near(pose[p], 1, 1e-3f) && Near(pose[p + 1], 0, 1e-3f), "pose input: NHWC RGB 0..1");
    auto det = MediaPipeInput(img, r, true);
    const size_t d = 112 * 224 + 112;
    Check(det.size() == 224 * 224 * 3 && Near(det[d], 1, 1e-3f) && Near(det[224 * 224 + d], -1, 1e-3f), "detector input: NCHW -1..1");
    // landmark decode: 39 points, all at the crop's centre, world points given, confident
    std::vector<float> image(195, 0), world(117, 0);
    for (int i = 0; i < 39; i++) image[i * 5] = 128, image[i * 5 + 1] = 128, image[i * 5 + 3] = 5, image[i * 5 + 4] = 5;
    world[11 * 3] = 0.2f;   // MediaPipe 11 = left shoulder
    image[34 * 5 + 1] = 0;  // the next crop: full body above the hips
    PoseLandmarks out{};
    std::optional<PoseRegion> next;
    Check(DecodeMediaPipe(image, world, 5, PoseRegion{100, 100, 50, 0}, .5f, out, next), "landmarks decode");
    Check(out[pose_point::shoulder_left].has_world && Near(out[pose_point::shoulder_left].world[0], 0.2f, 1e-5f),
          "COCO left shoulder = MediaPipe 11, world point kept (batch 13 needs has_world)");
    Check(Near(out[pose_point::nose].x, 100, .01f) && out[pose_point::nose].score > 0.99f, "landmark at the crop's centre, confident");
    Check(next.has_value(), "the next crop comes from the auxiliary landmarks");
    Check(!DecodeMediaPipe(image, world, 0.1f, PoseRegion{100, 100, 50, 0}, .5f, out, next), "low confidence: nobody");
}

// ================================================================ 4. skeleton
void Skeleton()
{
    Joints j{};
    Check(PoseToJoints(TPoseLandmarks(), 640, 480, j), "T pose -> joints");
    Check(Near(j[joint::shoulder_right].x - j[joint::shoulder_left].x, 0.36f, 1e-3f), "shoulders scaled to 0.36 m, the player's right at +x");
    Check(Near(j[joint::hip_center].z, 2.5f, 1e-4f) && Near(j[joint::hip_center].y, 0, 1e-4f), "hips pinned at 2.5 m");
    Check(j[joint::head].y > j[joint::shoulder_center].y && j[joint::ankle_left].y < j[joint::knee_left].y, "head up, ankles down");
    Check(j[joint::hand_right].x > 0.6f && Near(j[joint::hand_right].y, j[joint::shoulder_right].y, 1e-3f), "right hand out to the right");
    Check(Near(j[joint::wrist_right].x, j[joint::elbow_right].x + 0.9f * (j[joint::hand_right].x - j[joint::elbow_right].x), 1e-4f),
          "wrist made 90% down the forearm");
    Joints m{};
    Check(PoseToJoints(TPoseLandmarks(), 640, 480, m, true), "mirrored picture");
    Check(Near(m[joint::shoulder_right].x, j[joint::shoulder_right].x, 1e-4f) && Near(m[joint::hand_right].x, j[joint::hand_right].x, 1e-4f),
          "a mirrored picture gives the same body (sides swapped back)");
    PoseLandmarks bad = TPoseLandmarks();
    bad[pose_point::hip_left].has_world = false;
    Check(!PoseToJoints(bad, 640, 480, j), "a partial world pose is no pose");
    bad = TPoseLandmarks();
    bad[pose_point::shoulder_left].world = bad[pose_point::shoulder_right].world;
    Check(!PoseToJoints(bad, 640, 480, j), "collapsed shoulders: no pose");
}

// ================================================================ 5. filters
void Filters()
{
    PoseSmoothing smooth;
    PoseLandmarks l = TPoseLandmarks();
    float worst = 0;
    for (int i = 0; i < 90; i++)
    {
        PoseLandmarks n = TPoseLandmarks();
        const float jitter = (i % 2 ? 1 : -1) * 0.01f;   // 1 cm back and forth each picture
        n[pose_point::wrist_right].world[0] += jitter;
        smooth.Smooth(n, 1.0 / 30);
        if (i > 30) worst = std::max(worst, std::fabs(n[pose_point::wrist_right].world[0] - l[pose_point::wrist_right].world[0]));
    }
    Check(worst < 0.004f, "1-Euro: 1 cm of jitter settles under 4 mm (" + F(worst) + ")");
    PoseLandmarks moved = TPoseLandmarks();
    for (int i = 0; i < 15; i++)
    {
        moved = TPoseLandmarks();
        moved[pose_point::wrist_right].world[1] = -0.45f - 0.02f * (i + 1);   // a hand raised 60 cm/s
        smooth.Smooth(moved, 1.0 / 30);
    }
    Check(moved[pose_point::wrist_right].world[1] < -0.65f, "1-Euro: a real movement follows (" + F(moved[pose_point::wrist_right].world[1]) + ")");

    PoseStabilizer stab;
    for (int i = 0; i < 10; i++)
    {
        PoseLandmarks s = TPoseLandmarks();
        stab.Stabilize(s, 1.0 / 30);
    }
    PoseLandmarks jump = TPoseLandmarks();
    jump[pose_point::wrist_right].world[0] += 0.8f;   // one picture puts the hand 80 cm away
    stab.Stabilize(jump, 1.0 / 30);
    Check(stab.Held() >= 1 && Near(jump[pose_point::wrist_right].world[0], -0.70f, 0.05f), "stabiliser: a one-picture jump is held");
    PoseLandmarks low = TPoseLandmarks();
    low[pose_point::elbow_left].score = 0.1f;
    stab.Stabilize(low, 1.0 / 30);
    Check(stab.Held() >= 1, "stabiliser: an unsure elbow is held");
}

// ================================================================ 6. race actions
struct RaceRun
{
    CameraRaceInput in;
    uint64_t seq = 0;
    RaMotionRace Step(const Joints& j, int pictures = 1)
    {
        for (int i = 0; i < pictures; i++) in.Update(j, ++seq, 1.0f / 30, true);
        return in.Actions();
    }
};
void Race()
{
    {
        RaceRun r;
        r.Step(Body(), 30);   // a second standing still: calibrated
        Check(r.in.Motion().Ready(), "race: the upright stance calibrates in a second");
        Check(r.Step(Body()).lean == 0 && !std::signbit(r.Step(Body()).lean), "race: standing is a lean of +0");
        Check(r.Step(Body(0.4f), 10).lean > 0.5f, "race: leaning to the player's right leans right (" + F(r.in.Actions().lean) + ")");
        r.Step(Body(), 15);
        Check(r.Step(Body(-0.4f), 10).lean < -0.5f, "race: leaning left leans left (" + F(r.in.Actions().lean) + ")");
        Check(r.in.Actions().steer_direct == 0, "race: a body's lean keeps the game's own smoothing");
    }
    {
        // the batch 9 posed body as a camera would see it: the same lean comes back out
        RaceRun r;
        BodyPoser poser;
        MenuHand hand;
        RaMotionRace still{}, right{};
        right.lean = 1;
        for (int i = 0; i < 30; i++) r.Step(poser.Pose(RA_MOTION_RACE, still, hand, 0, 1.0f / 30));
        float lean = 0;
        for (int i = 0; i < 15; i++) lean = r.Step(poser.Pose(RA_MOTION_RACE, right, hand, 0, 1.0f / 30)).lean;
        Check(lean > 0.3f, "race: the posed body's right lean reads as a right lean (" + F(lean) + ")");
    }
    {
        RaceRun r;
        r.Step(Body(), 30);
        bool crouched = false, jumped = false;
        for (int i = 0; i < 15; i++) crouched |= r.Step(Body(0, 0, 0.35f)).crouch != 0;
        Check(crouched, "race: hips 35 cm lower is a crouch");
        for (int i = 0; i < 10; i++) jumped |= r.Step(Body()).jump != 0;
        Check(jumped, "race: rising out of the crouch is the jump");
    }
    {
        RaceRun r;
        r.Step(Body(), 30);
        bool boost = false;
        // (leaning over two thirds of a second: a snap in one picture moves the arms fast enough to
        // count as an arm gesture, which holds the speed-up off until the body is back upright)
        for (int i = 1; i <= 20; i++) r.Step(Body(0, 0.5f * i / 20));
        for (int i = 0; i < 20; i++) boost |= r.Step(Body(0, 0.5f)).lean_forward > 0;
        Check(boost, "race: leaning 30 degrees towards the camera speeds up");
    }
    {
        RaceRun r;
        r.Step(Body(), 30);
        bool brake = false;
        for (int i = 0; i < 20; i++) brake |= r.Step(Body(0, 0, 0, false, 0, true)).brake_grab != 0;
        Check(brake, "race: facing the camera square on brakes");
        Check(r.Step(Body(0, 0, 0, true)).raise_hands == 1, "race: both hands over the head raise them");
        Check(r.Step(Body(0, 0, 0, false, 1)).reach == 1 && r.Step(Body(0, 0, 0, false, -1)).reach == -1, "race: a hand far out reaches that way");
    }
    {
        CameraRaceInput in;
        in.Update(Body(), 1, 1.0f / 30, false);
        Check(!in.Motion().Ready() && in.Actions().crouch == 0, "race: in the menus nothing is calibrated or pressed");
    }
}

// ================================================================ 7. the model on a recorded picture
bool s_modelHere = false;
void Model(const PoseImage& person)
{
#ifdef RECOMP_HAS_POSE
    std::string why;
    auto est = PoseEstimator::Open(why);
    if (!est)
    {
        std::printf("note: no pose model here (%s): the model checks are skipped\n", why.c_str());
        const char* need = std::getenv("RECOMP_CAMERA_TEST_NEED_MODEL");
        Check(!(need && *need == '1'), "the pose model is needed (RECOMP_CAMERA_TEST_NEED_MODEL=1): " + why);
        return;
    }
    s_modelHere = true;
    Check(OnnxRuntimeLoaded() && CameraGate::Count(CameraStep::load_runtime) == 1 && CameraGate::Count(CameraStep::load_model) == 2,
          "the camera gate counted the runtime and both models");
    PoseLandmarks l{};
    const auto t0 = std::chrono::steady_clock::now();
    const bool found = est->Estimate(person, l);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("pose model: %s in %.1f ms (detector + pose, one thread)\n", found ? "a body" : "nobody", ms);
    Check(found, "the recorded person is found");
    if (found)
    {
        using namespace pose_point;
        for (uint32_t i : {shoulder_left, shoulder_right, hip_left, hip_right})
            Check(l[i].score > 0.5f && l[i].has_world, "torso point " + std::to_string(i) + " confident with a world point");
        const float span = std::fabs(l[shoulder_left].x - l[shoulder_right].x);
        const float hands = std::fabs(l[wrist_left].x - l[wrist_right].x);
        std::printf("  shoulders %.0f px apart, wrists %.0f px apart; shoulder y %.0f / %.0f, wrist y %.0f / %.0f\n", span, hands,
                    l[shoulder_left].y, l[shoulder_right].y, l[wrist_left].y, l[wrist_right].y);
        Check(hands > 2.5f * span, "arms out: the wrists far wider apart than the shoulders");
        Check(std::fabs(l[wrist_left].y - l[shoulder_left].y) < 1.2f * span && std::fabs(l[wrist_right].y - l[shoulder_right].y) < 1.2f * span,
              "arms out: the wrists about at shoulder height");
        Check(l[hip_left].y > l[shoulder_left].y && l[knee_left].y > l[hip_left].y && l[ankle_left].y > l[knee_left].y,
              "upright: shoulders, hips, knees, ankles top to bottom");
        Joints j{};
        Check(PoseToJoints(l, person.width, person.height, j), "the found body becomes a skeleton");
        Check(j[joint::head].y > j[joint::hip_center].y && std::fabs(j[joint::hand_left].x - j[joint::hand_right].x) > 0.8f,
              "skeleton: head above hips, hands over 80 cm apart (" + F(std::fabs(j[joint::hand_left].x - j[joint::hand_right].x)) + ")");
        // the same person in the mirrored picture (no crop carried over: a fresh estimator)
        auto est2 = PoseEstimator::Open(why);
        PoseLandmarks lm{};
        Check(est2 && est2->Estimate(Mirrored(person), lm), "the mirrored picture's person is found too");
        Check(Near(lm[shoulder_left].x, float(person.width) - l[shoulder_left].x, 0.25f * span) ||
                  Near(lm[shoulder_right].x, float(person.width) - l[shoulder_left].x, 0.25f * span),
              "mirrored: the shoulder found where the mirror puts it");
    }
    // an empty picture (sky-grey): nobody
    PoseImage empty;
    empty.width = 384, empty.height = 216, empty.number = 9;
    empty.bgra.assign(size_t(384) * 216 * 4, 180);
    auto est3 = PoseEstimator::Open(why);
    Check(est3 && !est3->Estimate(empty, l), "an empty picture: nobody");
#else
    (void)person;
    std::printf("note: built without ONNX Runtime's headers: the model checks are skipped\n");
#endif
}

// ================================================================ 8. a camera player end to end
void EndToEnd(const PoseImage& person)
{
    // the real model when it's here, else one that always finds the T pose
    CameraPlayer::Options o;
    o.openCapture = [&](std::string&) -> std::unique_ptr<CameraCapture> { return std::make_unique<RecordedCamera>(person); };
    if (!s_modelHere) o.openEstimator = [](std::string&) -> std::unique_ptr<PoseEstimator> { return std::make_unique<FixedPose>(); };
    auto camera = StartCameraFor("webcam", o);
    Check(camera != nullptr, "body_input 'webcam': a camera player");
    for (int i = 0; i < 100 && camera->Latest().sequence == 0; i++) std::this_thread::sleep_for(std::chrono::milliseconds(30));
    Check(camera->GetState() == CameraPlayer::State::running, "camera player running: " + camera->Why());
    Check(camera->Latest().sequence > 0, "camera player: a body from the recorded pictures");
    Check(CameraGate::IsOn() && CameraGate::OnName() == "recorded picture (test)", "\"Camera on\" while it runs, with its name");

    for (auto& p : s_pads) p = {};
    s_pads[0].connected = s_pads[1].connected = true;
    MotionService service([](uint32_t port, Pad& out) {
        if (port >= 4 || !s_pads[port].connected) return false;
        out = s_pads[port];
        return true;
    });
    service.SetCamera(camera);
    RaMotionOut o1 = Out();
    for (int i = 0; i < 10; i++)
    {
        o1 = Out();
        service.Tick(Tick(RA_MOTION_MENU), o1);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    Check(service.CameraDriving() && o1.source == RA_BODY_CAMERA, "player 1's body is the camera's (RA_BODY_CAMERA)");
    const CameraBody cb = camera->Latest();
    Check(o1.players == 1 && Tracked(o1.frame) == 1 && Near(o1.frame.skeleton[0].joint[RA_JOINT_HEAD].y, cb.joints[joint::head].y, 0.05f),
          "the skeleton frame carries the camera's body");
    // a control touched: the pad takes over at once, the camera again 1.5 s later
    s_pads[0].buttons = 0x1000;
    RaMotionOut o2 = Out();
    service.Tick(Tick(RA_MOTION_MENU), o2);
    Check(!service.CameraDriving() && o2.source == RA_BODY_POSED, "a pad button: the posed body takes over");
    s_pads[0].buttons = 0;
    for (int i = 0; i < 50; i++) o2 = Out(), service.Tick(Tick(RA_MOTION_MENU), o2);
    Check(service.CameraDriving(), "1.5 s after the pad: the camera again");
    // the cap: a camera player and two pads, the game asking for 1, 2, 3, 4, 6, 100 players
    s_pads[2].connected = s_pads[3].connected = true;
    for (uint32_t asked : {1u, 2u, 3u, 4u, 6u, 100u})
    {
        RaMotionOut o3 = Out();
        service.Tick(Tick(RA_MOTION_RACE, asked), o3);
        Check(o3.players <= 2 && Tracked(o3.frame) <= 2, "two-skeleton cap with a camera player, " + std::to_string(asked) + " asked");
        if (asked >= 2) Check(o3.players == 2, "two players: two skeletons (" + std::to_string(asked) + " asked)");
    }
    // the off switch: the camera closes at once, the game goes on with the controls
    CameraGate::SetOffHandler([&] { service.SetCamera(nullptr), camera->Stop(); });
    CameraGate::TurnOff();
    Check(!CameraGate::IsOn() && camera->GetState() == CameraPlayer::State::stopped, "the off switch closes the camera at once");
    RaMotionOut o4 = Out();
    service.Tick(Tick(RA_MOTION_MENU), o4);
    Check(!service.CameraDriving() && o4.source == RA_BODY_POSED && o4.players == 1, "after the off switch: the controls");
    CameraGate::SetOffHandler(nullptr);
    camera.reset();

    // a camera that can't be opened: a reason, no "Camera on", the game unaffected
    CameraPlayer::Options none;
    none.openCapture = [](std::string& why) -> std::unique_ptr<CameraCapture> { return why = "no camera (test)", nullptr; };
    CameraPlayer failing(none);
    for (int i = 0; i < 100 && failing.GetState() == CameraPlayer::State::opening; i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    Check(failing.GetState() == CameraPlayer::State::failed && failing.Why() == "no camera (test)" && !CameraGate::IsOn(),
          "no camera: failed with the reason, no \"Camera on\"");
}
}  // namespace

int main()
{
    OffByDefault();   // (first: nothing camera-related may have run before it)
    Pictures();
    MediaPipe();
    Skeleton();
    Filters();
    Race();
    PoseImage person;
    const std::string file = std::string(RECOMP_CAMERA_TEST_DATA) + "/person_arms_out_cc0.ppm";
    Check(LoadPpm(file, person), "the recorded picture loads: " + file);
    Model(person);
    EndToEnd(person);
    std::printf("%d checks, %d failed\n", s_checks, s_failures);
    return s_failures ? 1 : 0;
}
