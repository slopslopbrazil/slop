// Ragdolls: a body that falls over, is thrown, lies and gets back up, simulated in the plane of its sprite.
//
// The view looks across the floor, so a body's sprite is the plane it falls in: down the sprite is down to the floor
// (the feet' line), across it is east-west. A ragdoll is a skeleton of 15 points (Verlet integration) joined by bones
// of fixed length, with joint limits, gravity, and the floor under the feet. Each body part (/obj/limb) is drawn by
// the bone it hangs from: its transform is that bone's turn and move from where it stands at rest, written to the limb
// only when it changes by a pixel or a few degrees. The blood grid is told the same poses, so blood runs downhill on
// each limb and shots land where the limb is drawn.
//
// It is an active ragdoll in the manner of GMod's Artagdoll: while somebody is home in the body, its muscles act.
//   Limp     out cold or dead: no muscle at all; a corpse settles and then stops dead (sleeps) until struck again.
//   Dying    dead while conscious: it writhes, weaker each moment, then goes limp.
//   Downed   knocked down, alive: while still high and upright it stumbles (fights to stay up, arms out, and gives
//            way over a second or so); on the floor it writhes (knees drawn up, arms moving), and a hand finds the
//            latest wound and holds it. A body that crawls reaches out with its arms, one then the other.
//   GetUp    the muscles pull the skeleton back to standing; DM then hands the body back to its normal animation.
// How hard the muscles work is DM's `strength` (0..1: how conscious and how hurt).
//
// A body drifting sideways as it falls (lying, it is longer than it is tall) takes its mob with it: when its pelvis is
// more than a pixel off the sprite's middle, DM is asked to move the mob (rag_drift), and the skeleton is moved back by
// however far the mob really went, so a wall stops the body and the body stays over its mob.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

#include "liquid.h"

