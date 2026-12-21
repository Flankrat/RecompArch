// SPDX-License-Identifier: GPL-3.0-or-later
// recomparch_motion_test, the real-Kinect half (batch 13): no sensor is needed. Made-up pictures
// stand in for a Kinect's: a person drawn into a v1 depth picture (motion_depth's capsules), the
// pose model's landmarks for that person (as the model would find them on the colour picture),
// a flat wall seen by a v2, and a made-up driver library behind kinect_driver.h. Checked: the
// depth conversions (halving, the depth-and-player format, a v2's depth as a virtual v1's), the
// skeleton built from the landmarks and the depth, the player cut, the tracker (a body comes,
// keeps its id, leaves after half a second), the library's smoothing, a sensor through the
// motion service (RA_BODY_SENSOR, its depth picture, never more than two tracked skeletons),
// and the off-by-default rule (no driver library loaded and no pose model opened unless a
// Kinect mode was chosen).
#include "family/family.h"
#include "motion/camera_gate.h"
#include "motion/motion_depth.h"
#include "motion/motion_service.h"
#include "motion/motion_slots.h"
#include "motion/pose_estimator.h"
#include "motion/sensor_depth.h"
#include "motion/sensor_kinect.h"
#include "motion/sensor_smooth.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace motion;
using namespace motion::sensor;

namespace
{
using CheckFn = void (*)(bool, const std::string&);
CheckFn Check = nullptr;
bool Near(float a, float b, float tol) { return std::fabs(a - b) <= tol; }

// ---- a person standing 2.5 m from the sensor, facing it (Kinect space: +x the player's right)
Joints Person(float dx = 0)
{
    Joints j{};
    const auto at = [&](uint32_t i, float x, float y, float z) { j[i] = {x + dx, y, z}; };
    at(joint::hip_center, 0, 0, 2.5f), at(joint::spine, 0, 0.25f, 2.5f), at(joint::shoulder_center, 0, 0.5f, 2.5f);
    at(joint::head, 0, 0.72f, 2.5f);
    for (int side = -1; side <= 1; side += 2)
    {
        const bool right = side > 0;
        const float s = float(side);
        at(right ? joint::shoulder_right : joint::shoulder_left, 0.18f * s, 0.45f, 2.5f);
        at(right ? joint::elbow_right : joint::elbow_left, 0.26f * s, 0.2f, 2.5f);
        at(right ? joint::wrist_right : joint::wrist_left, 0.30f * s, 0.0f, 2.45f);
        at(right ? joint::hand_right : joint::hand_left, 0.31f * s, -0.06f, 2.45f);
        at(right ? joint::hip_right : joint::hip_left, 0.10f * s, -0.05f, 2.5f);
        at(right ? joint::knee_right : joint::knee_left, 0.11f * s, -0.5f, 2.5f);
        at(right ? joint::ankle_right : joint::ankle_left, 0.11f * s, -0.9f, 2.5f);
        at(right ? joint::foot_right : joint::foot_left, 0.11f * s, -0.95f, 2.4f);
    }
    return j;
}

// Its v1 depth picture (millimetres), with a wall at 4 m behind
DepthMillimetres PersonDepth(const Joints& person)
{
    std::vector<uint16_t> px(size_t(kDepthWidth) * kDepthHeight);
    const Joints* list[1] = {&person};
    DrawDepth(px.data(), kDepthWidth, kDepthHeight, 0, 4000, list, 1);
    DepthMillimetres mm(px.size());
    for (size_t i = 0; i < px.size(); i++) mm[i] = uint16_t(px[i] >> 3);
    return mm;
}

// What the pose model would find on the (mirrored) colour picture: each point's colour pixel
// (the inverse of colour_to_depth_pixel), its hip-relative world point (x right, y down, z
// away), and the model's own naming, which in a mirrored picture swaps the sides.
PoseLandmarks PersonLandmarks(const Joints& j)
{
    PoseLandmarks l{};
    const Vec3 hc = (j[joint::hip_left] + j[joint::hip_right]) * 0.5f;
    const auto put = [&](uint32_t point, Vec3 p) {
        float dx = 0, dy = 0;
        ProjectToDepth(p, kDepthWidth, kDepthHeight, dx, dy);
        l[point].x = 320.0f + (dx - 160.0f - kV1ColourShiftX) * 531.15f / kV1DepthFocal;
        l[point].y = 240.0f + (dy - 120.0f - kV1ColourShiftY) * 531.15f / kV1DepthFocal;
        l[point].score = 0.9f;
        l[point].world = {p.x - hc.x, -(p.y - hc.y), p.z - hc.z};
        l[point].has_world = true;
    };
    using namespace pose_point;
    const Vec3 face = j[joint::head] + Vec3{0, 0, -0.08f};
    put(nose, face);
    put(eye_left, face + Vec3{0.03f, 0.03f, 0}), put(eye_right, face + Vec3{-0.03f, 0.03f, 0});
    put(ear_left, face + Vec3{0.07f, 0.02f, 0.05f}), put(ear_right, face + Vec3{-0.07f, 0.02f, 0.05f});
    // (the model's "left" is the player's right in a mirrored picture)
    put(shoulder_left, j[joint::shoulder_right]), put(shoulder_right, j[joint::shoulder_left]);
    put(elbow_left, j[joint::elbow_right]), put(elbow_right, j[joint::elbow_left]);
    put(wrist_left, j[joint::hand_right]), put(wrist_right, j[joint::hand_left]);
    put(hip_left, j[joint::hip_right]), put(hip_right, j[joint::hip_left]);
    put(knee_left, j[joint::knee_right]), put(knee_right, j[joint::knee_left]);
    put(ankle_left, j[joint::ankle_right]), put(ankle_right, j[joint::ankle_left]);
    return l;
}

class FixedEstimator final : public PoseEstimator
{
public:
    explicit FixedEstimator(PoseLandmarks l, bool* found) : m_l(l), m_found(found) {}
    bool Estimate(const PoseImage& image, PoseLandmarks& out) override
    {
        if (image.bgra.size() != size_t(image.width) * image.height * 4 || (m_found && !*m_found)) return false;
        out = m_l;
        return true;
    }
private:
    PoseLandmarks m_l;
    bool* m_found;
};

// ---- the depth formats
void TestDepthFormats()
{
    // halving: the nearest measured depth of each 2x2, 0 not measured; flip turns it round
    std::vector<uint16_t> big(640 * 480, 0);
    big[0] = 0, big[1] = 2100, big[640] = 2000, big[641] = 0;   // pixel (0,0): 2000 wins
    big[638] = 1500;                                             // pixel (319,0)
    DepthMillimetres half;
    depth_halve(big.data(), false, half);
    Check(half.size() == 320 * 240, "halve: 320x240");
    Check(half[0] == 2000, "halve: nearest of a 2x2 (" + std::to_string(half[0]) + ")");
    Check(half[319] == 1500, "halve: right edge");
    Check(half[1] == 0, "halve: nothing measured stays 0");
    depth_halve(big.data(), true, half);
    Check(half[319] == 2000 && half[0] == 1500, "halve: turned round");

    // the game's format: mm << 3 | player, depth capped at 8191
    DepthMillimetres d = {2500, 0, 9000};
    std::vector<uint8_t> idx = {1, 2, 0};
    std::vector<uint16_t> px;
    depth_and_player(d, idx, px);
    Check(px.size() == 3 && px[0] == uint16_t(2500 << 3 | 1) && px[1] == 2 && px[2] == uint16_t(8191 << 3),
          "depth-and-player pixels");
    Check(v1_depth_pixel(799, 1) == 0 && v1_depth_pixel(4001, 1) == 0 && v1_depth_pixel(2000, 2) == (2000 << 3 | 2),
          "v1 range 800..4000 mm");

    // a v2's depth as a virtual v1's: a flat wall 2 m away, a 30 cm square of player in the middle
    DepthCamera v2;
    v2.width = kV2DepthWidth, v2.height = kV2DepthHeight;
    v2.focal_x = v2.focal_y = kV2TypicalDepthFocal, v2.centre_x = 255.5f, v2.centre_y = 211.5f;
    DepthMillimetres wall(v2.pixels(), 2000);
    std::vector<float> points;
    depth_camera_points(wall, v2, points);
    Check(Near(points[3 * (212 * 512 + 256) + 2], 2.0f, 1e-4f), "v2 points: z from the depth");
    std::vector<uint8_t> body(v2.pixels(), kNoBody);
    for (size_t i = 0; i < v2.pixels(); i++)
        if (std::fabs(points[3 * i]) < 0.15f && std::fabs(points[3 * i + 1]) < 0.15f) body[i] = 0;
    std::vector<uint16_t> out;
    DepthView sensorView;   // at the v2, unstretched
    DepthStats st = v2_synthesize_depth(points.data(), body.data(), v2.pixels(), sensorView, out);
    Check(out.size() == 320 * 240, "v2 -> v1: 320x240");
    Check((out[120 * 320 + 160] >> 3) == 2000 && (out[120 * 320 + 160] & 7) == 1, "v2 -> v1: centre 2000 mm, player 1");
    Check((out[10 * 320 + 10] & 7) == 0 && (out[10 * 320 + 10] >> 3) == 2000, "v2 -> v1: wall, nobody");
    Check(st.valid == 320 * 240, "v2 -> v1 sensor view: every pixel seen (" + std::to_string(st.valid) + ")");
    Check(st.players > 0 && st.players < 2000, "v2 -> v1: the square's pixels (" + std::to_string(st.players) + ")");
    // the 30 cm square at 2 m through the v1 lens: about 0.3 * 285.63 / 2 = 43 pixels across
    float x0 = 0, y0 = 0;
    Check(v1_depth_project({0.15f, 0, 2.0f}, x0, y0) && Near(x0, 160 + 21.4f, 0.1f), "v1 projection");
    // the fit view: depth stretched by ~1.378, the whole v2 view inside the v1 picture
    DepthView fit;
    fit.z_scale = v2_fit_scale(kV2TypicalDepthFocal);
    Check(Near(fit.z_scale, 285.63f / (366.0f * 240.0f / 424.0f), 1e-4f), "fit scale");
    st = v2_synthesize_depth(points.data(), body.data(), v2.pixels(), fit, out);
    Check(Near(float(out[120 * 320 + 160] >> 3), 2000 * fit.z_scale, 2), "fit view: depth stretched");
    Check(st.filled > 0 || st.valid > 50000, "fit view: holes between agreeing neighbours filled");
    // nothing nearer than 0.8 m reaches the game
    DepthMillimetres near(v2.pixels(), 500);
    depth_camera_points(near, v2, points);
    st = v2_synthesize_depth(points.data(), nullptr, v2.pixels(), sensorView, out);
    Check(st.valid == 0, "v2 -> v1: too near is no value");
}

// ---- the skeleton from the pose and the depth, and the player's pixels
void TestDepthBody()
{
    const Joints truth = Person();
    const DepthMillimetres depth = PersonDepth(truth);
    const PoseLandmarks lm = PersonLandmarks(truth);
    SkeletonJoints j{};
    JointStates s{};
    DepthBodySettings model;
    model.places = JointPlaces::model;
    Check(depth_body_v1(lm, depth, model, j, s), "depth body: found");
    uint32_t own = 0;
    float worst = 0;
    for (const uint32_t k : {joint::shoulder_left, joint::shoulder_right, joint::elbow_left, joint::elbow_right, joint::hand_left,
                             joint::hand_right, joint::hip_left, joint::hip_right, joint::knee_left, joint::knee_right,
                             joint::ankle_left, joint::ankle_right})
    {
        own += s[k] == 2;
        const Vec3 t = truth[k];
        worst = std::max({worst, std::fabs(j[k][0] - t.x), std::fabs(j[k][1] - t.y), std::fabs(j[k][2] - t.z)});
    }
    Check(own >= 10, "depth body: joints at their own depth (" + std::to_string(own) + "/12)");
    Check(worst < 0.15f, "depth body: joints where the person is (worst " + std::to_string(worst) + " m)");
    Check(j[joint::hand_right][0] > 0.2f && j[joint::hand_left][0] < -0.2f, "depth body: the player's right hand is +x");
    Check(Near(j[joint::hip_center][2], 2.5f, 0.12f), "depth body: 2.5 m away");

    // the Kinect v1 runtime's joint places: hands past the wrists, the hip centre above the hips
    DepthBodySettings v1;
    Check(depth_body_v1(lm, depth, v1, j, s), "depth body (v1 places)");
    Check(j[joint::hand_right][1] < j[joint::wrist_right][1], "v1 places: hand below the wrist (arm down)");
    Check(j[joint::hip_center][1] > (j[joint::hip_left][1] + j[joint::hip_right][1]) / 2 - 0.01f, "v1 places: hip centre up");

    // without world points, or without a sure torso, no body
    PoseLandmarks bad = lm;
    bad[pose_point::hip_left].has_world = false;
    Check(!depth_body_v1(bad, depth, v1, j, s), "depth body: no world points, no body");
    bad = lm;
    bad[pose_point::shoulder_left].score = 0.1f;
    Check(!depth_body_v1(bad, depth, v1, j, s), "depth body: unsure torso, no body");
    Check(!depth_body_v1(lm, DepthMillimetres(10), v1, j, s), "depth body: wrong-sized depth");

    // the player's pixels: grown from the joints, never the wall behind
    Check(depth_body_v1(lm, depth, model, j, s), "depth body again");
    std::vector<uint8_t> idx;
    const uint32_t cut = cut_player(depth, DepthCamera{}, j, 1, {}, idx);
    uint32_t person = 0, wrongly = 0;
    for (size_t i = 0; i < depth.size(); i++)
    {
        person += depth[i] && depth[i] < 3500;
        wrongly += idx[i] && depth[i] >= 3500;
    }
    Check(cut > person / 2 && cut <= person, "player cut: most of the person (" + std::to_string(cut) + " of " + std::to_string(person) + ")");
    Check(wrongly == 0, "player cut: none of the wall");
    Check(cut_player(depth, DepthCamera{}, j, 7, {}, idx) == 0, "player cut: player 7 refused");
}

// ---- the library's skeleton filter
void TestSensorSmoothing()
{
    SmoothParameters p;
    SmoothJoint h;
    Check(SmoothJointStep(h, {1, 2, 3}, RA_NUI_TRACKED, p) == Vec3{1, 2, 3}, "smooth: first frame as measured");
    const Vec3 second = SmoothJointStep(h, {1.02f, 2, 3}, RA_NUI_TRACKED, p);
    Check(second.x > 1.0f && second.x < 1.03f, "smooth: second frame between");
    for (int i = 0; i < 30; i++) SmoothJointStep(h, {1.5f, 2, 3}, RA_NUI_TRACKED, p);
    Check(Near(SmoothJointStep(h, {1.5f, 2, 3}, RA_NUI_TRACKED, p).x, 1.5f, 0.01f), "smooth: settles on a still joint");
    Vec3 lead = SmoothJointStep(h, {2.5f, 2, 3}, RA_NUI_TRACKED, p);
    Check(std::fabs(lead.x - 2.5f) <= p.max_deviation_radius + 1e-4f, "smooth: never further than the deviation radius");
    BodySmoother bs;
    std::vector<Body> bodies(1);
    bodies[0].tracking_id = 5;
    bodies[0].joints.fill({0.5f, 0.5f, 2.0f});
    bodies[0].states.fill(RA_NUI_TRACKED);
    bs.Apply(bodies);
    Check(bodies[0].joints[3] == Vec3{0.5f, 0.5f, 2.0f}, "body smoother: a new body starts as measured");
}

// ---- a made-up v1 frame: the person's depth and a grey colour picture
struct V1Pictures
{
    DepthMillimetres depth;
    std::vector<uint8_t> colour = std::vector<uint8_t>(size_t(kColourWidth) * kColourHeight * 4, 128);
    RkFrame Frame(uint64_t depthNo, uint64_t colourNo) const
    {
        RkFrame f{};
        f.struct_size = sizeof(f);
        f.model = RK_MODEL_V1;
        f.depth_number = depthNo, f.colour_number = colourNo;
        f.depth_width = kDepthWidth, f.depth_height = kDepthHeight, f.depth_mm = depth.data();
        f.focal_x = f.focal_y = kV1DepthFocal, f.centre_x = 160, f.centre_y = 120;
        f.colour_width = kColourWidth, f.colour_height = kColourHeight, f.colour_bgra = colour.data();
        return f;
    }
};

void TestTracker()
{
    const Joints truth = Person();
    V1Pictures pic;
    pic.depth = PersonDepth(truth);
    bool found = true;
    FixedEstimator est(PersonLandmarks(truth), &found);
    Tracker t(RK_MODEL_V1);
    uint64_t now = 1000000;
    t.Step(pic.Frame(1, 0), &est, now);   // depth first: no colour yet, nobody
    Check(t.Bodies().empty() && t.DepthCount() == 1, "tracker: depth alone, nobody");
    Check((t.Depth()[120 * 320 + 160] >> 3) > 2000 && (t.Depth()[120 * 320 + 160] & 7) == 0, "tracker: the depth picture, nobody marked");
    t.Step(pic.Frame(1, 1), &est, now += 33000);
    Check(t.Bodies().size() == 1, "tracker: the pose makes a body");
    const uint32_t id = t.Bodies().empty() ? 0 : t.Bodies()[0].tracking_id;
    Check(id != 0, "tracker: a tracking id");
    t.Step(pic.Frame(2, 1), &est, now += 33000);
    uint32_t marked = 0;
    for (uint16_t v : t.Depth()) marked += (v & 7) == 1;
    Check(marked > 500, "tracker: the player marked in the next depth picture (" + std::to_string(marked) + ")");
    Check(t.CutPixels() == marked, "tracker: cut pixels counted");
    t.Step(pic.Frame(2, 2), &est, now += 33000);
    Check(!t.Bodies().empty() && t.Bodies()[0].tracking_id == id, "tracker: the same body keeps its id");
    // the model loses the person: the body stays half a second, then leaves
    found = false;
    for (int i = 3; i < 3 + 10; i++) t.Step(pic.Frame(i, i), &est, now += 33000);   // 0.33 s
    Check(t.Bodies().size() == 1, "tracker: kept through a short loss");
    for (int i = 13; i < 13 + 10; i++) t.Step(pic.Frame(i, i), &est, now += 33000);
    Check(t.Bodies().empty(), "tracker: gone after half a second");
    found = true;
    t.Step(pic.Frame(30, 30), &est, now += 33000);
    Check(t.Bodies().size() == 1 && t.Bodies()[0].tracking_id != id, "tracker: a body coming back gets a new id");
    // no pose model: depth, nobody
    Tracker none(RK_MODEL_V1);
    none.Step(pic.Frame(1, 1), nullptr, now);
    Check(none.Bodies().empty() && none.DepthCount() == 1, "tracker without a pose model: depth only");

    // a v2: a flat wall; its depth comes through the fit view; the body (none here) too
    DepthMillimetres wall(size_t(kV2DepthWidth) * kV2DepthHeight, 2500);
    std::vector<int32_t> map(wall.size(), -1);
    std::vector<uint8_t> colour(960 * 540 * 4, 100);
    RkFrame f{};
    f.struct_size = sizeof(f);
    f.model = RK_MODEL_V2;
    f.depth_number = f.colour_number = 1;
    f.depth_width = kV2DepthWidth, f.depth_height = kV2DepthHeight, f.depth_mm = wall.data();
    f.focal_x = f.focal_y = 366, f.centre_x = 255.5f, f.centre_y = 211.5f;
    f.colour_width = 960, f.colour_height = 540, f.colour_bgra = colour.data();
    f.colour_of_depth = map.data(), f.colour_full_width = 1920, f.colour_full_height = 1080;
    Tracker v2(RK_MODEL_V2);
    v2.Step(f, &est, now);   // (the estimator finds the person, but no colour pixel has a depth: no body)
    Check(v2.Bodies().empty(), "v2 tracker: no colour-to-depth map, no body");
    Check(Near(v2.View().z_scale, v2_fit_scale(366), 1e-5f), "v2 tracker: the fit view");
    Check(v2.Depth().size() == 320 * 240 && Near(float(v2.Depth()[120 * 320 + 160] >> 3), 2500 * v2.View().z_scale, 2),
          "v2 tracker: its depth as a virtual v1's");
}

// ---- a sensor through the motion service
class FakeSensor final : public BodySensor
{
public:
    std::vector<Body> bodies;
    uint64_t seenUs = 0;
    std::vector<uint16_t> depth = std::vector<uint16_t>(320 * 240, uint16_t(3000 << 3));
    bool Bodies(std::vector<Body>& out, uint64_t& us) override
    {
        out = bodies, us = seenUs;
        return true;
    }
    bool Depth(std::vector<uint16_t>& out) override
    {
        out = depth;
        return true;
    }
    const char* Model() const override { return "Kinect test"; }
};

RaMotionTick SensorTick(RaMotionScene scene)
{
    RaMotionTick t{};
    t.struct_size = sizeof(t);
    t.scene = scene;
    t.players = 2;
    t.seconds = 1.0f / 30.0f;
    return t;
}
RaMotionOut SensorOut()
{
    RaMotionOut o{};
    o.struct_size = sizeof(o);
    return o;
}

void TestServiceWithSensor()
{
    MotionService s([](uint32_t, Pad& p) {
        p = Pad{};
        p.connected = true;
        p.buttons = button::a;   // (a held A would crouch a posed body: the sensor's bodies must win)
        return true;
    });
    auto fake = std::make_shared<FakeSensor>();
    // four bodies, one id twice: never more than two tracked (K4)
    for (uint32_t id : {11u, 12u, 12u, 13u, 14u})
    {
        Body b;
        b.tracking_id = id;
        b.joints = Person(0.3f * float(id - 12));
        b.states.fill(RA_NUI_TRACKED);
        b.position = b.joints[joint::hip_center];
        fake->bodies.push_back(b);
    }
    fake->seenUs = SensorNowUs();
    s.SetSensor(fake);
    Check(s.HasSensor(), "service: has the sensor");
    RaMotionOut o = SensorOut();
    Check(s.Tick(SensorTick(RA_MOTION_RACE), o) == RA_OK, "service with a sensor: tick");
    Check(o.source == RA_BODY_SENSOR, "service: the frame says RA_BODY_SENSOR");
    Check(o.players == 2 && CountTracked(o.frame) == 2, "service: four sensor bodies, two tracked");
    Check(o.frame.skeleton[0].tracking_id == 11 && o.frame.skeleton[1].tracking_id == 12, "service: the first two keep slots 1, 2");
    Check(!o.race[0].crouch && !o.race[1].crouch, "service: nothing answered from the pad");
    // the slots hold while the bodies stay; a third takes a freed slot
    fake->bodies.erase(fake->bodies.begin());   // 11 leaves
    fake->seenUs = SensorNowUs();
    o = SensorOut();
    s.Tick(SensorTick(RA_MOTION_RACE), o);
    Check(o.players == 2 && CountTracked(o.frame) == 2, "service: still two");
    bool twelve = false;
    for (const auto& sk : o.frame.skeleton) twelve |= sk.tracking_state == RA_NUI_TRACKED && sk.tracking_id == 12;
    Check(twelve, "service: body 12 still tracked");
    // its depth picture, at the sizes the game asks for
    std::vector<uint16_t> px(640 * 480);
    RaMotionDepth d{};
    d.struct_size = sizeof(d);
    d.width = 640, d.height = 480, d.pixels = px.data();
    Check(s.Depth(d) == RA_OK && (px[240 * 640 + 320] >> 3) == 3000, "service: the sensor's depth picture (640x480)");
    d.width = 100, d.height = 100;
    Check(s.Depth(d) == RA_ERR_ARGS, "service: a size the sensor hasn't, refused");
    RaBodyFrame bf{};
    bf.struct_size = sizeof(bf);
    Check(s.BodyFrame(bf) == RA_OK && bf.source == RA_BODY_SENSOR, "service: body() says RA_BODY_SENSOR");
    // bodies the sensor last saw over half a second ago are gone
    fake->seenUs = SensorNowUs() - 600000;
    o = SensorOut();
    s.Tick(SensorTick(RA_MOTION_RACE), o);
    Check(o.players == 0 && CountTracked(o.frame) == 0, "service: stale sensor bodies dropped");
    // the sensor off: the posed body again
    s.SetSensor(nullptr);
    o = SensorOut();
    s.Tick(SensorTick(RA_MOTION_RACE), o);
    Check(o.source == RA_BODY_POSED && o.players >= 1, "service: sensor off, posed bodies again");
}

// ---- a made-up driver library behind kinect_driver.h
struct FakeDevice
{
    V1Pictures pic;
    uint64_t number = 0;
    int stopAfter = -1;   // frames until it "is unplugged" (-1 never)
};
int s_opened = 0, s_closed = 0, s_stopAfterNext = -1;
void* FakeOpen(uint32_t model, char* why, uint32_t size)
{
    if (model != RK_MODEL_V1)
    {
        std::snprintf(why, size, "no-sensor (test)");
        return nullptr;
    }
    s_opened++;
    auto* d = new FakeDevice;
    d->stopAfter = s_stopAfterNext;
    d->pic.depth = PersonDepth(Person());
    return d;
}
int FakeNext(void* dev, uint32_t, RkFrame* out)
{
    auto* d = static_cast<FakeDevice*>(dev);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    if (d->stopAfter == 0) return -1;
    if (d->stopAfter > 0) d->stopAfter--;
    d->number++;
    *out = d->pic.Frame(d->number, d->number);
    return 1;
}
void FakeClose(void* dev)
{
    s_closed++;
    delete static_cast<FakeDevice*>(dev);
}
const RkDriver kFake = {sizeof(RkDriver), RK_DRIVER_ABI, "test", FakeOpen, FakeNext, FakeClose};

void TestDriverAndOffByDefault()
{
    // Off by default: the setting's values; and a motion service ticking with Controller (no
    // SetSensor, as the host does for that setting) loads no driver and opens no pose model.
    Check(KinectModelForSetting("controller") == 0 && KinectModelForSetting("") == 0 && KinectModelForSetting("Kinect") == 0 &&
              KinectModelForSetting("webcam") == 0,
          "setting: controller, webcam, empty and unknown values are no sensor");
    Check(KinectModelForSetting("kinect1") == RK_MODEL_V1 && KinectModelForSetting("kinect2") == RK_MODEL_V2,
          "setting: the two Kinect values");
    const uint32_t loadsBefore = KinectSensor::DriverLoads(), posesBefore = PoseEstimator::OpenCalls();
    const uint32_t gateBefore = CameraGate::TotalCount();
    {
        MotionService s([](uint32_t, Pad&) { return false; });
        for (int i = 0; i < 60; i++)
        {
            RaMotionOut o = SensorOut();
            s.Tick(SensorTick(i % 2 ? RA_MOTION_RACE : RA_MOTION_MENU), o);
            Check(o.source == RA_BODY_POSED, "controller mode: posed bodies only");
        }
    }
    Check(KinectSensor::DriverLoads() == loadsBefore, "controller mode: no driver library loaded");
    Check(PoseEstimator::OpenCalls() == posesBefore, "controller mode: no pose model opened");
    Check(CameraGate::TotalCount() == gateBefore && !CameraGate::IsOn(), "controller mode: no camera step, camera not on");

    // A Kinect v1 through the made-up driver and a pose model that finds the person
    KinectSensor::SetDriverLoaderForTest([](std::string&) { return &kFake; });
    PoseEstimator::SetFactoryForTest([](std::string&) -> std::unique_ptr<PoseEstimator> {
        return std::make_unique<FixedEstimator>(PersonLandmarks(Person()), nullptr);
    });
    std::string reason;
    Check(!KinectSensor::Open(RK_MODEL_V2, reason) && reason.rfind("no-sensor", 0) == 0, "driver: a missing sensor's reason");
    Check(!KinectSensor::Open(7, reason) && reason == "unknown-model", "driver: an unknown model");
    {
        std::shared_ptr<KinectSensor> k(KinectSensor::Open(RK_MODEL_V1, reason).release());
        Check(k && k->HasPose() && std::string(k->Model()) == "Kinect v1", "driver: the sensor opened with a pose model");
        std::vector<Body> bodies;
        uint64_t seen = 0;
        bool got = false;
        for (int i = 0; i < 200 && !got; i++)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            got = k && k->Bodies(bodies, seen) && !bodies.empty();
        }
        Check(got && bodies.size() == 1, "driver: the worker makes the body");
        std::vector<uint16_t> depth;
        Check(k && k->Depth(depth) && depth.size() == 320 * 240, "driver: the worker makes the depth picture");
        MotionService s([](uint32_t, Pad&) { return false; });
        s.SetSensor(k);
        RaMotionOut o = SensorOut();
        s.Tick(SensorTick(RA_MOTION_MENU), o);
        Check(o.source == RA_BODY_SENSOR && o.players == 1, "driver -> service: one real player");
        Check(o.frame.skeleton[0].joint_state[joint::hand_right] >= 1, "driver -> service: joints with states");
        s.SetSensor(nullptr);
    }
    Check(s_opened == 1 && s_closed == 1, "driver: closed when the last user let go");
    // a sensor that stops by itself (unplugged) says so
    s_stopAfterNext = 3;
    {
        std::shared_ptr<KinectSensor> k(KinectSensor::Open(RK_MODEL_V1, reason).release());
        Check(k != nullptr, "driver: opened again");
        bool failed = false;
        for (int i = 0; i < 400 && k && !failed; i++)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            failed = !k->Failure().empty();
        }
        Check(failed, "driver: an unplugged sensor is reported");
    }
    s_stopAfterNext = -1;
    Check(s_closed == 2, "driver: closed again");
    // no pose model: the sensor still opens, with the reason
    PoseEstimator::SetFactoryForTest([](std::string& w) -> std::unique_ptr<PoseEstimator> {
        w = "no-pose-model (test)";
        return nullptr;
    });
    {
        std::unique_ptr<KinectSensor> k = KinectSensor::Open(RK_MODEL_V1, reason);
        Check(k && !k->HasPose() && reason.rfind("no-pose-model", 0) == 0, "driver: no pose model, depth only, said why");
    }
    KinectSensor::SetDriverLoaderForTest(nullptr);
    PoseEstimator::SetFactoryForTest(nullptr);
}

// ---- the real driver library of this build, when it sits beside the test program: it loads
// and is of this version (no device is opened)
void TestRealDriverLibrary(const char* argv0)
{
    std::error_code ec;
    const auto exe = std::filesystem::absolute(argv0, ec);
    const auto file = exe.parent_path() / KinectSensor::DriverFileName();
    if (ec || !std::filesystem::exists(file))
    {
        std::printf("(no %s beside the test program: its load check skipped)\n", KinectSensor::DriverFileName());
        return;
    }
    std::string why;
    Check(KinectSensor::DriverAvailable(why), std::string("the driver library loads (") + why + ")");
}
}  // namespace

void TestSensors(CheckFn check, const char* argv0)
{
    Check = check;
    TestDepthFormats();
    TestDepthBody();
    TestSensorSmoothing();
    TestTracker();
    TestServiceWithSensor();
    TestDriverAndOffByDefault();
    TestRealDriverLibrary(argv0);
}