namespace sim {
namespace ragdoll {
namespace {

// The skeleton's points, at rest (sprite px, y up), measured from icons/body.dmi.
enum Point { Pelvis, Neck, HeadTop, RSh, REl, RHa, LSh, LEl, LHa, RHip, RKn, RAn, LHip, LKn, LAn, kPoints };
struct Vec {
    float x, y;
};
const Vec kRest[kPoints] = {{15.5f, 10}, {15.5f, 21.5f}, {15.5f, 28.5f},  // pelvis, neck, top of the head
                            {9, 20.5f}, {8.5f, 13}, {8.5f, 10},           // right shoulder, elbow, hand
                            {22, 20.5f}, {21.5f, 13}, {21.5f, 10},        // left
                            {13, 10.5f}, {12.5f, 6.5f}, {12.5f, 2},       // right hip, knee, ankle
                            {18, 10.5f}, {17.5f, 6.5f}, {17.5f, 2}};      // left
// How far above the floor each point stays (its flesh: the head is round, the foot under the ankle 2 px).
const float kFloor[kPoints] = {2, 3, 3.5f, 1, 1.5f, 1.2f, 1, 1.5f, 1.2f, 4, 1.5f, 2, 4, 1.5f, 2};
// Mass: the torso is heavy, the hands and feet light.
const float kMass[kPoints] = {6, 5, 3, 3, 1.4f, 0.8f, 3, 1.4f, 0.8f, 3, 2, 1, 3, 2, 1};

// Bones: from a to b, turning relative to a parent bone within limits (degrees from the rest angle).
enum Bone { Torso, Head, RUpper, RFore, LUpper, LFore, RThigh, RShin, LThigh, LShin, kBones };
struct BoneDef {
    Point a, b;
    int parent;
    float lo, hi;
};
const BoneDef kBone[kBones] = {
    {Pelvis, Neck, -1, 0, 0},
    {Neck, HeadTop, Torso, -40, 40},
    {RSh, REl, Torso, -170, 170},
    {REl, RHa, RUpper, -140, 140},
    {LSh, LEl, Torso, -170, 170},
    {LEl, LHa, LUpper, -140, 140},
    {RHip, RKn, Torso, -115, 115},
    {RKn, RAn, RThigh, -125, 125},
    {LHip, LKn, Torso, -115, 115},
    {LKn, LAn, LThigh, -125, 125},
};
// The torso is one rigid piece: every pair of these points keeps its distance.
const Point kTorso[] = {Pelvis, Neck, RSh, LSh, RHip, LHip};

// Which bone draws each body part (icons/body.dmi states, and the hair and glasses on the head).
struct PartBone {
    const char* name;
    Bone bone;
};
const PartBone kParts[] = {{"chest", Torso}, {"groin", Torso},  {"head", Head},     {"hair", Head},
                           {"glasses", Head}, {"r_arm", RUpper}, {"r_hand", RFore}, {"l_arm", LUpper},
                           {"l_hand", LFore}, {"r_leg", RThigh}, {"r_calf", RShin}, {"r_foot", RShin},
                           {"l_leg", LThigh}, {"l_calf", LShin}, {"l_foot", LShin}};
constexpr int kPartCount = sizeof kParts / sizeof kParts[0];
// The point a part's loss takes with it (a severed forearm takes the hand point): -1 if none.
Point lostPoint(Bone b) {
    switch (b) {
        case Head: return HeadTop;
        case RUpper: return REl;
        case RFore: return RHa;
        case LUpper: return LEl;
        case LFore: return LHa;
        case RThigh: return RKn;
        case RShin: return RAn;
        case LThigh: return LKn;
        case LShin: return LAn;
        default: return kPoints;
    }
}

constexpr float kFps = 60;
constexpr int kSub = 4;                       // substeps a tick
constexpr float kDt = 1.f / (kFps * kSub);    // seconds a substep
constexpr float kGravity = 230;               // px/s^2 (the body is 29 px: about 1.75 m)
constexpr int kIterations = 6;                // constraint passes a substep
constexpr float kMuscleSpeed = 0.35f;          // the share of what the muscles move that becomes speed (enough to lift a limb)
constexpr float kMaxStep = 2.5f;              // px a substep (600 px/s): the fastest any point moves
constexpr int kMaxDrift = 4;                  // px a tick the body may take its mob along

enum Mode { Limp = 0, Downed = 1, Dying = 2, GetUp = 3 };

struct Rag {
    CByondValue mob;
    u4c id;
    Vec p[kPoints], q[kPoints];  // now, and a substep ago (Verlet)
    float len[kBones];
    float torsoLen[6][6];
    bool point[kPoints];         // still on the body
    bool part[kPartCount];       // still on the body (its limb is still in the mob's limbs)
    CByondValue limb[kPartCount];
    float shown[kPartCount][6];  // the transform last written to each limb
    bool written[kPartCount] = {};
    Mode mode = Limp;
    float strength = 0;
    int age = 0;                 // ticks as a ragdoll
    int modeAge = 0;             // ticks in this mode
    int dying = 0;               // Dying: ticks it writhes for
    int still = 0;               // ticks with nearly no motion
    bool asleep = false;
    int crawl = 0;               // -1 west, 1 east, 0 none
    int crawlPhase = 0;
    bool woundSet = false;       // a hand holds this wound: a sprite point at rest, on this bone
    Bone woundBone = Torso;
    Vec woundAt{};
    Point grabHand = RHa;
    float noise[kBones] = {}, noiseTarget[kBones] = {};
    int noiseNext = 0;
    int lastPush = 0;            // age at the last push or blow: a body lying on the floor slides only just after one
    std::mt19937 rng;
};
std::unordered_map<u4c, Rag*> rags;
u4c procPose = 0, procDrift = 0;
int bloodPart[kPartCount];  // each part's index in the blood grid's part list (-1: not skin)

float unit(std::mt19937& r) { return std::uniform_real_distribution<float>(0, 1)(r); }
float angleOf(Vec a, Vec b) { return std::atan2(b.y - a.y, b.x - a.x); }
float wrap(float a) {
    while (a > 3.14159265f) a -= 6.2831853f;
    while (a < -3.14159265f) a += 6.2831853f;
    return a;
}
constexpr float kRad = 3.14159265f / 180;

// A bone's angle now relative to its parent's, less the same at rest (radians).
float relAngle(const Rag& r, int k) {
    const BoneDef& d = kBone[k];
    float now = angleOf(r.p[d.a], r.p[d.b]), rest = angleOf(kRest[d.a], kRest[d.b]);
    if (d.parent < 0) return wrap(now - rest);
    const BoneDef& pd = kBone[d.parent];
    float pNow = angleOf(r.p[pd.a], r.p[pd.b]), pRest = angleOf(kRest[pd.a], kRest[pd.b]);
    return wrap((now - pNow) - (rest - pRest));
}

// Turns point b of a bone about point a by `by` radians.
void turnEnd(Rag& r, int k, float by) {
    const BoneDef& d = kBone[k];
    if (!r.point[d.b]) return;
    Vec a = r.p[d.a], &b = r.p[d.b];
    float c = std::cos(by), s = std::sin(by), x = b.x - a.x, y = b.y - a.y;
    b = {a.x + c * x - s * y, a.y + s * x + c * y};
}

void keepDistance(Rag& r, Point i, Point j, float rest, float stiff = 1) {
    if (!r.point[i] || !r.point[j]) return;
    Vec &a = r.p[i], &b = r.p[j];
    float dx = b.x - a.x, dy = b.y - a.y, d = std::sqrt(dx * dx + dy * dy);
    if (d < 1e-5f) return;
    float wa = 1 / kMass[i], wb = 1 / kMass[j], k = (d - rest) / d / (wa + wb) * stiff;
    a.x += dx * k * wa, a.y += dy * k * wa;
    b.x -= dx * k * wb, b.y -= dy * k * wb;
}

// The torso's lean from upright (radians, anticlockwise).
float lean(const Rag& r) { return wrap(angleOf(r.p[Pelvis], r.p[Neck]) - 1.5707963f); }

// Muscles: where each bone wants to be (relative angle, radians) and how hard it pulls there (0..1 a substep).
struct Drive {
    float target[kBones] = {};
    float pull[kBones] = {};
    float upright = 0;  // pull of the torso toward upright, about the pelvis
};

void slowNoise(Rag& r, float range) {
    if (--r.noiseNext <= 0) {
        for (int k = 0; k < kBones; k++) r.noiseTarget[k] = (unit(r.rng) * 2 - 1) * range;
        r.noiseNext = 20 + int(unit(r.rng) * 40);
    }
    for (int k = 0; k < kBones; k++) r.noise[k] += (r.noiseTarget[k] - r.noise[k]) * 0.04f;
}

Drive behave(Rag& r) {
    Drive d;
    float s = r.strength;
    float onFloor = r.p[Pelvis].y < 6.5f && std::abs(lean(r)) > 0.9f ? 1.f : 0.f;
    if (r.mode == Dying) {
        // Dying: the writhe, fading out.
        s *= std::max(0.f, 1 - float(r.modeAge) / std::max(1, r.dying));
        slowNoise(r, 1.4f);
        for (int k = 1; k < kBones; k++) d.target[k] = r.noise[k], d.pull[k] = 0.05f * s;
        return d;
    }
    if (r.mode == GetUp) return d;  // getUp() pulls the points straight to standing
    if (r.mode != Downed || s <= 0) return d;
    float side = lean(r) >= 0 ? 1.f : -1.f;  // which way it is falling: 1 west (anticlockwise), -1 east
    if (!onFloor && r.modeAge < 75 && r.p[Pelvis].y > 5) {
        // Stumbling: it fights to stay up and gives way over a second or so; the arms go out, the legs try to step.
        float give = 1 - float(r.modeAge) / 75;
        d.upright = 0.02f * s * give;
        float flail = std::sin(r.age * 0.35f) * 0.6f;
        d.target[RUpper] = (-1.2f + flail) * 1, d.pull[RUpper] = 0.08f * s;
        d.target[LUpper] = (1.2f + flail), d.pull[LUpper] = 0.08f * s;
        d.target[RFore] = -0.5f, d.pull[RFore] = 0.05f * s;
        d.target[LFore] = 0.5f, d.pull[LFore] = 0.05f * s;
        d.target[RThigh] = side * 0.4f + std::sin(r.age * 0.3f) * 0.5f, d.pull[RThigh] = 0.06f * s * give;
        d.target[LThigh] = side * 0.4f - std::sin(r.age * 0.3f) * 0.5f, d.pull[LThigh] = 0.06f * s * give;
        d.target[Head] = -lean(r) * 0.6f, d.pull[Head] = 0.08f * s;
        return d;
    }
    // On the floor: writhing. The knees come up and go down, the arms move, the head lifts a little.
    slowNoise(r, 1.0f);
    float curl = 0.6f + 0.4f * std::sin(r.age * 0.02f);
    d.target[RThigh] = side * curl * 1.2f + r.noise[RThigh] * 0.5f, d.pull[RThigh] = 0.03f * s;
    d.target[LThigh] = side * curl * 1.0f + r.noise[LThigh] * 0.5f, d.pull[LThigh] = 0.03f * s;
    d.target[RShin] = -side * curl * 1.4f, d.pull[RShin] = 0.03f * s;
    d.target[LShin] = -side * curl * 1.2f, d.pull[LShin] = 0.03f * s;
    d.target[RUpper] = r.noise[RUpper] * 1.5f, d.pull[RUpper] = 0.025f * s;
    d.target[LUpper] = r.noise[LUpper] * 1.5f, d.pull[LUpper] = 0.025f * s;
    d.target[RFore] = r.noise[RFore], d.pull[RFore] = 0.02f * s;
    d.target[LFore] = r.noise[LFore], d.pull[LFore] = 0.02f * s;
    d.target[Head] = -side * 0.35f + r.noise[Head] * 0.3f, d.pull[Head] = 0.04f * s;
    return d;
}

// Where a sprite point at rest on bone k is now.
Vec onBone(const Rag& r, int k, Vec rest) {
    const BoneDef& d = kBone[k];
    float th = angleOf(r.p[d.a], r.p[d.b]) - angleOf(kRest[d.a], kRest[d.b]);
    float c = std::cos(th), s = std::sin(th), x = rest.x - kRest[d.a].x, y = rest.y - kRest[d.a].y;
    return {r.p[d.a].x + c * x - s * y, r.p[d.a].y + s * x + c * y};
}

// Hands that act on their own: one holds the wound; crawling, both reach along the floor in turn.
void handWork(Rag& r) {
    if (r.mode != Downed || r.strength <= 0) return;
    float s = r.strength;
    if (r.crawl) {
        int phase = (r.crawlPhase / 30) % 2;
        Point reach = phase ? RHa : LHa, pull = phase ? LHa : RHa;
        Point reachSh = phase ? RSh : LSh, pullSh = phase ? LSh : RSh;
        float t = (r.crawlPhase % 30) / 30.f;
        if (r.point[reach]) {
            Vec sh = r.p[reachSh], goal = {sh.x + r.crawl * 13 * (0.3f + t), kFloor[reach] + 1 + std::sin(t * 3.14159f) * 4};
            Vec& h = r.p[reach];
            h.x += (goal.x - h.x) * 0.2f * s, h.y += (goal.y - h.y) * 0.2f * s;
        }
        if (r.point[pull]) {
            Vec sh = r.p[pullSh], goal = {sh.x + r.crawl * 10 * (1 - t), kFloor[pull]};
            Vec& h = r.p[pull];
            h.x += (goal.x - h.x) * 0.15f * s, h.y += (goal.y - h.y) * 0.15f * s;
        }
        return;
    }
    if (r.woundSet && r.point[r.grabHand]) {
        Vec goal = onBone(r, r.woundBone, r.woundAt);
        Vec& h = r.p[r.grabHand];
        h.x += (goal.x - h.x) * 0.12f * s, h.y += (goal.y - h.y) * 0.12f * s;
    }
}

// Getting up: every point is drawn to where it stands, over the get-up's course, the pelvis first.
void getUp(Rag& r) {
    float t = std::min(1.f, r.modeAge / 40.f);
    float k = 0.02f + 0.25f * t * t;
    float ox = r.p[Pelvis].x - kRest[Pelvis].x;  // stand where the pelvis is
    for (int i = 0; i < kPoints; i++) {
        if (!r.point[i]) continue;
        Vec goal = {kRest[i].x + ox, kRest[i].y};
        r.p[i].x += (goal.x - r.p[i].x) * k, r.p[i].y += (goal.y - r.p[i].y) * k;
        r.q[i] = r.p[i];  // no momentum: it is lifting itself, not being thrown
    }
}

void muscles(Rag& r, const Drive& d);
void constraints(Rag& r);

void substep(Rag& r, const Drive& d) {
    const bool lifting = r.mode == GetUp;
    // A limp body lying on the floor loses its motion quickly: a corpse comes to rest instead of rocking.
    const float keep = r.mode == Limp && r.p[Pelvis].y < 6 ? 0.985f : 0.998f;
    for (int i = 0; i < kPoints; i++) {
        if (!r.point[i]) continue;
        Vec& p = r.p[i];
        Vec v = {(p.x - r.q[i].x) * keep, (p.y - r.q[i].y) * keep};
        float sp = std::hypot(v.x, v.y);
        if (sp > kMaxStep) v.x *= kMaxStep / sp, v.y *= kMaxStep / sp;  // nothing on a body moves faster than this
        r.q[i] = p;
        p.x += v.x, p.y += v.y - (lifting ? 0 : kGravity * kDt * kDt);
    }
    // Balance first (stumbling): the feet push the body upright. That is a real push on the body, kept as it is.
    if (d.upright > 0) {
        Vec was[kPoints];
        std::memcpy(was, r.p, sizeof was);
        float by = -lean(r) * d.upright;
        float c = std::cos(by), s = std::sin(by);
        Vec o = r.p[Pelvis];
        for (Point i : kTorso) {
            if (i == Pelvis) continue;
            float x = r.p[i].x - o.x, y = r.p[i].y - o.y;
            r.p[i] = {o.x + c * x - s * y, o.y + s * x + c * y};
        }
        for (Point i : kTorso)
            r.q[i].x += (r.p[i].x - was[i].x) * (1 - kMuscleSpeed), r.q[i].y += (r.p[i].y - was[i].y) * (1 - kMuscleSpeed);
    }
    // The other muscles pose the body without moving it. The body's middle (by mass) stays where it was, and of what
    // they move only a share becomes speed (enough to hold a limb up against gravity, not to throw it), with neither
    // a net push nor a net turn in it: on its own, a body writhing on the floor neither swims across it nor rolls.
    Vec before[kPoints];
    std::memcpy(before, r.p, sizeof before);
    muscles(r, d);
    if (!lifting) handWork(r);
    if (lifting) {
        constraints(r);
        return;
    }
    float mx = 0, my = 0, mass = 0, cx = 0, cy = 0;
    for (int i = 0; i < kPoints; i++)
        if (r.point[i]) {
            mx += (r.p[i].x - before[i].x) * kMass[i], my += (r.p[i].y - before[i].y) * kMass[i], mass += kMass[i];
            cx += before[i].x * kMass[i], cy += before[i].y * kMass[i];
        }
    if (mass <= 0) return;
    mx /= mass, my /= mass, cx /= mass, cy /= mass;
    float spin = 0, inertia = 0;  // the turn the muscles' speed would give the whole body, about its middle
    Vec gain[kPoints];
    for (int i = 0; i < kPoints; i++) {
        if (!r.point[i]) continue;
        r.p[i].x -= mx, r.p[i].y -= my;
        Vec moved = {r.p[i].x - before[i].x, r.p[i].y - before[i].y};
        r.q[i].x += moved.x * (1 - kMuscleSpeed), r.q[i].y += moved.y * (1 - kMuscleSpeed);
        gain[i] = {moved.x * kMuscleSpeed, moved.y * kMuscleSpeed};
        float rx = r.p[i].x - cx, ry = r.p[i].y - cy;
        spin += kMass[i] * (rx * gain[i].y - ry * gain[i].x);
        inertia += kMass[i] * (rx * rx + ry * ry);
    }
    if (inertia > 1e-4f) {
        float w = spin / inertia;
        for (int i = 0; i < kPoints; i++) {
            if (!r.point[i]) continue;
            float rx = r.p[i].x - cx, ry = r.p[i].y - cy;
            r.q[i].x += -w * ry, r.q[i].y += w * rx;  // takes the turn (w x r) back out of its speed
        }
    }
    constraints(r);
}

void muscles(Rag& r, const Drive& d) {
    for (int k = 1; k < kBones; k++)
        if (d.pull[k] > 0) turnEnd(r, k, wrap(d.target[k] - relAngle(r, k)) * d.pull[k]);
}

// The bones held to length, the joints within their limits, the floor under it all.
void constraints(Rag& r) {
    for (int it = 0; it < kIterations; it++) {
        for (int a = 0; a < 6; a++)
            for (int b = a + 1; b < 6; b++) keepDistance(r, kTorso[a], kTorso[b], r.torsoLen[a][b]);
        for (int k = 1; k < kBones; k++) keepDistance(r, kBone[k].a, kBone[k].b, r.len[k]);
        // Joint limits: a bone turned past its limit is turned back to it.
        for (int k = 1; k < kBones; k++) {
            float rel = relAngle(r, k), lo = kBone[k].lo * kRad, hi = kBone[k].hi * kRad;
            if (rel < lo) turnEnd(r, k, lo - rel);
            else if (rel > hi) turnEnd(r, k, hi - rel);
        }
        // The floor, with friction: a point on it stops falling (no bounce: within these passes p - q is partly the
        // other constraints' corrections, and bouncing those would pump energy in) and loses some of its sliding.
        for (int i = 0; i < kPoints; i++) {
            if (!r.point[i] || r.p[i].y >= kFloor[i]) continue;
            Vec v = {r.p[i].x - r.q[i].x, r.p[i].y - r.q[i].y};
            r.p[i].y = kFloor[i];
            r.q[i].y = r.p[i].y;
            r.q[i].x = r.p[i].x - v.x * (r.mode == Limp ? 0.55f : 0.75f);
        }
    }
}

// Each bone's transform for its parts: BYOND's matrix (about the icon's middle, y up) and the same as a plain affine
// map of sprite px for the blood grid.
void boneMatrix(const Rag& r, int k, float m[6], float aff[6]) {
    const BoneDef& d = kBone[k];
    float th = angleOf(r.p[d.a], r.p[d.b]) - angleOf(kRest[d.a], kRest[d.b]);
    float c = std::cos(th), s = std::sin(th);
    Vec a0 = kRest[d.a], a = r.p[d.a];
    // p' = R (p - a0) + a.
    aff[0] = c, aff[1] = -s, aff[2] = a.x - (c * a0.x - s * a0.y);
    aff[3] = s, aff[4] = c, aff[5] = a.y - (s * a0.x + c * a0.y);
    // About the middle (16, 16): u' = R u + (R (16,16) + t - (16,16)).
    m[0] = c, m[1] = -s, m[2] = c * 16 - s * 16 + aff[2] - 16;
    m[3] = s, m[4] = c, m[5] = s * 16 + c * 16 + aff[5] - 16;
}

void show(Rag& r) {
    float m[kBones][6], aff[kBones][6];
    for (int k = 0; k < kBones; k++) boneMatrix(r, k, m[k], aff[k]);
    for (int i = 0; i < kPartCount; i++) {
        if (!r.part[i]) continue;
        int k = kParts[i].bone;
        if (bloodPart[i] >= 0) blood::setPose(r.id, bloodPart[i], aff[k]);
        const float* t = m[k];
        float* was = r.shown[i];
        if (r.written[i] && std::abs(t[2] - was[2]) < 0.5f && std::abs(t[5] - was[5]) < 0.5f &&
            std::abs(t[0] - was[0]) < 0.03f && std::abs(t[3] - was[3]) < 0.03f)
            continue;
        std::memcpy(was, t, sizeof(float) * 6);
        r.written[i] = true;
        CByondValue args[6] = {num(t[0]), num(t[1]), num(t[2]), num(t[3]), num(t[4]), num(t[5])}, ret;
        Byond_CallProcByStrId(&r.limb[i], procPose, args, 6, &ret);
    }
}

// The pelvis wandered off the sprite's middle: the mob goes after it (as far as walls let it) and the skeleton comes
// back by as much.
void drift(Rag& r) {
    float off = r.p[Pelvis].x - kRest[Pelvis].x;
    if (std::abs(off) < 2) return;
    int want = std::clamp(int(off), -kMaxDrift, kMaxDrift);
    CByondValue arg = num(float(want)), ret = nullValue();
    if (!Byond_CallProcByStrId(&r.mob, procDrift, &arg, 1, &ret)) return;
    float moved = numOf(ret);
    if (moved == 0) return;
    for (int i = 0; i < kPoints; i++) r.p[i].x -= moved, r.q[i].x -= moved;
}

void stepOne(Rag& r) {
    r.age++, r.modeAge++;
    if (r.mode == Dying && r.modeAge >= r.dying) r.mode = Limp, r.modeAge = 0;
    if (r.asleep) return;
    if (r.crawl) r.crawlPhase++;
    Drive d = behave(r);
    for (int s = 0; s < kSub; s++) {
        if (r.mode == GetUp) getUp(r);
        substep(r, d);
    }
    // Lying on the floor, a body slides only while something has just pushed it: its feet and hands cannot walk it.
    if (r.mode != GetUp && r.p[Pelvis].y < 7 && r.age - r.lastPush > 20) {
        float vx = 0, mass = 0;
        for (int i = 0; i < kPoints; i++)
            if (r.point[i]) vx += (r.p[i].x - r.q[i].x) * kMass[i], mass += kMass[i];
        vx = mass > 0 ? vx / mass * 0.9f : 0;
        for (int i = 0; i < kPoints; i++) r.q[i].x += vx;
    }
    // A skeleton that came apart numerically (it should not) is put back together where it lies, not shown broken.
    bool broken = false;
    for (int i = 0; i < kPoints; i++)
        if (!std::isfinite(r.p[i].x) || !std::isfinite(r.p[i].y) || std::abs(r.p[i].x) > 200 || std::abs(r.p[i].y) > 200)
            broken = true;
    if (broken)
        for (int i = 0; i < kPoints; i++) r.p[i] = r.q[i] = {kRest[i].x, kRest[i].y};
    drift(r);
    show(r);
    // A limp body that has stopped moving stops: no creep, no leftover spin, no cost.
    float most = 0;
    for (int i = 0; i < kPoints; i++)
        if (r.point[i]) most = std::max(most, std::abs(r.p[i].x - r.q[i].x) + std::abs(r.p[i].y - r.q[i].y));
    r.still = most < 0.04f ? r.still + 1 : 0;
    if (r.mode == Limp && r.still > 30) {
        r.asleep = true;
        for (int i = 0; i < kPoints; i++) r.q[i] = r.p[i];
    }
}

Rag* find(const CByondValue& mob) {
    auto it = rags.find(uidOf(mob));
    return it == rags.end() ? nullptr : it->second;
}

void wake(Rag& r) { r.asleep = false, r.still = 0; }

// Reads the mob's limbs (an assoc list, part name -> /obj/limb): which parts are still on, and their objects.
void readLimbs(Rag& r, const CByondValue& list) {
    u4c len = 0;
    Byond_ReadListAssoc(&list, nullptr, &len);
    std::vector<CByondValue> kv(len);
    if (len && !Byond_ReadListAssoc(&list, kv.data(), &len)) len = 0;
    bool seen[kPartCount] = {};
    CByondValue found[kPartCount];
    for (u4c i = 0; i + 1 < len; i += 2) {
        char name[32];
        u4c n = sizeof name;
        if (!ByondValue_IsStr(&kv[i]) || !Byond_ToString(&kv[i], name, &n)) continue;
        for (int p = 0; p < kPartCount; p++)
            if (!std::strcmp(name, kParts[p].name)) seen[p] = true, found[p] = kv[i + 1];
    }
    for (int p = 0; p < kPartCount; p++) {
        if (r.part[p] && (!seen[p] || ByondValue_GetRef(&found[p]) != ByondValue_GetRef(&r.limb[p]))) {
            ByondValue_DecRef(&r.limb[p]);
            r.part[p] = false;
        }
        if (seen[p] && !r.part[p]) {
            r.limb[p] = found[p];
            ByondValue_IncRef(&r.limb[p]);
            r.part[p] = true;
            r.written[p] = false;
        }
    }
    // A point goes with the last part that held it (a calf gone takes the ankle; the foot alone does not).
    for (int k = 1; k < kBones; k++) {
        Point lp = lostPoint(Bone(k));
        if (lp == kPoints) continue;
        bool any = false;
        for (int p = 0; p < kPartCount; p++)
            if (kParts[p].bone == k && r.part[p]) any = true;
        r.point[lp] = any;
    }
    // Losing the upper arm or thigh takes everything below it too.
    if (!r.point[REl]) r.point[RHa] = false;
    if (!r.point[LEl]) r.point[LHa] = false;
    if (!r.point[RKn]) r.point[RAn] = false;
    if (!r.point[LKn]) r.point[LAn] = false;
}

void freeRag(Rag* r) {
    blood::clearPose(r->id);
    for (int p = 0; p < kPartCount; p++)
        if (r->part[p]) ByondValue_DecRef(&r->limb[p]);
    ByondValue_DecRef(&r->mob);
    delete r;
}

}  // namespace

void init(const std::vector<std::string>& bloodParts) {
    procPose = Byond_AddGetStrId("rag_pose");
    procDrift = Byond_AddGetStrId("rag_drift");
    for (int p = 0; p < kPartCount; p++) {
        bloodPart[p] = -1;
        for (size_t i = 0; i < bloodParts.size(); i++)
            if (bloodParts[i] == kParts[p].name) bloodPart[p] = int(i);
    }
}

void start(const CByondValue& mob, const CByondValue& limbs, float vx, float vy, float tip, float walk) {
    if (!procPose) init({});
    stop(mob);
    Rag* r = new Rag;
    r->mob = mob;
    ByondValue_IncRef(&r->mob);
    r->id = uidOf(mob);
    r->rng.seed(r->id * 2654435761u + 17);
    for (int i = 0; i < kPoints; i++) r->p[i] = r->q[i] = kRest[i], r->point[i] = true;
    for (int p = 0; p < kPartCount; p++) r->part[p] = false;
    for (int k = 0; k < kBones; k++) {
        Vec a = kRest[kBone[k].a], b = kRest[kBone[k].b];
        r->len[k] = std::hypot(b.x - a.x, b.y - a.y);
    }
    for (int a = 0; a < 6; a++)
        for (int b = 0; b < 6; b++) {
            Vec pa = kRest[kTorso[a]], pb = kRest[kTorso[b]];
            r->torsoLen[a][b] = std::hypot(pb.x - pa.x, pb.y - pa.y);
        }
    readLimbs(*r, limbs);
    // The walk's stride as it was (degrees, the right leg's swing: legs and arms opposite), so it falls mid-step.
    if (walk != 0) {
        auto swing = [&](Point a, Point b, Point c, float deg) {
            float th = -deg * kRad, cs = std::cos(th), sn = std::sin(th);
            for (Point i : {b, c}) {
                float x = r->p[i].x - r->p[a].x, y = r->p[i].y - r->p[a].y;
                r->p[i] = r->q[i] = {r->p[a].x + cs * x - sn * y, r->p[a].y + sn * x + cs * y};
            }
        };
        swing(RHip, RKn, RAn, walk);
        swing(LHip, LKn, LAn, -walk);
        swing(RSh, REl, RHa, -walk * 0.75f);
        swing(LSh, LEl, LHa, walk * 0.75f);
    }
    // A tip to start it over (otherwise a body balanced on its feet would stand for ever), and the push that felled it.
    for (int i = 0; i < kPoints; i++) {
        float h = (kRest[i].y - 2) / 26;  // the higher, the more it tips
        r->q[i].x -= (tip * h * 25 + vx) * kDt;
        r->q[i].y -= vy * kDt;
    }
    rags[r->id] = r;
}

void stop(const CByondValue& mob) {
    auto it = rags.find(uidOf(mob));
    if (it == rags.end()) return;
    freeRag(it->second);
    rags.erase(it);
}

bool active(const CByondValue& mob) { return find(mob) != nullptr; }

void setMode(const CByondValue& mob, int mode, float strength, int ticks) {
    Rag* r = find(mob);
    if (!r) return;
    if (r->mode != Mode(mode)) r->modeAge = 0;
    r->mode = Mode(std::clamp(mode, 0, 3));
    r->strength = std::clamp(strength, 0.f, 1.f);
    if (r->mode == Dying) r->dying = std::max(1, ticks);
    if (r->mode != Downed) r->crawl = 0;
    wake(*r);
}

void push(const CByondValue& mob, float vx, float vy) {
    Rag* r = find(mob);
    if (!r) return;
    wake(*r);
    r->lastPush = r->age;
    for (int i = 0; i < kPoints; i++) {
        float h = 0.6f + 0.4f * (kRest[i].y / 28);  // a push from the side tips the top more
        r->q[i].x -= vx * h * kDt, r->q[i].y -= vy * kDt;
    }
}

void hit(u4c id, float sx, float sy, float dx, float dy, float force, bool wound) {
    auto it = rags.find(id);
    if (it == rags.end()) return;
    Rag& r = *it->second;
    wake(r);
    r.lastPush = r.age;
    // The struck point: the skeleton point nearest the struck pixel where it is drawn now.
    int best = -1;
    float bestD = 1e9f, bestRest = 1e9f;
    Bone bone = Torso;
    for (int k = 0; k < kBones; k++) {  // the bone whose rest shape the pixel is nearest
        Vec a = kRest[kBone[k].a], b = kRest[kBone[k].b];
        float ex = b.x - a.x, ey = b.y - a.y, t = std::clamp(((sx - a.x) * ex + (sy - a.y) * ey) / (ex * ex + ey * ey), 0.f, 1.f);
        float d = std::hypot(a.x + ex * t - sx, a.y + ey * t - sy);
        if (d < bestRest && r.point[kBone[k].b]) bestRest = d, bone = Bone(k);
    }
    Vec at = onBone(r, bone, {sx, sy});
    for (int i = 0; i < kPoints; i++) {
        if (!r.point[i]) continue;
        float d = std::hypot(r.p[i].x - at.x, r.p[i].y - at.y);
        if (d < bestD) bestD = d, best = i;
    }
    if (best >= 0) {
        // The shove: along the shot across the sprite, and a little up (a hit lifts as much as it pushes back).
        float v = force * 60;
        r.q[best].x -= dx * v * kDt, r.q[best].y -= std::abs(dy) * v * 0.3f * kDt;
    }
    if (wound) {
        r.woundSet = true, r.woundBone = bone, r.woundAt = {sx, sy};
        // The hand on the other side reaches across; a wound on an arm is held by the other hand.
        bool rightSide = sx < 15.5f;
        r.grabHand = (bone == RUpper || bone == RFore) ? LHa : (bone == LUpper || bone == LFore) ? RHa : rightSide ? LHa : RHa;
        if (!r.point[r.grabHand]) r.grabHand = r.grabHand == RHa ? LHa : RHa;
    }
}

void setCrawl(const CByondValue& mob, int dir) {
    Rag* r = find(mob);
    if (!r) return;
    r->crawl = dir > 0 ? 1 : dir < 0 ? -1 : 0;
    if (r->crawl) wake(*r);
}

void sync(const CByondValue& mob, const CByondValue& limbs) {
    Rag* r = find(mob);
    if (!r) return;
    readLimbs(*r, limbs);
    wake(*r);
}

// For DM: list(lean in degrees, pelvis height px, asleep) of a ragdoll.
bool state(const CByondValue& mob, float& leanDeg, float& height, bool& asleep) {
    Rag* r = find(mob);
    if (!r) return false;
    leanDeg = lean(*r) / kRad, height = r->p[Pelvis].y, asleep = r->asleep;
    return true;
}

void step() {
    for (auto it = rags.begin(); it != rags.end();) {
        Rag* r = it->second;
        CByondValue loc;
        // A mob that was deleted or taken off the map takes its ragdoll with it.
        if (!Byond_ReadVarByStrId(&r->mob, vars.loc, &loc) || ByondValue_IsNull(&loc)) {
            freeRag(r);
            it = rags.erase(it);
            continue;
        }
        stepOne(*r);
        ++it;
    }
}

int count() { return int(rags.size()); }

}  // namespace ragdoll
}  // namespace sim
