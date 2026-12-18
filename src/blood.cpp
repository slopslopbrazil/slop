// Realistic blood: wounds, blood on the body, drops through the air, stains and pools on the floor, footprints.
//
// An adaptation of zblood ("Physics Blood for NPC Rework", a Garry's Mod addon, Steam Workshop id 3854629137)
// from its 3D world to ours: a top-down floor, and characters drawn as a front-facing 32x32 sprite of separate limbs.
// Section numbers below are that document's.
//
//   zblood                                   here
//   body mesh, triangle + barycentrics       the body sprite's pixel grid (32x32, y up): each pixel belongs to the limb
//                                            drawn on top there, and its blood is drawn in that limb, so it follows the
//                                            limb's swings and dances (2.2)
//   gravity along the skin                   down the sprite: it stands facing the viewer, so blood runs down it
//   bullet entry / exit / graze (2.1)        a bullet's line through the sprite's rectangle on the floor: the first body
//                                            pixel it meets is the entry, the last the exit; a cut is a graze at the
//                                            mouse's pixel
//   seep / gush / jet / spurts (2.3)         the same, per wound: seeded RNG, Ornstein-Uhlenbeck flow, heartbeat
//   airborne drops (2.4)                     x, y on the floor plus height z; semi-implicit Euler, gravity, quadratic
//                                            drag from each drop's terminal velocity (Gunn and Kinzer's fall speeds,
//                                            as fitted by Atlas, Srivastava and Sekhon 1973: vt = 9.65 - 10.3 e^-0.6d)
//   impacts, K = sqrt(We) Re^(1/4) (2.5)     the same numbers pick spot / drop / spines / satellites, glancing by angle
//   flow core: thin film, Carreau (2.6)      the same law on the body grid (with gravity) and on the floor lattice
//                                            (flat: the film's own slope only)
//   pools h / k / s (2.7)                    a 2 px lattice on the floor, only where blood is; drawn as soft blobs that
//                                            the plane master thresholds into one crisp outline (zblood's
//                                            $distancealpha)
//   transfer (2.8)                           feet pick up liquid from the floor and print it as they walk
//   bone matrices / ragdoll pose (2.2)       the mob's transform (DM passes it: BloodSetTransform). Gravity in the
//                                            sprite is the transform's inverse applied to screen-down, so a body that
//                                            falls on its side bleeds across its flank; drops leave from each cell's
//                                            transformed position; hit tests map world points back through the inverse
//   blunt trauma                             a bruise round the impact, sometimes a laceration (DM dents the limb)
//   ledger (2.6)                             every ml is booked: released, airborne, on bodies, on the floor, in
//                                            stains, dried, lost; BloodStats shows the balance
//
// Scale: the sprite is 32 px for a 1.75 m person, so a pixel is 5.5 cm; volumes are millilitres. A real drop (2-4 mm)
// is far under a pixel, so an airborne parcel carries several drops' worth (kParcel) but moves, drags and splashes as
// its real drop size. Clotting and drying run kTimeScale times faster than real blood, so they show within a test.
//
// Cost: only what holds blood is stepped (active body cells, active floor cells, live drops); every BYOND write is of a
// value quantised to what can be seen and only when it changes; the profile in BloodStats has the time per section.
#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <unordered_map>

#include "liquid.h"

namespace sim::blood {
namespace {

using clock = std::chrono::steady_clock;

constexpr float kFps = 60, kDt = 1 / kFps;
constexpr float kM = 1.75f / 32;      // metres a pixel
constexpr float kG = 9.81f;
constexpr float kRho = 1060;          // kg/m^3
constexpr float kSigma = 0.058f;      // N/m, blood's surface tension
constexpr float kTimeScale = 6;       // clotting and drying run this much faster than real blood
// Carreau viscosity of blood (zblood's constants): Pa s, s, exponent.
constexpr float kMu0 = 0.056f, kMuInf = 0.00345f, kLambda = 3.313f, kN = 0.3568f;

// --- Body grid ---
constexpr int kS = 32;                       // the sprite: 32x32 cells, a cell a pixel
constexpr float kBodyArea = kM * kM;         // m^2 a cell
constexpr float kMlPerM3 = 1e6f;
constexpr float kBodyPinDry = 0.4e-3f, kBodyPinWet = 0.15e-3f;  // m of film needed to run on dry / wetted skin
constexpr float kFilmCap = 0.05e-3f;         // m: the film that wets skin and stays
constexpr float kBeadMl = 0.18f;             // ml a hanging bead holds before it drips
constexpr float kDripMl = 0.12f;

// --- Floor lattice ---
constexpr int kCellPxF = 2;                  // floor cell, px
constexpr float kFloorArea = (kCellPxF * kM) * (kCellPxF * kM);
constexpr float kFloorPin = 1.0e-3f;         // m: a pool's edge holds until this thick (contact-line pinning)
constexpr int kFloorEvery = 2;               // the floor steps every other tick

// --- Drops ---
constexpr float kParcel = 0.15f;             // ml an airborne parcel carries
constexpr int kDropCap = 450;
constexpr int kStainCap = 1600;
constexpr int kMaxCuts = 6;           // dynamic cuts a limb can take

float carreau(float shear) {
    return kMuInf + (kMu0 - kMuInf) * std::pow(1 + (kLambda * shear) * (kLambda * shear), (kN - 1) / 2);
}
// Effective viscosity: Carreau by shear, cooling with age, and a factor that climbs steeply as clotting completes.
float viscosity(float shear, float age, float clotFraction) {
    float cool = 1 + 0.15f * std::min(1.f, age * kTimeScale / 600);
    float c = std::min(clotFraction, 0.95f);
    return carreau(shear) * cool / ((1 - c) * (1 - c));
}
// Nusselt film: mean speed of a film h thick under a driving slope (gravity's share plus the film's own slope).
float filmSpeed(float h, float mu, float drive) { return kRho * kG * h * h / (3 * mu) * drive; }

// Clotting of blood that has left the body: none for the first 6 s, then faster, at full rate (15% a second) by 18 s.
// Real blood takes minutes; this is quick so a test shows it, and so drips stop soon after the wound does.
float clotRate(float age) { return age < 6 ? 0 : std::min(1.f, (age - 6) / 12) * 0.15f; }
float dryRate(float age) { return age * kTimeScale < 300 ? 0 : 0.004f * kTimeScale; }

// --- Ledger (ml) ---
struct Ledger {
    double released = 0, airborne = 0, body = 0, floorLiquid = 0, floorGel = 0, floorDry = 0, stained = 0, lost = 0,
           boiled = 0;
} ledger;

std::mt19937 rng(9001);
std::uniform_real_distribution<float> unit(0, 1);
std::normal_distribution<float> gauss(0, 1);

CByondValue poolType, stainType, dropType, bulletType;
u4c procPixel = 0, procPlace = 0, procWound = 0, procImpact = 0, procPose = 0, procBurned = 0;
const Rgb kVapor = {215, 147, 150};  // blood's vapour: its colour washed toward white, as particles.cpp does
std::string partNames[16];
int partCount = 0;
int8_t owner[kS * kS];       // part index per sprite pixel (y up), -1 none
bool isFoot[16];
int torsoPart = -1;          // the chest: a posed body's whole-body pose (its lean, its gravity)
std::vector<int> hitOrder;   // parts from the top-drawn down: a posed body's pixel at a point is the topmost part's

// A body's key: the value's type with its ref. ByondValue_GetRef alone is only an index within the type (the first
// mob's is 0, and a mob and an obj can share one), so on its own it is not unique, and 0 must mean "none".
u4c uid(const CByondValue* v) { return uidOf(*v); }

void writeNum(CByondValue& obj, u4c var, float v) {
    CByondValue n = num(v);
    Byond_WriteVarByStrId(&obj, var, &n);
}
void writeColor(CByondValue& obj, int r, int g, int b) {
    char c[8];
    std::snprintf(c, sizeof c, "#%02x%02x%02x", std::clamp(r, 0, 255), std::clamp(g, 0, 255), std::clamp(b, 0, 255));
    CByondValue v = str(c);
    Byond_WriteVarByStrId(&obj, vars.color, &v);
}
void drop(CByondValue& obj) {
    CByondValue none = nullValue();
    Byond_WriteVarByStrId(&obj, vars.loc, &none);
    ByondValue_DecRef(&obj);
}

// ================================================================== Bodies
struct Cell {
    float v = 0, f = 0, c = 0, d = 0;   // ml: mobile, film, clotted, dried
    float age = 0;                      // s since blood first came here
    float shear = 0;
    uint8_t mark = 0;                   // 0 none, 1 wound rim, 2 open wound, 3 bruise
    float burn = 0;                     // 0..1: how charred the skin is
    bool active = false;
    CByondValue obj{};
    bool made = false;
    int shown = -1;                     // quantised look last written
};

struct Wound {
    int x, y;                // sprite cell
    float nx, ny;            // world direction blood leaves in (unit, on the floor)
    float flow;              // ml/s at the start
    float age = 0;
    float ou = 0;            // Ornstein-Uhlenbeck log-flow offset
    float phase;             // heartbeat
    float bpm;
    bool arterial;
    float seep, gush, jet;   // shares
    float carry = 0;         // ml waiting to leave as a parcel
    std::mt19937 rng;
};

struct Body {
    CByondValue mob;
    u4c id;
    float ox = 0, oy = 0;           // sprite bottom-left, world px
    float vx = 0, vy = 0;           // px a tick
    bool placed = false;
    // Blood, ml, per body part: the body's 5 L shared out by size (the torso's parts at double weight, for its organs).
    // A living body bleeds from all of it (the heart moves it round); a severed piece or a dead body only from the part a
    // wound is in, so a cut-off limb or a corpse runs dry instead of bleeding for ever.
    float partVol[16] = {};
    int cuts[16] = {};              // dynamic cuts made in each part (capped)
    Cell cells[kS * kS];
    std::vector<int> active;
    std::vector<Wound> wounds;
    float footTravel[2] = {0, 0};
    int nextFoot = 0;
    // The mob's transform (BYOND: x' = a x + b y + c, y' = d x + e y + f, about the sprite's centre), and whether it
    // is dead (no heartbeat: wounds only ooze).
    float ta = 1, tb = 0, tc = 0, td = 0, te = 1, tf = 0;
    bool dead = false;
    bool burnable = false;   // fire chars its skin (not the players)
    bool shielded = false;   // Infinity: nothing reaches it (no cuts, blows or bullet wounds)
    uint8_t mask[kS * kS];   // which sprite cells this body still has (parts can be severed or destroyed)
    // A severed piece: it moves itself (thrown, falling, bouncing, sliding, spinning) instead of following a mob.
    bool piece = false, resting = false;
    float px = 0, py = 0, lift = 0;        // its centre on the floor (world px) and height above it (px)
    float pvx = 0, pvy = 0, pvz = 0;       // px a second
    float angle = 0, spin = 0;             // degrees anticlockwise, and a second
    float cxs = 16, cys = 16;              // its centre in sprite cells
    int shownX = INT_MIN, shownY = INT_MIN, shownAngle = INT_MIN, tx = INT_MIN, ty = INT_MIN;
    float gx = 0, gy = -1;   // gravity in sprite space, unit
    float lying = 0;         // 0 standing .. 1 on its side: |sin| of its turn
    // A ragdoll poses each part on its own (ragdoll.cpp): sprite px at rest -> where the part is drawn, before the
    // transform above; and each part's own gravity and lying. The body's gx, gy and lying are then its chest's.
    bool posed = false;
    bool hasPose[16] = {};
    float pose[16][6];
    float pgx[16], pgy[16], plying[16];

    // Gravity and lying for linear part (a, b; d, e) of a transform from sprite space to the screen.
    static void downOf(float a, float b, float d, float e, float& ox_, float& oy_, float& ly) {
        float det = a * e - b * d;
        if (std::abs(det) < 1e-6f) det = 1e-6f;
        // Screen-down (0, -1) through the inverse of the linear part.
        float ux = b / det, uy = -a / det, len = std::max(1e-6f, std::hypot(ux, uy));
        ox_ = ux / len, oy_ = uy / len;
        ly = std::abs(d) / std::max(1e-6f, std::hypot(a, d));
    }
    void refreshPoses() {
        for (int k = 0; k < 16; k++) {
            if (!hasPose[k]) continue;
            const float* p = pose[k];
            // The mob's linear part after the part's.
            float a = ta * p[0] + tb * p[3], b = ta * p[1] + tb * p[4], d = td * p[0] + te * p[3], e = td * p[1] + te * p[4];
            downOf(a, b, d, e, pgx[k], pgy[k], plying[k]);
        }
        if (posed && torsoPart >= 0 && hasPose[torsoPart]) gx = pgx[torsoPart], gy = pgy[torsoPart], lying = plying[torsoPart];
        else downOf(ta, tb, td, te, gx, gy, lying);
    }
    void setTransform(float a, float b, float c, float d, float e, float f) {
        ta = a, tb = b, tc = c, td = d, te = e, tf = f;
        refreshPoses();
    }
    // The posed part a sprite point belongs to (its cell's owner, else the chest), or -1 if the body is not posed.
    int poseAt(float sx, float sy) const {
        if (!posed) return -1;
        int cx = std::clamp(int(std::floor(sx)), 0, kS - 1), cy = std::clamp(int(std::floor(sy)), 0, kS - 1);
        int k = owner[cy * kS + cx];
        if (k < 0 || !hasPose[k]) k = torsoPart;
        return k >= 0 && hasPose[k] ? k : -1;
    }
    void unpose(int k, float& sx, float& sy) const {
        const float* m = pose[k];
        float det = m[0] * m[4] - m[1] * m[3];
        if (std::abs(det) < 1e-6f) return;
        float rx = sx - m[2], ry = sy - m[5];
        sx = (m[4] * rx - m[1] * ry) / det, sy = (-m[3] * rx + m[0] * ry) / det;
    }
    // A sprite point (cell coordinates, y up) to world px.
    void toWorld(float sx, float sy, float& x, float& y) const {
        int k = poseAt(sx, sy);
        if (k >= 0) {
            const float* m = pose[k];
            float px = m[0] * sx + m[1] * sy + m[2];
            sy = m[3] * sx + m[4] * sy + m[5], sx = px;
        }
        float u = sx - 16, v = sy - 16;
        x = ox + 16 + ta * u + tb * v + tc, y = oy + 16 + td * u + te * v + tf;
    }
    // A world point to the sprite as drawn (posed parts where they are now).
    void toDrawn(float x, float y, float& sx, float& sy) const {
        float rx = x - (ox + 16) - tc, ry = y - (oy + 16) - tf, det = ta * te - tb * td;
        if (std::abs(det) < 1e-6f) det = 1e-6f;
        sx = (te * rx - tb * ry) / det + 16, sy = (-td * rx + ta * ry) / det + 16;
    }
    // A world point to sprite coordinates (a posed body: through its chest's pose).
    void toSprite(float x, float y, float& sx, float& sy) const {
        toDrawn(x, y, sx, sy);
        if (posed && torsoPart >= 0 && hasPose[torsoPart]) unpose(torsoPart, sx, sy);
    }
    float lyingAt(float sx, float sy) const {
        int k = poseAt(sx, sy);
        return k >= 0 ? plying[k] : lying;
    }
    void gravityAt(int cell, float& x, float& y) const {
        int k = posed ? owner[cell] : -1;
        if (k >= 0 && hasPose[k]) x = pgx[k], y = pgy[k];
        else x = gx, y = gy;
    }
    bool has(int i) const { return i >= 0 && i < kS * kS && mask[i]; }
    bool has(int x, int y) const { return x >= 0 && y >= 0 && x < kS && y < kS && mask[y * kS + x]; }
    // Where blood leaving sprite cell (cx, cy) starts: its floor point (m) and height (m). Standing, the floor point
    // is at the feet's line and the height is how far up the cell is; lying, the body is on the floor, so the floor
    // point is under the cell itself and the height is a flank's thickness.
    void dropStart(float cx, float cy, float& wx, float& wy, float& z) const {
        float x, y;
        toWorld(cx + 0.5f, cy + 0.5f, x, y);
        float ly = lyingAt(cx + 0.5f, cy + 0.5f), ground = (1 - ly) * (oy + 2) + ly * y;
        wx = x * kM, wy = ground * kM;
        z = std::max(0.02f, (y - ground) * kM) + ly * 0.06f + lift * kM;
    }
};
std::vector<Body*> bodies;

float total(const Body& b) {
    float t = 0;
    for (int k = 0; k < partCount; k++) t += b.partVol[k];
    return t;
}
// What a wound in `part` can draw (part -1: anywhere): all the body's blood while it lives, else that part's.
float available(const Body& b, int part) {
    if ((!b.dead && !b.piece) || part < 0) return total(b);
    return b.partVol[part];
}
// Takes ml from the body for a wound in `part`: spread over every part while the heart pumps, else from that part.
void drain(Body& b, int part, float ml) {
    if ((!b.dead && !b.piece) || part < 0) {
        float t = total(b);
        if (t <= 0) return;
        float f = std::max(0.f, 1 - ml / t);
        for (int k = 0; k < partCount; k++) b.partVol[k] *= f;
    } else {
        b.partVol[part] = std::max(0.f, b.partVol[part] - ml);
    }
}

Body* bodyOf(u4c id) {
    for (Body* b : bodies)
        if (b->id == id) return b;
    return nullptr;
}


void activate(Body& b, int i) {
    if (!b.cells[i].active) b.cells[i].active = true, b.active.push_back(i);
}

// A cell's look, quantised: Beer-Lambert absorption by the liquid's thickness (thin = light translucent red, thick =
// dark crimson), clotted blood darker, dried blood brown, an open wound nearly black.
int lookOf(const Cell& c) {
    if (c.mark == 2) return 1000;
    if (int bl = std::min(3, int(c.burn * 4)); bl > 0) return 3000 + bl;  // charred skin over all but a wound
    if (c.mark == 3 && c.v + c.f + c.c < 0.3f) return 2000;
    float liquidMm = (c.v + c.f) / kMlPerM3 / kBodyArea * 1000;
    float absorb = 1 - std::exp(-liquidMm / 0.12f);        // 0..1
    int a = std::min(7, int(absorb * 8));
    int clot = c.v + c.f + c.c > 1e-6f ? std::min(3, int(c.c / (c.v + c.f + c.c) * 4)) : 0;
    int dry = std::min(3, int(c.d / 0.4f * 4));
    if (c.mark == 1) a = std::max(a, 5);
    return a * 100 + clot * 10 + dry;
}

void showCell(Body& b, int i) {
    Cell& c = b.cells[i];
    int look = lookOf(c);
    if (look == c.shown) return;
    if (look == 0 && !c.made) return;
    if (!c.made) {
        CByondValue args[3] = {str(partNames[owner[i]].c_str()), num(float(i % kS)), num(float(i / kS))}, obj = nullValue();
        if (!Byond_CallProcByStrId(&b.mob, procPixel, args, 3, &obj) || ByondValue_IsNull(&obj)) return;
        ByondValue_IncRef(&obj);
        c.obj = obj, c.made = true;
    }
    if (look == 1000) {
        writeColor(c.obj, 40, 0, 4);
        writeNum(c.obj, vars.alpha, 255);
    } else if (look > 3000) {
        // Burnt: gray ash flecked with black, then mostly black, then charred black. Which a pixel is comes from a
        // fixed hash of where it is, so the char is mottled and never flickers.
        int level = look - 3000;
        float n = float((unsigned(i) * 2654435761u) >> 24) / 255.f;
        bool ash = level == 1 ? n < 0.65f : level == 2 ? n < 0.3f : false;
        if (ash) writeColor(c.obj, level == 1 ? 124 : 84, level == 1 ? 121 : 82, level == 1 ? 117 : 79);
        else writeColor(c.obj, 22 - level * 2, 20 - level * 2, 19 - level * 2);
        writeNum(c.obj, vars.alpha, level == 1 ? 215.f : level == 2 ? 235.f : 250.f);
    } else if (look == 2000) {  // a bruise: blood under the skin, dark purple-red
        writeColor(c.obj, 82, 18, 46);
        writeNum(c.obj, vars.alpha, 150);
    } else {
        int a = look / 100, clot = look / 10 % 10, dry = look % 10;
        float t = a / 7.f;
        // Liquid: light red when thin, crimson when deep; clotted toward dark maroon; dried toward brown.
        float r = 205 - 85 * t, g = 30 - 22 * t, bl = 34 - 24 * t;
        r -= clot * 18, g -= clot * 2;
        float dr = dry / 3.f;
        r = r * (1 - dr) + 92 * dr, g = g * (1 - dr) + 30 * dr, bl = bl * (1 - dr) + 22 * dr;
        writeColor(c.obj, int(r), int(g), int(bl));
        float alpha = std::max(t * 235 + 20 * (a > 0), dry / 3.f * 200);
        writeNum(c.obj, vars.alpha, a == 0 && dry == 0 ? 0 : alpha);
    }
    c.shown = look;
}

// Puts a wound's mark on the body: a hole (2) ringed by a rim (1), or for a graze a line of rim.
void markHole(Body& b, int x, int y, int radius) {
    for (int dy = -radius - 1; dy <= radius + 1; dy++)
        for (int dx = -radius - 1; dx <= radius + 1; dx++) {
            int cx = x + dx, cy = y + dy;
            if (!b.has(cx, cy)) continue;
            float d = std::sqrt(float(dx * dx + dy * dy));
            Cell& c = b.cells[cy * kS + cx];
            if (d <= radius) c.mark = 2;
            else if (d <= radius + 1.2f && c.mark == 0) c.mark = 1;
            else continue;
            activate(b, cy * kS + cx);
        }
}

// The emission profile from the estimated flow (zblood's MINOR .. HIGH-OUTPUT, PULSED for arteries).
void profile(Wound& w) {
    if (w.arterial) w.seep = 0.2f, w.gush = 0.15f, w.jet = 0.65f;
    else if (w.flow < 0.8f) w.seep = 1, w.gush = 0, w.jet = 0;
    else if (w.flow < 2.5f) w.seep = 0.7f, w.gush = 0.3f, w.jet = 0;
    else w.seep = 0.45f, w.gush = 0.55f, w.jet = 0;
}

void addWound(Body& b, int x, int y, float nx, float ny, float flow, bool arterial) {
    Wound w;
    w.x = x, w.y = y, w.nx = nx, w.ny = ny, w.flow = flow, w.arterial = arterial;
    w.rng.seed(unsigned(rng()));
    w.phase = unit(rng);
    w.bpm = 75 + unit(rng) * 25;
    profile(w);
    b.wounds.push_back(w);
}

// ================================================================== Drops
struct Drop {
    float x, y, z;            // m: floor position (from the map's corner) and height
    float vx, vy, vz;         // m/s
    float d;                  // m: its real drop size
    float ml;
    CByondValue obj;
    u4c from = 0;             // the body it left (it cannot land back on it in flight)
    int shownX = INT_MIN, shownY = INT_MIN, tx = INT_MIN, ty = INT_MIN;
};
std::vector<Drop> drops;

float terminal(float d) { return std::max(0.5f, 9.65f - 10.3f * std::exp(-0.6f * d * 1000)); }

void launch(float x, float y, float z, float vx, float vy, float vz, float d, float ml, u4c from = 0) {
    int tx = int(x / kM) / kTilePx, ty = int(y / kM) / kTilePx;
    CByondValue t = turfAt(tx, ty), obj = nullValue();
    if (int(drops.size()) >= kDropCap || !Byond_New(&dropType, &t, 1, &obj)) {
        ledger.lost += ml;
        return;
    }
    ByondValue_IncRef(&obj);
    drops.push_back({x, y, z, vx, vy, vz, d, ml, obj, from});
    ledger.airborne += ml;
}

// A burst of spatter from body b's sprite cell (cx, cy): n parcels taken from the body's blood, flying round
// direction `angle` (radians, on the floor) within +-spread, at speed lo..hi m/s, with drop sizes of medium-velocity
// impact spatter (1-2 mm).
void spatter(Body& b, int cx, int cy, int n, float angle, float spread, float lo, float hi, float ml = kParcel) {
    for (int k = 0; k < n && available(b, owner[cy * kS + cx]) > ml; k++) {
        float a = angle + (unit(rng) * 2 - 1) * spread, sp = lo + unit(rng) * (hi - lo);
        float wx, wy, z;
        b.dropStart(float(cx), float(cy), wx, wy, z);
        launch(wx, wy, z, std::cos(a) * sp, std::sin(a) * sp, 0.3f + unit(rng) * 1.6f, 0.001f + unit(rng) * 0.001f, ml, b.id);
        drain(b, owner[cy * kS + cx], ml);
        ledger.released += ml;
    }
}

// ================================================================== Floor
struct FloorCell {
    float h = 0, k = 0, s = 0;     // ml: liquid, gel, dried
    float age = 0;
    bool active = false;
    bool made = false;
    CByondValue obj{};
    int shown = -1;
};
int fw = 0, fh = 0;
std::vector<FloorCell> floorCells;
// Waves on fresh blood: a ripple height per floor cell, stepped by Hugo Elias's 2D water algorithm (as particles.cpp
// steps water's surface): next = (sum of the 4 neighbours) / 2 - previous, damped. Only cells of liquid blood younger
// than kWaveAge seconds carry it; everything else is held flat, so waves stop at the edge of fresh blood. A foot moving
// through it presses the surface down (feet()); the waves shade the pool subtly (showFloor).
constexpr float kWaveAge = 60, kWaveDamp = 0.9f, kWavePress = 0.6f, kWaveStep = 0.5f;
std::vector<float> ripCur, ripPrev;
std::vector<int> waveCells;
std::vector<float> waveNext;
bool fresh(const FloorCell& c) { return c.h > 0.3f && c.age < kWaveAge; }
std::vector<int> floorActive;
std::vector<float> floorDelta;
std::vector<int> touched;

int floorIndex(float pxX, float pxY) {
    int cx = int(pxX) / kCellPxF, cy = int(pxY) / kCellPxF;
    if (cx < 0 || cy < 0 || cx >= fw || cy >= fh) return -1;
    return cy * fw + cx;
}
bool floorSolid(int i) {
    int cx = i % fw, cy = i / fw;
    return solidMap.cell(cx * kCellPxF / kCellPx, cy * kCellPxF / kCellPx);
}
void floorActivate(int i) {
    if (!floorCells[i].active) floorCells[i].active = true, floorActive.push_back(i);
}
void floorAdd(int i, float ml) {
    if (i < 0 || floorSolid(i)) {
        ledger.lost += ml;
        return;
    }
    floorCells[i].h += ml;
    ledger.floorLiquid += ml;
    floorActivate(i);
}

// A floor cell's look: alpha from how much blood (coverage), colour from fresh / gel / dried, deeper = darker.
int floorLook(const FloorCell& c, int i) {
    float total = c.h + c.k + c.s;
    if (total < 0.05f) return 0;
    int wave = fresh(c) ? std::clamp(int(std::lround(ripCur[i] / kWaveStep)), -2, 2) : 0;
    int amount = std::min(7, int(std::sqrt(total / 12) * 8));
    int gel = std::min(3, int(c.k / total * 4)), dry = std::min(3, int(c.s / total * 4));
    return 1 + amount * 100 + gel * 10 + dry + (wave + 2) * 1000;
}

void showFloor(int i) {
    FloorCell& c = floorCells[i];
    int look = floorLook(c, i);
    if (look == c.shown) return;
    if (!c.made) {
        if (look == 0) return;
        int cx = i % fw, cy = i / fw;
        int px = cx * kCellPxF, py = cy * kCellPxF;
        CByondValue t = turfAt(px / kTilePx, py / kTilePx), obj = nullValue();
        if (!Byond_New(&poolType, &t, 1, &obj)) return;
        ByondValue_IncRef(&obj);
        // The blob is 8x8, centred on the cell's middle.
        writeNum(obj, vars.pixel_x, float(px % kTilePx) + kCellPxF / 2.f - 4);
        writeNum(obj, vars.pixel_y, float(py % kTilePx) + kCellPxF / 2.f - 4);
        c.obj = obj, c.made = true;
    }
    if (look == 0) {
        writeNum(c.obj, vars.alpha, 0);
    } else {
        int base = (look - 1) % 1000, wave = (look - 1) / 1000 - 2;
        int amount = base / 100, gel = base / 10 % 10, dry = base % 10;
        float t = amount / 7.f;
        float r = 175 - 75 * t, g = 14 - 8 * t, bl = 18 - 10 * t;
        r -= gel * 16;
        float dr = dry / 3.f;
        r = r * (1 - dr) + 78 * dr, g = g * (1 - dr) + 26 * dr, bl = bl * (1 - dr) + 18 * dr;
        float lit = 1 + 0.06f * wave;  // a crest catches a little more light, a trough a little less
        writeColor(c.obj, int(r * lit), int(g * lit), int(bl * lit));
        writeNum(c.obj, vars.alpha, 90 + 165 * std::min(1.f, t * 1.4f));
    }
    c.shown = look;
}

// ================================================================== Stains
struct Stain {
    CByondValue obj;
};
std::vector<Stain> stains;
std::vector<int> bag[8];  // shuffled variant bags per stain type, so neighbours never repeat

int variant(int type) {
    if (bag[type].empty()) {
        bag[type] = {0, 1, 2};
        std::shuffle(bag[type].begin(), bag[type].end(), rng);
    }
    int v = bag[type].back();
    bag[type].pop_back();
    return v;
}

// Places a stain sprite: state, size, angle (degrees anticlockwise), alpha.
void stain(float pxX, float pxY, const char* state, float scale, float angle, float alpha, float ml, bool onWall = false) {
    if (int(stains.size()) >= kStainCap) {  // the oldest goes
        drop(stains.front().obj);
        stains.erase(stains.begin());
    }
    int tx = int(pxX) / kTilePx, ty = int(pxY) / kTilePx;
    if (solidMap.wall(tx, ty) != onWall && !onWall) return;
    CByondValue t = turfAt(tx, ty), obj = nullValue();
    if (!Byond_New(&stainType, &t, 1, &obj)) return;
    if (onWall) writeNum(obj, Byond_AddGetStrId("layer"), 2.6f);  // over the wall's own icon
    ByondValue_IncRef(&obj);
    // 16x16 sprite centred on the point.
    writeNum(obj, vars.pixel_x, std::round(pxX - tx * kTilePx - 8));
    writeNum(obj, vars.pixel_y, std::round(pxY - ty * kTilePx - 8));
    CByondValue args[4] = {str(state), num(scale), num(angle), num(alpha)}, ret;
    Byond_CallProcByStrId(&obj, procPlace, args, 4, &ret);
    stains.push_back({obj});
    ledger.stained += ml;
}

// An impact on the floor (2.5): K = sqrt(We) Re^(1/4) from the normal speed and the drop's real size.
void impact(const Drop& p) {
    float vn = std::abs(p.vz), vt = std::sqrt(p.vx * p.vx + p.vy * p.vy);
    float speed = std::sqrt(vn * vn + vt * vt);
    float we = kRho * vn * vn * p.d / kSigma, re = kRho * vn * p.d / 0.0035f;
    float K = std::sqrt(we) * std::pow(re, 0.25f);
    float pxX = p.x / kM, pxY = p.y / kM;
    int i = floorIndex(pxX, pxY);
    bool wet = i >= 0 && floorCells[i].h > 0.4f;  // landing in liquid: absorbed into it, small splash
    float sinA = speed > 1e-3f ? vn / speed : 1;
    // How big the mark is: the spread factor Re^(1/4) times the drop, for as many drops as the parcel carries.
    float single = 3.14159f * p.d * p.d * p.d / 6 * kMlPerM3;
    float spread = std::pow(std::max(re, 1.f), 0.25f) * p.d / kM * std::sqrt(std::max(1.f, p.ml / single));
    float scale = std::clamp(spread / 4, 0.25f, 1.6f);
    float angle = std::atan2(p.vy, p.vx) * 57.2958f;
    char state[16];
    if (!wet) {
        if (sinA < 0.5f) std::snprintf(state, sizeof state, "glance_%d", variant(3));          // width/length = sin
        else if (K < 57) std::snprintf(state, sizeof state, "spot_%d", variant(0));
        else if (K < 160) std::snprintf(state, sizeof state, "drop_%d", variant(1));
        else std::snprintf(state, sizeof state, "spines_%d", variant(2));
        // A fifth of the parcel stays as the stain; the rest joins the floor's liquid.
        stain(pxX, pxY, state, sinA < 0.5f ? scale * 1.2f : scale, angle, 230, p.ml * 0.2f);
        floorAdd(i, p.ml * 0.8f);
    } else {
        floorAdd(i, p.ml);
    }
    // Satellites (K > 160: they ring the stain; K > 420: secondary airborne drops), downstream on a glancing hit.
    if (!wet && K > 160 && unit(rng) < 0.5f) {
        int n = K > 420 ? 2 : 1;
        for (int s = 0; s < n; s++) {
            float a = (unit(rng) - 0.5f) * (sinA < 0.6f ? 1.2f : 6.28f) + std::atan2(p.vy, p.vx);
            float r = scale * 6 + unit(rng) * 5;
            std::snprintf(state, sizeof state, "spot_%d", variant(0));
            stain(pxX + std::cos(a) * r, pxY + std::sin(a) * r, state, 0.25f + unit(rng) * 0.2f, 0, 210, 0);
        }
    }
}

// ================================================================== Bullets
struct Bullet {
    float x, y, dx, dy;     // world px; unit direction
    float speed;            // px a tick
    float energy;           // 1 at the muzzle
    u4c shooter;
    CByondValue obj;
    int life = 40;
    int coast = 0;          // ticks it may still fly while time is stopped (Sandevistan); then it hangs in the air
    bool wall = false;      // it struck a wall: hit_wall plays its spark and removes it
    std::vector<u4c> hit;   // bodies already passed through
};
std::vector<Bullet> bullets;
constexpr int kBulletCoast = 3;  // ticks (66 px) a bullet fired while time is stopped flies before it hangs

// Does the body's current sprite (its pixel ownership, at rest) have a body pixel at world px (x, y)?
int spriteCell(const Body& b, float x, float y) {
    float fx, fy;
    if (b.posed) {  // a ragdoll: the topmost part drawn there, each through its own pose
        b.toDrawn(x, y, fx, fy);
        for (int k : hitOrder) {
            if (!b.hasPose[k]) continue;
            float sx = fx, sy = fy;
            b.unpose(k, sx, sy);
            int cx = int(std::floor(sx)), cy = int(std::floor(sy));
            if (b.has(cx, cy) && owner[cy * kS + cx] == k) return cy * kS + cx;
        }
        return -1;
    }
    b.toSprite(x, y, fx, fy);
    int sx = int(std::floor(fx)), sy = int(std::floor(fy));
    if (!b.has(sx, sy)) return -1;
    return sy * kS + sx;
}

// Which body parts are where an artery runs close enough to be cut by a through-and-through hit (chance).
float arteryChance(int part) {
    const std::string& n = partNames[part];
    if (n == "head") return 0.35f;      // the neck is the head part's lowest rows
    if (n == "r_leg" || n == "l_leg") return 0.3f;  // femoral
    if (n == "chest") return 0.2f;
    if (n == "r_arm" || n == "l_arm") return 0.15f;
    return 0.05f;
}

// A bullet's path through a body: entry where the line first meets a body pixel, exit where it last leaves one.
void shotThrough(Body& b, Bullet& u, float ex, float ey) {
    float step = 0.5f;
    int entry = -1, exit = -1;
    float x = ex, y = ey;
    for (int i = 0; i < 160; i++, x += u.dx * step, y += u.dy * step) {
        int c = spriteCell(b, x, y);
        if (c >= 0) {
            if (entry < 0) entry = c;
            exit = c;
        } else if (entry >= 0 && i > 2 && std::hypot(x - b.ox - 16, y - b.oy - 16) > 24) break;
    }
    if (entry < 0) return;
    int part = owner[entry];
    bool arterial = unit(rng) < arteryChance(part);
    ragdoll::hit(b.id, entry % kS + 0.5f, entry / kS + 0.5f, u.dx, u.dy, 1.f, true);  // a ragdoll is shoved, and holds it
    markHole(b, entry % kS, entry / kS, 0);
    // Back-spatter: a fine spray out of the entry, back toward the shooter.
    spatter(b, entry % kS, entry / kS, 4, std::atan2(-u.dy, -u.dx), 0.5f, 2, 5);
    float flow = 1.2f + unit(rng) * 1.5f;
    addWound(b, entry % kS, entry / kS, -u.dx, -u.dy, arterial ? 7 + unit(rng) * 5 : flow, arterial);
    // Energy left decides the exit: most handgun rounds pass through a limb; the torso stops weaker ones.
    float tissue = std::hypot(float(exit % kS - entry % kS), float(exit / kS - entry / kS));
    u.energy -= tissue * 0.04f;
    if (u.energy > 0.2f && exit != entry) {
        markHole(b, exit % kS, exit / kS, 1);  // exits are larger
        addWound(b, exit % kS, exit / kS, u.dx, u.dy, flow * 1.4f, false);
        // The exit throws a spray of back-spatter forward (a quick burst, not a wound's flow).
        for (int s = 0; s < 6; s++) {
            float a = std::atan2(u.dy, u.dx) + (unit(rng) - 0.5f) * 0.8f;
            float sp = 3 + unit(rng) * 4;
            float wx, wy, h;
            b.dropStart(float(exit % kS), float(exit / kS), wx, wy, h);
            launch(wx, wy, std::max(0.05f, h), std::cos(a) * sp, std::sin(a) * sp, 0.5f + unit(rng), 0.0015f, 0.25f, b.id);
            ledger.released += 0.25f;
            drain(b, owner[exit], 0.25f);
        }
    }
    bool exited = u.energy > 0.2f && exit != entry;
    u.energy = 0;  // the round stops here: its tracer goes (an exit wound above if it had the energy to pass through)
    CByondValue args[3] = {num(float(arterial)), num(25.f + (arterial ? 15 : 0) + (exited ? 10 : 0)), str("shot")}, ret;
    Byond_CallProcByStrId(&b.mob, procWound, args, 3, &ret);
}

// frozen: time is stopped (Sandevistan). Only a bullet fired during the stop moves, for its few ticks of coast, then
// hangs where it is (still drawn there) until time runs again.
void stepBullets(bool frozen = false) {
    for (Bullet& u : bullets) {
        if (frozen) {
            if (u.coast <= 0) continue;
            u.coast--;
        } else {
            u.life--;
            u.coast = 0;
        }
        float travelled = 0;
        while (travelled < u.speed && u.energy > 0) {
            float s = std::min(2.f, u.speed - travelled);
            u.x += u.dx * s, u.y += u.dy * s, travelled += s;
            if (solidMap.cell(int(std::floor(u.x / kCellPx)), int(std::floor(u.y / kCellPx)))) {
                CByondValue args[2] = {num(u.x - u.dx * 2), num(u.y - u.dy * 2)}, ret;
                Byond_CallProcByStrId(&u.obj, procImpact, args, 2, &ret);
                u.energy = 0, u.wall = true;
                break;
            }
            float fax, fay;
            if (forces::any() && forces::sample(u.x, u.y, fax, fay)) {  // a stasis field stops a bullet dead
                CByondValue args[2] = {num(u.x), num(u.y)}, ret;
                Byond_CallProcByStrId(&u.obj, procImpact, args, 2, &ret);
                u.energy = 0, u.wall = true;
                break;
            }
            for (Body* b : bodies) {
                if (b->id == u.shooter || !b->placed || b->shielded) continue;
                if (std::find(u.hit.begin(), u.hit.end(), b->id) != u.hit.end()) continue;
                if (spriteCell(*b, u.x, u.y) >= 0) {
                    u.hit.push_back(b->id);
                    shotThrough(*b, u, u.x, u.y);
                    if (u.energy <= 0) break;
                }
            }
        }
        if (u.energy <= 0) continue;
        // The tracer: drawn from its tail to its head this tick.
        int tx = int(u.x) / kTilePx, ty = int(u.y) / kTilePx;
        CByondValue t = turfAt(tx, ty);
        Byond_WriteVarByStrId(&u.obj, vars.loc, &t);
        writeNum(u.obj, vars.pixel_x, std::round(u.x - tx * kTilePx - 16));
        writeNum(u.obj, vars.pixel_y, std::round(u.y - ty * kTilePx - 16));
    }
    std::erase_if(bullets, [](Bullet& u) {
        if (u.energy > 0 && u.life > 0) return false;
        if (!u.wall) {  // out of range, or stopped in a body: it just goes
            CByondValue none = nullValue();
            Byond_WriteVarByStrId(&u.obj, vars.loc, &none);
        }
        ByondValue_DecRef(&u.obj);
        return true;
    });
}

// ================================================================== Stepping
float profileUs[6] = {0, 0, 0, 0, 0, 0};  // emission, body, drops, floor, bullets, draw (smoothed)
void tally(int k, clock::time_point a) {
    float us = std::chrono::duration<float, std::micro>(clock::now() - a).count();
    profileUs[k] = profileUs[k] * 0.95f + us * 0.05f;
}

// Where a body's sprite is, and how it moved.
void placeBodies() {
    for (Body* b : bodies) {
        if (b->piece) continue;  // pieces move themselves (stepPieces)
        CByondPixLoc pl;
        if (!Byond_BoundPixLoc(&b->mob, 0, &pl) || pl.z == 0) {
            b->placed = false;
            continue;
        }
        float ox = pl.x - 1 - 16, oy = pl.y - 1 - 16;  // the sprite's corner: the bounding box is centred on it
        if (b->placed) b->vx = ox - b->ox, b->vy = oy - b->oy;
        b->ox = ox, b->oy = oy, b->placed = true;
    }
}

// Emission (2.3): each wound's flow, by its profile, heartbeat and slow random variation, into seep (onto the body
// at the wound), gush (slow parcels) and jet (fast pulsed parcels).
void emit(Body& b) {
    for (Wound& w : b.wounds) {
        w.age += kDt;
        // OU: d(ou) = -theta ou dt + sigma dW.
        std::normal_distribution<float> n(0, 1);
        w.ou += -0.5f * w.ou * kDt + 0.35f * std::sqrt(kDt) * n(w.rng);
        // The heartbeat, with beat-to-beat jitter; weaker as the body loses blood.
        float beat = w.bpm / 60 * (1 + 0.08f * n(w.rng) * 0.1f);
        w.phase += beat * kDt;
        if (w.phase >= 1) w.phase -= 1;
        float pulse = b.dead ? 0 : w.phase < 0.25f ? std::sin(w.phase / 0.25f * 3.14159f) : 0;
        int part = owner[w.y * kS + w.x];
        float lossFactor = std::clamp(total(b) / 5000, 0.f, 1.f);
        // Clotting closes a wound: its flow falls off with a time constant of 6 s (15 s for an artery), and it is
        // closed for good at 20 s (45 s); see the erase below.
        float tau = w.arterial ? 15 : 6;
        float flow = w.flow * std::exp(w.ou) * std::exp(-w.age / tau) * lossFactor;
        if (b.dead) flow *= 0.35f;  // no heartbeat: it only oozes
        else if (w.arterial) flow *= 0.4f + 2.4f * pulse;
        float ml = flow * kDt;
        if (ml < 1e-5f) continue;
        ml = std::min(ml, std::max(0.f, available(b, part)));
        drain(b, part, ml);
        ledger.released += ml;
        // Seep: onto the body at the wound.
        float seep = ml * w.seep;
        Cell& c = b.cells[w.y * kS + w.x];
        c.v += seep;
        ledger.body += seep;
        activate(b, w.y * kS + w.x);
        // Gush and jet leave as parcels once a parcel's worth has gathered.
        w.carry += ml * (w.gush + w.jet);
        while (w.carry >= kParcel) {
            w.carry -= kParcel;
            bool jet = !b.dead && w.jet > 0 && unit(w.rng) < w.jet / (w.gush + w.jet);
            float sp = jet ? (2 + 3.5f * pulse + unit(w.rng)) : (0.3f + unit(w.rng) * 0.6f);
            float a = std::atan2(w.ny, w.nx) + (unit(w.rng) - 0.5f) * (jet ? 0.25f : 1.2f);
            float d = jet ? 0.0012f + unit(w.rng) * 0.001f : 0.003f + unit(w.rng) * 0.0015f;
            float wx, wy, h;
            b.dropStart(float(w.x), float(w.y), wx, wy, h);
            wy += (unit(w.rng) - 0.5f) * 2 * kM;
            launch(wx, wy, h, std::cos(a) * sp + b.vx * kM * kFps, std::sin(a) * sp + b.vy * kM * kFps,
                   jet ? 0.6f + unit(w.rng) : 0.1f, d, kParcel, b.id);
        }
    }
    std::erase_if(b.wounds, [](const Wound& w) { return w.age > (w.arterial ? 45 : 20); });
}

// Body flow (2.6 on a body): the thin-film law on the sprite grid. Gravity runs down the sprite; the film's own slope
// spreads it sideways. A cell runs only once its film beats adhesion (less on skin already wetted, so new blood follows
// old paths). Blood with no body below it hangs as a bead and drips. Mobile blood wets the film, clots and dries.
std::vector<float> bodyDelta(kS * kS);
void flowBody(Body& b) {
    std::fill(bodyDelta.begin(), bodyDelta.end(), 0.f);
    std::vector<int> grew;
    for (int i : b.active) {
        Cell& c = b.cells[i];
        float total = c.v + c.f + c.c;
        if (total <= 0 && c.d <= 0) continue;
        c.age += kDt;
        // Wetting: mobile blood fills the film up to its capacity.
        float filmCap = kFilmCap * kBodyArea * kMlPerM3;
        if (c.f < filmCap && c.v > 0) {
            float w = std::min(c.v, (filmCap - c.f) * 0.2f);
            c.v -= w, c.f += w;
        }
        // Clotting and drying.
        float clot = std::min(c.v, c.v * clotRate(c.age) * kDt);
        c.v -= clot, c.c += clot;
        float dry = (c.f + c.c) * dryRate(c.age) * kDt;
        if (dry > 0) {
            float fromF = std::min(c.f, dry * 0.5f), fromC = std::min(c.c, dry * 0.5f);
            c.f -= fromF, c.c -= fromC, c.d += fromF + fromC;
        }
        if (c.v <= 1e-6f) continue;
        int x = i % kS, y = i / kS;
        float h = (c.v + c.f) / kMlPerM3 / kBodyArea;
        float pin = c.f >= filmCap * 0.9f ? kBodyPinWet : kBodyPinDry;
        // Downhill is gravity in sprite space (b.gx, b.gy): down the sprite while standing, across it when lying.
        // The cell gravity points at most strongly is the one under it; with no body there, blood hangs and drips.
        float gvx, gvy;
        b.gravityAt(i, gvx, gvy);
        int ddx = std::abs(gvx) > std::abs(gvy) ? (gvx > 0 ? 1 : -1) : 0, ddy = ddx ? 0 : (gvy > 0 ? 1 : -1);
        int ux = x + ddx, uy = y + ddy;
        bool below = b.has(ux, uy);
        if (!below) {
            if (c.v > kBeadMl) {
                float ml = std::min(c.v, kDripMl);
                c.v -= ml;
                ledger.body -= ml;
                float d = std::cbrt(6 * 0.05f / kMlPerM3 / 3.14159f);  // a 0.05 ml drop's diameter
                float wx, wy, z;
                b.dropStart(float(x), float(y), wx, wy, z);
                launch(wx, wy + (unit(rng) - 0.5f) * 3 * kM, z, b.vx * kM * kFps, b.vy * kM * kFps, 0, d, ml, b.id);
            }
            continue;
        }
        if (h < pin) continue;
        float clotFrac = c.c / std::max(1e-6f, c.v + c.f + c.c);
        float mu = viscosity(c.shear, c.age, clotFrac);
        // To each neighbour: gravity's share along that way plus the film's own slope (thin-film law).
        const int dirs[4][2] = {{0, -1}, {0, 1}, {-1, 0}, {1, 0}};
        float fastest = 0;
        for (auto [dx, dy] : dirs) {
            int nx = x + dx, ny = y + dy;
            if (!b.has(nx, ny)) continue;
            Cell& n = b.cells[ny * kS + nx];
            float hn = (n.v + n.f) / kMlPerM3 / kBodyArea;
            float drive = std::max(0.f, gvx * dx + gvy * dy) + (h - hn) / kM;
            if (drive <= 0) continue;
            float u = filmSpeed(h, mu, drive);
            fastest = std::max(fastest, u);
            float q = std::min(u * h * kM * kDt * kMlPerM3, c.v * 0.2f);
            if (dx == 0 && dy == 0) continue;
            bodyDelta[i] -= q, bodyDelta[ny * kS + nx] += q;
        }
        c.shear = h > 0 ? fastest / h : 0;
    }
    for (int i = 0; i < kS * kS; i++)
        if (bodyDelta[i] != 0) {
            b.cells[i].v = std::max(0.f, b.cells[i].v + bodyDelta[i]);
            if (bodyDelta[i] > 0) activate(b, i);
        }
}

// Feet (2.8 transfer): a foot standing in liquid on the floor soaks some up into its lowest cells; a foot carrying
// blood prints it on the floor at each step, and gives up some of what it carries.
void feet(Body& b) {
    if (b.dead || b.lying > 0.3f) return;  // a body on the floor is not standing on its feet
    float moved = std::sqrt(b.vx * b.vx + b.vy * b.vy);
    for (int f = 0; f < 2; f++) {
        // The foot's lowest row of cells (r_foot on the viewer's left, l_foot on the right).
        int lo = INT_MAX, hi = INT_MIN, row = -1;
        for (int y = 0; y < 6 && row < 0; y++)
            for (int x = 0; x < kS; x++) {
                int o = owner[y * kS + x];
                if (!b.has(x, y) || !isFoot[o] || (f == 0) != (x < 16)) continue;
                row = y, lo = std::min(lo, x), hi = std::max(hi, x);
            }
        if (row < 0) continue;
        float fx = b.ox + (lo + hi + 1) / 2.f, fy = b.oy + 2;
        // Pick up: from a pool on the floor, or from the particle blood (the blood room), which is a source: it is
        // booked as released when a foot takes it.
        int fi = floorIndex(fx, fy);
        if (fi >= 0 && fresh(floorCells[fi]) && moved > 0.5f) ripCur[fi] -= kWavePress;  // the step stirs fresh blood
        float take = 0;
        if (fi >= 0 && floorCells[fi].h > 0.3f) {
            take = std::min(floorCells[fi].h * 0.04f, 0.15f);
            floorCells[fi].h -= take;
            ledger.floorLiquid -= take;
        } else if (int n = particles::bloodNear(fx, fy, 5); n > 0) {
            take = std::min(0.04f * n, 0.15f);
            ledger.released += take;
        }
        if (take > 0) {
            ledger.body += take;
            for (int x = lo; x <= hi; x++) {
                int i = row * kS + x;
                if (!b.has(i)) continue;
                b.cells[i].v += take / (hi - lo + 1);
                activate(b, i);
                if (b.has(i + kS) && unit(rng) < 0.3f) {  // it wicks a little up the shoe
                    b.cells[i + kS].f += take * 0.02f;
                    b.cells[i].v -= take * 0.02f;
                    activate(b, i + kS);
                }
            }
        }
        // Print, every stride, alternating feet.
        b.footTravel[f] += moved;
        if (b.nextFoot != f || b.footTravel[f] < 9 || moved < 0.5f) continue;
        b.footTravel[f] = 0, b.nextFoot = 1 - f;
        float carried = 0;
        for (int x = lo; x <= hi; x++) {
            int i = row * kS + x;
            if (b.has(i)) carried += b.cells[i].v + b.cells[i].f;
        }
        if (carried < 0.05f) continue;
        float give = carried * 0.18f, alpha = std::clamp(60 + carried * 90, 60.f, 230.f);
        for (int x = lo; x <= hi; x++) {
            int i = row * kS + x;
            if (!b.has(i)) continue;
            Cell& c = b.cells[i];
            float share = (c.v + c.f) / carried * give;
            float fromV = std::min(c.v, share);
            c.v -= fromV, c.f = std::max(0.f, c.f - (share - fromV));
        }
        ledger.body -= give;
        float angle = std::atan2(b.vy, b.vx) * 57.2958f;
        stain(fx + (f == 0 ? -1 : 1), fy, f == 0 ? "print_r" : "print_l", 1, angle - 90, alpha, give);
    }
}

void stepDrops() {
    const bool fields = forces::any();
    for (Drop& p : drops) {
        if (fields) {  // the powers' force fields (px a tick^2 to m/s a tick); stasis holds a drop in the air
            float ax, ay;
            if (forces::sample(p.x / kM, p.y / kM, ax, ay)) {
                p.vx = p.vy = p.vz = 0;
                continue;
            }
            p.vx += ax * kM * kFps, p.vy += ay * kM * kFps;
        }
        // Semi-implicit Euler: quadratic drag a = -g |v| v / vt^2 (so a drop falling at vt feels no net force).
        float vt = terminal(p.d);
        float speed = std::sqrt(p.vx * p.vx + p.vy * p.vy + p.vz * p.vz);
        float k = kG * speed / (vt * vt);
        p.vx -= k * p.vx * kDt, p.vy -= k * p.vy * kDt, p.vz -= (kG + k * p.vz) * kDt;
        float nx = p.x + p.vx * kDt, ny = p.y + p.vy * kDt;
        if (solidMap.cell(int(std::floor(nx / kM / kCellPx)), int(std::floor(ny / kM / kCellPx)))) {
            float hs = std::hypot(p.vx, p.vy);
            if (hs > 0.8f) {
                // It strikes the wall: a stain where it hits, drawn at its height; a bigger one runs down the face.
                float sx = nx / kM, sy = (ny + p.z) / kM;
                char state[16];
                std::snprintf(state, sizeof state, p.ml > 0.12f && unit(rng) < 0.6f ? "run_%d" : "spot_%d", variant(4));
                if (state[0] == 's') std::snprintf(state, sizeof state, "spot_%d", variant(0));
                stain(sx, sy, state, 0.6f + std::min(0.8f, p.ml * 3), 0, 225, p.ml, true);
                ledger.airborne -= p.ml;
                p.ml = 0, p.z = -1;  // spent: removed below without an impact
                continue;
            }
            p.vx = p.vy = 0, nx = p.x, ny = p.y;  // a slow one runs down to the floor at the wall's foot
        }
        p.x = nx, p.y = ny, p.z += p.vz * kDt;
        // Another body in the way: it lands on whatever cell of it is there, so bystanders and attackers get blood
        // on them. Standing, a body is a thin upright sheet at its feet' line; lying, it is a sheet on the floor.
        float px = p.x / kM, py = p.y / kM;
        for (Body* b : bodies) {
            if (b->id == p.from || !b->placed || std::abs(px - b->ox - 16) > 24 || std::abs(py - b->oy - 16) > 40) continue;
            int cell = -1;
            if (b->lying < 0.5f) {
                if (std::abs(py - (b->oy + 2)) < 7) cell = spriteCell(*b, px, py + p.z / kM);  // a torso's depth
            } else if (p.z < 0.25f) {
                cell = spriteCell(*b, px, py);
            }
            if (cell < 0) continue;
            // A splat: most where it struck, the rest on the cells round it.
            int cx = cell % kS, cy = cell / kS, n = 0;
            for (int dy = -1; dy <= 1; dy++)
                for (int dx = -1; dx <= 1; dx++) n += b->has(cx + dx, cy + dy);
            for (int dy = -1; dy <= 1; dy++)
                for (int dx = -1; dx <= 1; dx++) {
                    if (!b->has(cx + dx, cy + dy)) continue;
                    int j = (cy + dy) * kS + cx + dx;
                    b->cells[j].v += j == cell ? p.ml * 0.5f : p.ml * 0.5f / std::max(1, n - 1);
                    activate(*b, j);
                }
            if (n == 1) b->cells[cell].v += p.ml * 0.5f;
            ledger.airborne -= p.ml, ledger.body += p.ml;
            p.ml = 0, p.z = -1;
            break;
        }
    }
    std::erase_if(drops, [](Drop& p) {
        if (p.z > 0) return false;
        if (p.ml <= 0) {  // spent on a wall or a body
            drop(p.obj);
            return true;
        }
        ledger.airborne -= p.ml;
        impact(p);
        drop(p.obj);
        return true;
    });
    // Draw: on the floor point, lifted by its height (the view is from above and in front, as the sprites).
    for (Drop& p : drops) {
        float px = p.x / kM, py = (p.y + p.z) / kM;
        if (!watched(px, py)) continue;  // nobody can see it: nothing to draw
        int tx = int(px) / kTilePx, ty = int(py) / kTilePx;
        if (tx != p.tx || ty != p.ty) {
            CByondValue t = turfAt(tx, ty);
            Byond_WriteVarByStrId(&p.obj, vars.loc, &t);
            p.tx = tx, p.ty = ty, p.shownX = p.shownY = INT_MIN;
        }
        int sx = int(std::lround(px)) - tx * kTilePx - 1, sy = int(std::lround(py)) - ty * kTilePx - 1;
        if (sx != p.shownX) writeNum(p.obj, vars.pixel_x, float(sx)), p.shownX = sx;
        if (sy != p.shownY) writeNum(p.obj, vars.pixel_y, float(sy)), p.shownY = sy;
    }
}

// The floor (2.7): liquid runs from a higher free surface to a lower one by the thin-film law (h^3 flux), once it is
// thicker than the pinning height; the explicit step clamps a flux to a quarter of the difference and of the layer.
// It clots into gel and dries; cells that have stopped leave the active list.
int floorTick = 0;
void stepFloor() {
    if (++floorTick % kFloorEvery) return;
    const float dt = kDt * kFloorEvery, dx = kCellPxF * kM;
    touched.clear();
    auto mToMl = [](float m) { return m * kFloorArea * kMlPerM3; };
    auto mlToM = [](float ml) { return ml / kMlPerM3 / kFloorArea; };
    const int nb[4] = {1, -1, fw, -fw};
    for (int i : floorActive) {
        FloorCell& c = floorCells[i];
        c.age += dt;
        float clot = c.h * clotRate(c.age) * dt;
        c.h -= clot, c.k += clot;
        ledger.floorLiquid -= clot, ledger.floorGel += clot;
        float dry = std::min(c.k, c.k * dryRate(c.age) * dt * 0.5f);
        c.k -= dry, c.s += dry;
        ledger.floorGel -= dry, ledger.floorDry += dry;
        if (c.h < mToMl(0.05e-3f) && c.h > 0) {  // a thin film left behind dries in place
            float t = std::min(c.h, c.h * dryRate(c.age + 30) * dt + 0.001f);
            c.h -= t, c.s += t;
            ledger.floorLiquid -= t, ledger.floorDry += t;
        }
        // Fire boils it (fire::heatAt, as water): liquid goes off as vapour at 1.5 ml a second per unit of heat,
        // leaving a fifth of it baked on as dark residue; it bubbles and steams while it does.
        if (c.h > 0) {
            float cx = (i % fw + 0.5f) * kCellPxF, cy = (i / fw + 0.5f) * kCellPxF;
            float heat = fire::heatAt(cx, cy);
            if (heat > 0) {
                float off = std::min(c.h, std::min(heat, 2.f) * 1.5f * dt);
                c.h -= off, c.s += off * 0.2f;
                ledger.floorLiquid -= off, ledger.floorDry += off * 0.2f, ledger.boiled += off * 0.8f;
                if (unit(rng) < heat * 0.04f) vapor::spawn(cx, cy, kVapor, 0.5f);
                if (unit(rng) < heat * 0.03f) particles::bubbleAt(cx, cy, Rgb{208, 136, 144});
            }
        }
        touched.push_back(i);
        float h = mlToM(c.h);
        if (h < kFloorPin) continue;
        float H = h + mlToM(c.k + c.s) * 0.3f;  // gel and dried blood raise the bed a little
        float mu = viscosity(0, c.age, c.k / std::max(1e-6f, c.h + c.k));
        for (int k = 0; k < 4; k++) {
            int j = i + nb[k];
            if (j < 0 || j >= fw * fh || (k < 2 && (j / fw != i / fw)) || floorSolid(j)) continue;
            FloorCell& n = floorCells[j];
            float hn = mlToM(n.h), Hn = hn + mlToM(n.k + n.s) * 0.3f;
            if (Hn >= H) continue;
            float u = filmSpeed(h, mu, (H - Hn) / dx);
            float q = mToMl(u * h * dt / dx * 1.0f);
            q = std::min({q, mToMl(H - Hn) * 0.25f, c.h * 0.25f});
            if (q <= 0) continue;
            floorDelta[i] -= q, floorDelta[j] += q;
            touched.push_back(j);
        }
    }
    for (int i : touched)
        if (floorDelta[i] != 0) {
            floorCells[i].h = std::max(0.f, floorCells[i].h + floorDelta[i]);
            floorDelta[i] = 0;
            floorActivate(i);
        }
    // Waves: one Elias step over the fresh cells (neighbours that are not fresh count as flat).
    waveCells.clear();
    for (int i : floorActive)
        if (fresh(floorCells[i])) waveCells.push_back(i);
        else if (ripCur[i] != 0 || ripPrev[i] != 0) ripCur[i] = ripPrev[i] = 0;
    waveNext.resize(waveCells.size());
    for (size_t k = 0; k < waveCells.size(); k++) {
        int i = waveCells[k];
        auto at = [&](int j) { return j >= 0 && j < fw * fh && fresh(floorCells[j]) ? ripCur[j] : 0.f; };
        float sum = at(i - 1) * (i % fw > 0) + at(i + 1) * (i % fw < fw - 1) + at(i - fw) + at(i + fw);
        waveNext[k] = (sum / 2 - ripPrev[i]) * kWaveDamp;
    }
    for (size_t k = 0; k < waveCells.size(); k++) {
        int i = waveCells[k];
        ripPrev[i] = ripCur[i], ripCur[i] = waveNext[k];
    }
    // Leave the active list once nothing can change: no liquid left to run or clot.
    std::erase_if(floorActive, [&](int i) {
        FloorCell& c = floorCells[i];
        if (c.h > 1e-4f || c.k > 1e-3f) return false;
        c.active = false;
        return true;
    });
}

void drawBodies() {
    for (Body* b : bodies) {
        if (!watched(b->ox + 16, b->oy + 16)) continue;  // nobody can see it: drawn (and settled) when someone can
        for (int i : b->active) showCell(*b, i);
        // A cell leaves the active list when it holds only dried blood (its look no longer changes).
        std::erase_if(b->active, [&](int i) {
            Cell& c = b->cells[i];
            if (c.v > 1e-5f || c.f > 1e-5f || c.c > 1e-5f || c.mark) return false;
            c.active = false;
            return true;
        });
    }
}


// Fire on bodies: every kHeatEvery ticks each cell of a burnable body takes the fire's heat where it is (fire::heatAt
// at its floor point, fading with height above the floor: flames rise from the floor, so legs burn first). Heat chars
// the skin (full black after ~8 s at heat 1) and boils the blood on it off as vapour.
constexpr int kHeatEvery = 6;
int heatTick = 0;
void heatBodies() {
    if (++heatTick % kHeatEvery) return;
    const float dt = kDt * kHeatEvery;
    for (Body* b : bodies) {
        if (!b->placed) continue;
        if (fire::heatAt(b->ox + 16, b->oy + 2) <= 0 && fire::heatAt(b->ox + 16, b->oy + 16) <= 0 &&
            fire::heatAt(b->ox + 4, b->oy + 8) <= 0 && fire::heatAt(b->ox + 28, b->oy + 8) <= 0)
            continue;  // no fire within reach of it
        float exposure = 0;
        for (int i = 0; i < kS * kS; i++) {
            if (!b->mask[i]) continue;
            float x, y;
            b->toWorld(i % kS + 0.5f, i / kS + 0.5f, x, y);
            float ground = (1 - b->lying) * (b->oy + 2) + b->lying * y;
            float heat = fire::heatAt(x, ground) * std::exp(-std::max(0.f, y - ground + b->lift) / 18);
            if (heat < 0.02f) continue;
            Cell& c = b->cells[i];
            if (b->burnable) c.burn = std::min(1.f, c.burn + heat * dt / 8), exposure += heat;
            float liquid = c.v + c.f;
            if (liquid > 0) {
                float off = std::min(liquid, heat * 0.5f * dt);
                float fromV = std::min(c.v, off);
                c.v -= fromV, c.f -= off - fromV;
                c.d += off * 0.2f;
                ledger.boiled += off * 0.8f;
                if (unit(rng) < heat * 0.02f) {
                    float wx, wy, z;
                    b->dropStart(float(i % kS), float(i / kS), wx, wy, z);
                    vapor::spawn(wx / kM, wy / kM + z / kM, kVapor, 0.4f);
                }
            }
            activate(*b, i);
        }
        // Fire hurts what it chars (the players are hurt by fire.cpp instead, which knows whose fire it is): about
        // 10 health a second for a body standing in a fire, at most 15.
        if (exposure > 0 && !b->piece && !b->dead) {
            CByondValue arg = num(std::min(15 * dt, exposure * 0.0025f * dt * 10)), ret;
            Byond_CallProcByStrId(&b->mob, procBurned, &arg, 1, &ret);
        }
    }
}

// --- Pieces: severed parts, thrown and falling ---
constexpr float kGpx = kG / kM;  // gravity in px a second^2
void pieceTransform(Body& p) {
    float r = p.angle * 0.0174533f, a = std::cos(r), bb = -std::sin(r), d = std::sin(r), e = std::cos(r);
    float qx = p.cxs - 16, qy = p.cys - 16;  // turned about its own centre
    p.setTransform(a, bb, qx - a * qx - bb * qy, d, e, qy - d * qx - e * qy);
    p.lying = 1;
}

void stepPieces() {
    for (Body* p : bodies) {
        if (!p->piece) continue;
        if (forces::any()) {  // fields push pieces too (a pull wakes a resting one); stasis holds them
            float ax, ay;
            if (forces::sample(p->px, p->py, ax, ay)) {
                p->pvx = p->pvy = p->pvz = 0;
                continue;
            }
            if (ax * ax + ay * ay > 1e-3f) p->resting = false, p->pvx += ax * kFps, p->pvy += ay * kFps;
        }
        if (!p->resting) {
            float dt = kDt;
            p->pvz -= kGpx * dt;
            p->lift += p->pvz * dt;
            float nx = p->px + p->pvx * dt, ny = p->py + p->pvy * dt;
            if (solidMap.cell(int(std::floor(nx / kCellPx)), int(std::floor(p->py / kCellPx)))) p->pvx *= -0.4f, nx = p->px;
            if (solidMap.cell(int(std::floor(nx / kCellPx)), int(std::floor(ny / kCellPx)))) p->pvy *= -0.4f, ny = p->py;
            p->px = nx, p->py = ny;
            p->angle += p->spin * dt;
            if (p->lift <= 0) {
                p->lift = 0;
                if (p->pvz < -40) {  // a bounce
                    p->pvz = -p->pvz * 0.3f, p->spin *= 0.6f, p->pvx *= 0.6f, p->pvy *= 0.6f;
                } else {             // sliding to a stop
                    p->pvz = 0, p->pvx *= 0.85f, p->pvy *= 0.85f, p->spin *= 0.85f;
                    if (std::hypot(p->pvx, p->pvy) < 3 && std::abs(p->spin) < 10) p->resting = true;
                }
            }
            p->vx = p->pvx * dt, p->vy = p->pvy * dt;
        } else {
            p->vx = p->vy = 0;
        }
        p->ox = p->px - p->cxs, p->oy = p->py - p->cys;
        pieceTransform(*p);
        p->placed = true;
        // Draw: the sprite's corner, lifted by its height; the turn when it changes by a degree.
        float drawY = p->oy + p->lift;
        int tx = int(std::floor((p->ox + 16) / kTilePx)), ty = int(std::floor((drawY + 16) / kTilePx));
        if (tx != p->tx || ty != p->ty) {
            CByondValue t = turfAt(tx, ty);
            Byond_WriteVarByStrId(&p->mob, vars.loc, &t);
            p->tx = tx, p->ty = ty, p->shownX = p->shownY = INT_MIN;
        }
        int sx = int(std::lround(p->ox - tx * kTilePx)), sy = int(std::lround(drawY - ty * kTilePx));
        if (sx != p->shownX) writeNum(p->mob, vars.pixel_x, float(sx)), p->shownX = sx;
        if (sy != p->shownY) writeNum(p->mob, vars.pixel_y, float(sy)), p->shownY = sy;
        int deg = int(std::lround(p->angle));
        if (deg != p->shownAngle) {
            CByondValue m[6] = {num(p->ta), num(p->tb), num(p->tc), num(p->td), num(p->te), num(p->tf)}, ret;
            Byond_CallProcByStrId(&p->mob, procPose, m, 6, &ret);
            p->shownAngle = deg;
        }
    }
}

// The cells of `parts` a body still has.
std::vector<int> cellsOf(const Body& b, const std::vector<std::string>& parts) {
    std::vector<int> out;
    for (int i = 0; i < kS * kS; i++)
        if (b.mask[i] && std::find(parts.begin(), parts.end(), partNames[owner[i]]) != parts.end()) out.push_back(i);
    return out;
}

// Cells of `b` next to any of `cut` (which it no longer has): where it was attached.
std::vector<int> seam(const Body& b, const std::vector<uint8_t>& cut) {
    std::vector<int> out;
    for (int i = 0; i < kS * kS; i++) {
        if (!b.mask[i]) continue;
        int x = i % kS, y = i / kS;
        for (auto [dx, dy] : {std::pair{1, 0}, {-1, 0}, {0, 1}, {0, -1}}) {
            int nx = x + dx, ny = y + dy;
            if (nx >= 0 && ny >= 0 && nx < kS && ny < kS && cut[ny * kS + nx]) {
                out.push_back(i);
                break;
            }
        }
    }
    return out;
}

// Opens a seam as a raw wound: its cells marked open, an arterial bleed at its middle, blood leaving along (nx, ny).
void openSeam(Body& b, const std::vector<int>& cells, float nx, float ny, float flow) {
    if (cells.empty()) return;
    for (int i : cells) b.cells[i].mark = 2, activate(b, i);
    int mid = cells[cells.size() / 2];
    float l = std::max(1e-3f, std::hypot(nx, ny));
    addWound(b, mid % kS, mid / kS, nx / l, ny / l, flow, true);
}
}  // namespace

// ================================================================== API
void init(const CByondValue& pool, const CByondValue& stainT, const CByondValue& dropT, const CByondValue& bulletT,
          const std::string& ownerMap, const std::vector<std::string>& parts) {
    poolType = pool, stainType = stainT, dropType = dropT, bulletType = bulletT;
    procPixel = Byond_AddGetStrId("blood_pixel");
    procPlace = Byond_AddGetStrId("place");
    procWound = Byond_AddGetStrId("wounded");
    procImpact = Byond_AddGetStrId("hit_wall");
    procPose = Byond_AddGetStrId("pose");
    procBurned = Byond_AddGetStrId("burned");
    partCount = std::min(int(parts.size()), 16);
    for (int p = 0; p < partCount; p++) {
        partNames[p] = parts[p];
        isFoot[p] = parts[p] == "r_foot" || parts[p] == "l_foot";
    }
    torsoPart = -1, hitOrder.clear();
    for (const char* n : {"r_hand", "l_hand", "head", "r_arm", "l_arm", "chest", "groin", "r_foot", "l_foot", "r_calf", "l_calf",
                          "r_leg", "l_leg"})
        for (int p = 0; p < partCount; p++)
            if (partNames[p] == n) hitOrder.push_back(p);
    for (int p = 0; p < partCount; p++)
        if (partNames[p] == "chest") torsoPart = p;
    ragdoll::init(parts);
    for (int i = 0; i < kS * kS; i++) {
        char ch = i < int(ownerMap.size()) ? ownerMap[i] : '.';
        owner[i] = ch >= 'a' && ch < 'a' + partCount ? int8_t(ch - 'a') : int8_t(-1);
    }
    fw = solidMap.w * kTilePx / kCellPxF, fh = solidMap.h * kTilePx / kCellPxF;
    floorCells.assign(size_t(fw) * fh, FloorCell{});
    ripCur.assign(size_t(fw) * fh, 0.f);
    ripPrev.assign(size_t(fw) * fh, 0.f);
    floorDelta.assign(size_t(fw) * fh, 0.f);
}

void addBody(const CByondValue& mob, bool burnable) {
    u4c id = uid(&mob);
    if (bodyOf(id)) return;
    Body* b = new Body;
    for (int i = 0; i < kS * kS; i++) b->mask[i] = owner[i] >= 0;
    float weight[16] = {}, sum = 0;
    for (int i = 0; i < kS * kS; i++)
        if (owner[i] >= 0) {
            float w = partNames[owner[i]] == "chest" || partNames[owner[i]] == "groin" ? 2.f : 1.f;
            weight[owner[i]] += w, sum += w;
        }
    for (int k = 0; k < partCount; k++) b->partVol[k] = sum > 0 ? 5000 * weight[k] / sum : 0;
    b->burnable = burnable;
    b->mob = mob;
    ByondValue_IncRef(&b->mob);
    b->id = id;
    bodies.push_back(b);
}

void removeBody(const CByondValue& mob) {
    u4c id = uid(&mob);
    for (size_t k = 0; k < bodies.size(); k++)
        if (bodies[k]->id == id) {
            Body* b = bodies[k];
            for (int i = 0; i < kS * kS; i++) {
                const Cell& c = b->cells[i];
                ledger.lost += c.v + c.f + c.c + c.d;  // its blood goes with it
                if (c.made) ByondValue_DecRef(&b->cells[i].obj);
            }
            ByondValue_DecRef(&b->mob);
            delete b;
            bodies.erase(bodies.begin() + k);
            return;
        }
}

std::string cut(const CByondValue& attacker, const CByondValue& target, float mx, float my, float reach) {
    Body* b = bodyOf(uid(&target));
    CByondPixLoc a;
    if (!b || !b->placed || b->shielded || !Byond_BoundPixLoc(&attacker, 0, &a) || a.z == 0) return "";
    float cx = b->ox + 16, cy = b->oy + 16, ax = a.x - 1, ay = a.y - 1;
    if (std::hypot(cx - ax, cy - ay) > reach) return "";
    // The mouse's pixel on the body (a pixel's slack, so the edge of a limb still counts).
    int hitCell = -1;
    for (int r = 0; r <= 1 && hitCell < 0; r++)
        for (int dy = -r; dy <= r && hitCell < 0; dy++)
            for (int dx = -r; dx <= r && hitCell < 0; dx++) hitCell = spriteCell(*b, mx - 1 + dx, my - 1 + dy);
    if (hitCell < 0) return "";
    int x = hitCell % kS, y = hitCell / kS;
    // The slash runs across the line from the attacker, tilted at random: a graze (2.1), one elongated mark.
    float toward = std::atan2(cy - ay, cx - ax);
    float slash = toward + 1.5708f + (unit(rng) - 0.5f) * 0.9f;
    float sx = std::cos(slash), sy = std::sin(slash);
    int len = 3 + int(unit(rng) * 3);
    for (int t = -len; t <= len; t++) {
        int px = int(std::lround(x + sx * t)), py = int(std::lround(y + sy * t));
        if (!b->has(px, py)) continue;
        Cell& c = b->cells[py * kS + px];
        c.mark = std::abs(t) < len - 1 ? 2 : 1;
        activate(*b, py * kS + px);
    }
    // A cut seeps along its length and gushes a little; deep in a limb it can nick an artery.
    float nx = (cx - ax), ny = (cy - ay), nl = std::max(1e-3f, std::hypot(nx, ny));
    bool arterial = unit(rng) < arteryChance(owner[hitCell]) * 0.6f;
    ragdoll::hit(b->id, x + 0.5f, y + 0.5f, nx / nl, ny / nl, 0.5f, true);
    spatter(*b, x, y, 5, std::atan2(-ny, -nx), 0.9f, 1.5f, 4);  // cast-off, back toward the attacker
    addWound(*b, x, y, -nx / nl, -ny / nl, arterial ? 6 : 0.6f + unit(rng) * 1.4f, arterial);
    for (int t = -len + 1; t < len; t += 2) {
        int px = int(std::lround(x + sx * t)), py = int(std::lround(y + sy * t));
        if (b->has(px, py))
            addWound(*b, px, py, -nx / nl, -ny / nl, 0.25f + unit(rng) * 0.3f, false);
    }
    CByondValue args[3] = {num(float(arterial)), num(arterial ? 18.f : 8.f), str("cut")}, ret;
    Byond_CallProcByStrId(&b->mob, procWound, args, 3, &ret);
    return partNames[owner[hitCell]];
}

bool blunt(const CByondValue& attacker, const CByondValue& target, float mx, float my, float reach, std::string& part,
           float& hx, float& hy, float& angle) {
    Body* b = bodyOf(uid(&target));
    CByondPixLoc a;
    if (!b || !b->placed || b->shielded || !Byond_BoundPixLoc(&attacker, 0, &a) || a.z == 0) return false;
    float cx = b->ox + 16, cy = b->oy + 16, ax = a.x - 1, ay = a.y - 1;
    if (std::hypot(cx - ax, cy - ay) > reach) return false;
    int hit = -1;
    for (int r = 0; r <= 1 && hit < 0; r++)
        for (int dy = -r; dy <= r && hit < 0; dy++)
            for (int dx = -r; dx <= r && hit < 0; dx++) hit = spriteCell(*b, mx - 1 + dx, my - 1 + dy);
    if (hit < 0) return false;
    int x = hit % kS, y = hit / kS, o = owner[hit];
    // A bruise: the cells of the same part within 2 px.
    for (int dy = -2; dy <= 2; dy++)
        for (int dx = -2; dx <= 2; dx++) {
            int px = x + dx, py = y + dy;
            if (!b->has(px, py) || owner[py * kS + px] != o || dx * dx + dy * dy > 5) continue;
            Cell& c = b->cells[py * kS + px];
            if (c.mark == 0) c.mark = 3;
            activate(*b, py * kS + px);
        }
    // A blow on blood already there throws it: impact spatter, mostly back toward the attacker and out to the sides,
    // more the bloodier the spot (an open wound counts as a lot).
    float wet = 0;
    for (int dy = -3; dy <= 3; dy++)
        for (int dx = -3; dx <= 3; dx++) {
            int px = x + dx, py = y + dy;
            if (px < 0 || py < 0 || px >= kS || py >= kS) continue;
            const Cell& c = b->cells[py * kS + px];
            wet += c.v + c.f + (c.mark == 2 ? 1.5f : 0);
        }
    if (wet > 0.3f) {
        int n = std::min(40, 6 + int(wet * 6));
        float back = std::atan2(ay - cy, ax - cx);
        spatter(*b, x, y, n * 2 / 3, back, 1.2f, 2.5f, 8.5f);
        spatter(*b, x, y, n / 3, back + 3.14159f, 1.4f, 1.5f, 5);
    }
    // Skin over bone splits: a laceration, now and then.
    bool lacerated = unit(rng) < 0.45f;
    if (lacerated) {
        b->cells[hit].mark = 2;
        float nx = cx - ax, ny = cy - ay, nl = std::max(1e-3f, std::hypot(nx, ny));
        addWound(*b, x, y, -nx / nl, -ny / nl, 0.3f + unit(rng) * 0.6f, false);
    }
    {
        float nx = cx - ax, ny = cy - ay, nl = std::max(1e-3f, std::hypot(nx, ny));
        ragdoll::hit(b->id, x + 0.5f, y + 0.5f, nx / nl, ny / nl, 1.8f, lacerated);  // a blow rocks a ragdoll hard
    }
    part = partNames[o];
    hx = float(x), hy = float(y);
    angle = std::atan2(cy - ay, cx - ax) * 57.2958f;
    CByondValue args[3] = {num(0), num(lacerated ? 9.f : 6.f), str("blunt")}, ret;
    Byond_CallProcByStrId(&b->mob, procWound, args, 3, &ret);
    return true;
}

// Spray aimed at everyone within reach px of body b's cell (cx, cy): per bystander, n heavy parcels launched so that,
// flying ballistically with drag, they arrive at body height. Their horizontal speed is set by the distance, then the
// vertical one so the drop is between knee and shoulder height (0.3-1.5 m) when it gets there.
void splashBystanders(Body& b, int cx, int cy, int n, float reach) {
    float wx, wy, z0;
    b.dropStart(float(cx), float(cy), wx, wy, z0);
    for (Body* o : bodies) {
        if (o == &b || !o->placed || o->piece) continue;
        float tx = (o->ox + 16) * kM, ty = (o->lying < 0.5f ? o->oy + 2 : o->oy + 16) * kM;
        float dist = std::hypot(tx - wx, ty - wy);
        if (dist > reach * kM || dist < 0.05f) continue;
        float aim = std::atan2(ty - wy, tx - wx);
        for (int k = 0; k < n && total(b) > 0.6f; k++) {
            float vh = 4.5f + unit(rng) * 2.5f, t = dist / vh;
            float zt = o->lying < 0.5f ? 0.3f + unit(rng) * 1.2f : 0.05f;
            float vz = (zt - z0 + kG * t * t / 2) / t;
            vh *= 1.12f;  // what drag takes on the way
            float a = aim + (unit(rng) - 0.5f) * 0.12f;
            launch(wx, wy, z0, std::cos(a) * vh, std::sin(a) * vh, vz, 0.003f, 0.6f, b.id);
            drain(b, -1, 0.6f), ledger.released += 0.6f;
        }
    }
}

// Moves `cells` of body b into a new piece (pieceObj): their blood, marks and wounds go with them, and each part's
// blood goes in proportion to how much of it went; the piece is thrown (force 0: drops, 1: a blast) and both cut faces
// open as arterial wounds. With newVisuals, the moved cells' blood pixels stay with b's limbs (a dynamic cut: DM gives
// the piece copies of the limbs, masked) and the piece draws its own; else they go with the limbs DM moves.
Body* severCells(Body* b, const std::vector<int>& cells, const CByondValue& pieceObj, float force, bool torso, bool newVisuals) {
    Body* p = new Body;
    std::fill(std::begin(p->mask), std::end(p->mask), 0);
    std::vector<uint8_t> cut(kS * kS, 0);
    int perPart[16] = {}, moved[16] = {};
    for (int i = 0; i < kS * kS; i++)
        if (b->mask[i]) perPart[owner[i]]++;
    float sx = 0, sy = 0;
    for (int i : cells) {
        cut[i] = 1;
        moved[owner[i]]++;
        p->mask[i] = 1;
        p->cells[i] = b->cells[i];
        p->cells[i].active = false;
        if (newVisuals) {  // b's pixel stays in b's limb (masked away there); the piece will make its own
            if (p->cells[i].made) ByondValue_DecRef(&p->cells[i].obj);
            p->cells[i].made = false, p->cells[i].shown = -1, p->cells[i].obj = CByondValue{};
        }
        b->cells[i] = Cell{};
        b->mask[i] = 0;
        activate(*p, i);
        sx += i % kS + 0.5f, sy += i / kS + 0.5f;
    }
    for (int k = 0; k < partCount; k++)
        if (moved[k]) {
            float share = b->partVol[k] * moved[k] / std::max(1, perPart[k]);
            p->partVol[k] = share, b->partVol[k] -= share;
        }
    p->cxs = sx / cells.size(), p->cys = sy / cells.size();
    for (Wound& w : b->wounds)
        if (cut[w.y * kS + w.x]) p->wounds.push_back(w);
    std::erase_if(b->wounds, [&](const Wound& w) { return cut[w.y * kS + w.x]; });
    p->mob = pieceObj;
    ByondValue_IncRef(&p->mob);
    p->id = uid(&pieceObj);
    p->piece = true, p->burnable = true, p->dead = true;
    // Where it starts: where it was on the body, its floor point under it (standing: the feet' line) and its height.
    float wx, wy;
    b->toWorld(p->cxs, p->cys, wx, wy);
    float ground = (1 - b->lying) * (b->oy + 2) + b->lying * wy;
    p->px = wx, p->py = ground + (unit(rng) - 0.5f) * 2, p->lift = std::max(0.f, wy - ground);
    p->angle = std::atan2(b->td, b->ta) * 57.2958f;
    float bx, by;
    b->toWorld(16, 16, bx, by);
    float away = std::atan2(wy - by, wx - bx) + (unit(rng) - 0.5f) * 0.9f;
    if (std::hypot(wy - by, wx - bx) < 2) away = unit(rng) * 6.2832f;
    float speed = (0.4f + force * (2.5f + unit(rng) * 3.5f)) / kM;
    p->pvx = std::cos(away) * speed + b->vx * kFps, p->pvy = std::sin(away) * speed + b->vy * kFps;
    p->pvz = (0.3f + force * (2.5f + unit(rng) * 2.5f)) / kM;
    p->spin = (unit(rng) - 0.5f) * (force > 0 ? 1440 : 360);
    p->ox = p->px - p->cxs, p->oy = p->py - p->cys;
    pieceTransform(*p);
    p->placed = true;
    // The stump and the piece's cut end are raw, and an artery bleeds from each; blood bursts from the cut. A torso
    // piece is mostly open body: its cut end pours. A blast tears everything wider.
    std::vector<uint8_t> kept(kS * kS);
    for (int i = 0; i < kS * kS; i++) kept[i] = b->mask[i];
    std::vector<int> stump = seam(*b, cut), end = seam(*p, kept);
    float blast = force > 0 ? 1.6f : 1;
    openSeam(*b, stump, wx - bx, wy - by, (8 + unit(rng) * 4) * blast);
    openSeam(*p, end, bx - wx, by - wy, torso ? 25 + unit(rng) * 10 : 3 * blast * blast);
    if (!stump.empty())
        spatter(*b, stump[stump.size() / 2] % kS, stump[stump.size() / 2] / kS, force > 0 ? 14 : 8, away, 1.3f, 1.5f, 6);
    bodies.push_back(p);
    return p;
}

bool sever(const CByondValue& mob, const std::vector<std::string>& parts, const CByondValue& pieceObj, float force) {
    Body* b = bodyOf(uid(&mob));
    if (!b || !b->placed) return false;
    std::vector<int> cells = cellsOf(*b, parts);
    if (cells.empty()) return false;
    bool torso = std::find(parts.begin(), parts.end(), "chest") != parts.end() ||
                 std::find(parts.begin(), parts.end(), "groin") != parts.end();
    severCells(b, cells, pieceObj, force, torso, false);
    return true;
}

// The limbs a dynamic cut can go through (upper arm, thigh, calf: the hands and feet are too small to cut in two), and
// what hangs below each, which falls with what is cut off.
const char* const kCuttable[] = {"r_arm", "l_arm", "r_leg", "l_leg", "r_calf", "l_calf"};
std::vector<std::string> below(const std::string& part) {
    if (part == "r_arm") return {"r_hand"};
    if (part == "l_arm") return {"l_hand"};
    if (part == "r_leg") return {"r_calf", "r_foot"};
    if (part == "l_leg") return {"l_calf", "l_foot"};
    if (part == "r_calf") return {"r_foot"};
    if (part == "l_calf") return {"l_foot"};
    return {};
}

std::string cutLimb(const CByondValue& mob, float x0, float y0, float x1, float y1, const CByondValue& pieceObj,
                    float& hx, float& hy, float& angle) {
    Body* b = bodyOf(uid(&mob));
    if (!b || !b->placed) return "";
    // The slash in sprite space (the body may be turned): where along it it first crosses a limb that can be cut.
    float sx0, sy0, sx1, sy1;
    b->toSprite(x0 - 1, y0 - 1, sx0, sy0);
    b->toSprite(x1 - 1, y1 - 1, sx1, sy1);
    float len = std::hypot(sx1 - sx0, sy1 - sy0);
    if (len < 1) return "";
    float dx = (sx1 - sx0) / len, dy = (sy1 - sy0) / len;
    int part = -1;
    float px = 0, py = 0;
    for (float t = 0; t <= len && part < 0; t += 0.5f) {
        int cx = int(std::floor(sx0 + dx * t)), cy = int(std::floor(sy0 + dy * t));
        if (!b->has(cx, cy)) continue;
        for (const char* c : kCuttable)
            if (partNames[owner[cy * kS + cx]] == c && b->cuts[owner[cy * kS + cx]] < kMaxCuts) {
                part = owner[cy * kS + cx], px = sx0 + dx * t, py = sy0 + dy * t;
                break;
            }
    }
    if (part < 0) return "";
    // The cut line runs along the slash; the side cut off is the one away from the body (limbs hang down: lower).
    float nx = -dy, ny = dx;
    if (ny > 0) nx = -nx, ny = -ny;
    if (std::abs(ny) < 0.2f) {  // a slash along the limb: cut across it instead
        nx = 0, ny = -1;
    }
    std::vector<int> cells;
    std::vector<std::string> hanging = below(partNames[part]);
    for (int i = 0; i < kS * kS; i++) {
        if (!b->mask[i]) continue;
        const std::string& n = partNames[owner[i]];
        bool beyond = owner[i] == part && ((i % kS + 0.5f - px) * nx + (i / kS + 0.5f - py) * ny) > 0;
        if (beyond || std::find(hanging.begin(), hanging.end(), n) != hanging.end()) cells.push_back(i);
    }
    if (cells.empty()) return "";
    b->cuts[part]++;
    severCells(b, cells, pieceObj, 0.15f, false, true);
    hx = px, hy = py, angle = std::atan2(ny, nx) * 57.2958f;
    return partNames[part];
}
// A slice clean through a body (or a piece) along the line (x0, y0)-(x1, y1), world px: the side with less of the body
// falls as a new piece (pieceObj). Every part the line divides is masked on both sides by DM (out: split), the parts
// wholly on the falling side move to the piece (out: whole). A limb takes at most kMaxSlices masks; a shielded body,
// none unless pierce. False if the line misses or only grazes it.
constexpr int kMaxSlices = 6;
bool slice(const CByondValue& mob, float x0, float y0, float x1, float y1, const CByondValue& pieceObj, float force,
           bool pierce, float& hx, float& hy, float& angle, std::vector<std::string>& split, std::vector<std::string>& whole) {
    Body* b = bodyOf(uid(&mob));
    if (!b || !b->placed || (b->shielded && !pierce)) return false;
    float sx0, sy0, sx1, sy1;
    b->toSprite(x0 - 1, y0 - 1, sx0, sy0);
    b->toSprite(x1 - 1, y1 - 1, sx1, sy1);
    float len = std::hypot(sx1 - sx0, sy1 - sy0);
    if (len < 1) return false;
    float dx = (sx1 - sx0) / len, dy = (sy1 - sy0) / len, nx = -dy, ny = dx;
    // Which side each cell is on, and whether the segment really passes through the body (not just its line).
    int side[2] = {}, perPart[2][16] = {};
    bool crosses = false;
    std::vector<int> face;  // the cells the cut passes through: where the blood sprays from
    for (int i = 0; i < kS * kS; i++) {
        if (!b->mask[i]) continue;
        float cx = i % kS + 0.5f - sx0, cy = i / kS + 0.5f - sy0;
        float along = cx * dx + cy * dy, across = cx * nx + cy * ny;
        int s = across > 0;
        side[s]++, perPart[s][owner[i]]++;
        if (std::abs(across) < 0.8f && along >= -1 && along <= len + 1) crosses = true, face.push_back(i);
    }
    if (!crosses || side[0] < 6 || side[1] < 6) return false;
    int fall = side[1] < side[0] ? 1 : 0;
    for (int k = 0; k < partCount; k++)
        if (perPart[0][k] && perPart[1][k] && b->cuts[k] >= kMaxSlices) return false;  // no more masks on it
    std::vector<int> cells;
    for (int i = 0; i < kS * kS; i++) {
        if (!b->mask[i]) continue;
        float across = (i % kS + 0.5f - sx0) * nx + (i / kS + 0.5f - sy0) * ny;
        if ((across > 0) == bool(fall)) cells.push_back(i);
    }
    bool torso = false;
    for (int k = 0; k < partCount; k++) {
        if (!perPart[fall][k]) continue;
        const std::string& n = partNames[k];
        if (perPart[1 - fall][k]) split.push_back(n), b->cuts[k]++;
        else whole.push_back(n);
        if (n == "chest" || n == "groin") torso = true;
    }
    // The mask's edge through the point of the line nearest the sprite's middle; the cut-off side toward the fall.
    float t = (16 - sx0) * dx + (16 - sy0) * dy;
    hx = sx0 + dx * t, hy = sy0 + dy * t;
    angle = std::atan2(fall ? ny : -ny, fall ? nx : -nx) * 57.2958f;
    Body* p = severCells(b, cells, pieceObj, force, torso, true);
    // Blood: it sprays from all along both cut faces, out of the cut, and over whoever stands near.
    float out = std::atan2(fall ? ny : -ny, fall ? nx : -nx);  // sprite space: from the kept side toward the fall
    for (size_t k = 0; k < face.size(); k += 2) {
        int cx = face[k] % kS, cy = face[k] / kS;
        spatter(*b, cx, cy, 5, out, 1.2f, 1.5f, 7.5f);
        spatter(*p, cx, cy, 4, out + 3.1416f, 1.2f, 1.5f, 7.5f);
    }
    if (!face.empty()) splashBystanders(*b, face[face.size() / 2] % kS, face[face.size() / 2] / kS, 10, 2.5f * kTilePx);
    return true;
}

bool destroy(const CByondValue& mob, const std::vector<std::string>& parts) {
    Body* b = bodyOf(uid(&mob));
    if (!b || !b->placed) return false;
    std::vector<int> cells = cellsOf(*b, parts);
    if (cells.empty()) return false;
    std::vector<uint8_t> cut(kS * kS, 0);
    float sx = 0, sy = 0;
    for (int i : cells) cut[i] = 1, sx += i % kS, sy += i / kS;
    int cx = int(sx / cells.size()), cy = int(sy / cells.size());
    // The blast: a dense spray all round from its middle, fast enough to reach the walls, and bits of it as gore on
    // the floor around.
    spatter(*b, cx, cy, 70, 0, 3.1416f, 1.5f, 9.5f);
    splashBystanders(*b, cx, cy, 18, 3 * kTilePx);
    float wx, wy;
    b->toWorld(cx + 0.5f, cy + 0.5f, wx, wy);
    float ground = (1 - b->lying) * (b->oy + 2) + b->lying * wy;
    for (int k = 0; k < 14; k++) {
        float a = unit(rng) * 6.2832f, r = 4 + unit(rng) * 36;
        char state[16];
        std::snprintf(state, sizeof state, "spines_%d", variant(2));
        stain(wx + std::cos(a) * r, ground + std::sin(a) * r * 0.7f, state, 0.7f + unit(rng) * 0.7f, unit(rng) * 360, 235, 1);
        ledger.released += 1, drain(*b, -1, 1);
    }
    for (int i : cells) {
        Cell& c = b->cells[i];
        ledger.lost += c.v + c.f + c.c + c.d;  // what was on it is part of the spray now
        if (c.made) ByondValue_DecRef(&c.obj);  // its limb is deleted by DM
        c = Cell{};
        b->mask[i] = 0;
    }
    std::erase_if(b->wounds, [&](const Wound& w) { return cut[w.y * kS + w.x]; });
    float bx, by;
    b->toWorld(16, 16, bx, by);
    openSeam(*b, seam(*b, cut), wx - bx, wy - by, 10 + unit(rng) * 4);
    return true;
}

bool catchFire(float x, float y, u4c exclude, u4c& body, int& cell) {
    for (Body* b : bodies) {
        if (!b->placed || b->id == exclude) continue;  // anyone's body but the flame's owner
        int c = spriteCell(*b, x, y);
        if (c >= 0) {
            body = b->id, cell = c;
            return true;
        }
    }
    return false;
}

bool cellWorld(u4c id, int cell, float& x, float& y) {
    Body* b = bodyOf(id);
    if (!b || !b->placed || !b->has(cell)) return false;
    b->toWorld(cell % kS + 0.5f, cell / kS + 0.5f, x, y);
    y += b->lift;
    return true;
}

void scorch(u4c id, int cell, float amount) {
    Body* b = bodyOf(id);
    if (!b || !b->has(cell)) return;
    int part = owner[cell];
    for (int i = 0; i < kS * kS; i++)
        if (b->mask[i] && owner[i] == part && b->cells[i].burn < 1) {
            b->cells[i].burn = std::min(1.f, b->cells[i].burn + amount);
            activate(*b, i);
        }
}

void clearAll() {
    for (Drop& p : drops) drop(p.obj);
    drops.clear();
    for (Stain& s : stains) drop(s.obj);
    stains.clear();
    for (size_t i = 0; i < floorCells.size(); i++) {
        FloorCell& c = floorCells[i];
        if (c.made) drop(c.obj);
        c = FloorCell{};
    }
    floorActive.clear();
    std::fill(ripCur.begin(), ripCur.end(), 0.f);
    std::fill(ripPrev.begin(), ripPrev.end(), 0.f);
    std::fill(floorDelta.begin(), floorDelta.end(), 0.f);
    waveCells.clear(), touched.clear();
    for (Body* b : bodies)
        for (int i = 0; i < kS * kS; i++) {
            Cell& c = b->cells[i];
            if (c.v + c.f + c.c + c.d <= 0) continue;
            c.v = c.f = c.c = c.d = 0, c.age = 0;
            activate(*b, i);  // redrawn next step: blank, or its wound, bruise or burn
        }
    ledger = Ledger{};
}

std::vector<Near> bodiesNear(float x, float y, float r) {
    std::vector<Near> out;
    for (Body* b : bodies) {
        if (!b->placed) continue;
        float cx, cy;
        b->toWorld(16, 14, cx, cy);
        cy += b->lift;
        float d = std::hypot(cx - x, cy - y);
        if (d < r) out.push_back({b->mob, d, cx, cy, b->piece, b->dead, b->id});
    }
    return out;
}

void eraseDisc(float x, float y, float r, u4c exclude) {
    static const u4c procErased = Byond_AddGetStrId("erased");
    for (size_t k = 0; k < bodies.size(); k++) {
        Body* b = bodies[k];
        if (!b->placed || b->id == exclude || b->shielded) continue;
        float sx, sy;
        b->toSprite(x, y - b->lift, sx, sy);
        if (sx < -r || sy < -r || sx > kS + r || sy > kS + r) continue;
        // The disc in sprite space (the transform keeps scale, so the radius stays r).
        std::vector<uint8_t> gone(kS * kS, 0);
        bool any = false, touched[16] = {};
        for (int i = 0; i < kS * kS; i++) {
            if (!b->mask[i]) continue;
            float ex = i % kS + 0.5f - sx, ey = i / kS + 0.5f - sy;
            if (ex * ex + ey * ey >= r * r) continue;
            Cell& c = b->cells[i];
            ledger.lost += c.v + c.f + c.c + c.d;
            drain(*b, owner[i], b->partVol[owner[i]] / std::max(1, (int)std::count(b->mask, b->mask + kS * kS, 1)));
            if (c.made) ByondValue_DecRef(&c.obj);  // its limb is masked there now
            c = Cell{};
            b->mask[i] = 0, gone[i] = 1, any = true, touched[owner[i]] = true;
        }
        if (!any) continue;
        std::erase_if(b->wounds, [&](const Wound& w) { return gone[w.y * kS + w.x]; });
        float bx, by;
        b->toWorld(16, 16, bx, by);
        openSeam(*b, seam(*b, gone), bx - x, by - y, 4);
        // What is still joined to the torso (chest and groin) stays; the parts with nothing joined fall off.
        std::vector<uint8_t> reach(kS * kS, 0);
        std::vector<int> queue;
        for (int i = 0; i < kS * kS; i++)
            if (b->mask[i] && (partNames[owner[i]] == "chest" || partNames[owner[i]] == "groin")) reach[i] = 1, queue.push_back(i);
        for (size_t q = 0; q < queue.size(); q++) {
            int i = queue[q], cx = i % kS, cy = i / kS;
            for (auto [dx, dy] : {std::pair{1, 0}, {-1, 0}, {0, 1}, {0, -1}}) {
                int nx = cx + dx, ny = cy + dy, j = ny * kS + nx;
                if (b->has(nx, ny) && !reach[j]) reach[j] = 1, queue.push_back(j);
            }
        }
        int partCells[16] = {}, partLeft[16] = {}, partReached[16] = {};
        for (int i = 0; i < kS * kS; i++)
            if (owner[i] >= 0) {
                partCells[owner[i]]++;
                if (b->mask[i]) partLeft[owner[i]]++, partReached[owner[i]] += reach[i];
            }
        std::vector<CByondValue> affectedV, detachedV;
        bool torsoLeft = false;
        for (int p = 0; p < partCount; p++) {
            const std::string& n = partNames[p];
            if (n == "chest" || n == "groin") torsoLeft |= partLeft[p] > 0;
            if (touched[p]) affectedV.push_back(str(n.c_str()));
            // A part with pixels left but none joined to the torso falls (with no torso left, nothing falls: all is
            // already apart).
            if (partLeft[p] > 0 && partReached[p] == 0 && !b->piece) detachedV.push_back(str(n.c_str()));
        }
        CByondValue affected = nullValue(), detached = nullValue();
        Byond_CreateList(&affected), Byond_CreateList(&detached);
        if (!affectedV.empty()) Byond_WriteList(&affected, affectedV.data(), u4c(affectedV.size()));
        if (!detachedV.empty()) Byond_WriteList(&detached, detachedV.data(), u4c(detachedV.size()));
        auto frac = [&](const char* name) {
            for (int p = 0; p < partCount; p++)
                if (partNames[p] == name) return partCells[p] ? float(partLeft[p]) / partCells[p] : 1.f;
            return 1.f;
        };
        CByondValue args[7] = {num(sx), num(sy), num(r), affected, detached, num(frac("head")), num(frac("chest"))}, ret;
        Byond_CallProcByStrId(&b->mob, procErased, args, 7, &ret);
        (void)torsoLeft;
    }
}

void burst(const CByondValue& mob, int n) {
    Body* b = bodyOf(uid(&mob));
    if (!b || !b->placed) return;
    // The spray: heavy parcels (0.6 ml) all round, fast enough to reach the walls and anyone near.
    spatter(*b, 16, 17, n, 0, 3.1416f, 1.5f, 9.5f, 0.6f);
    splashBystanders(*b, 16, 17, 30, 4 * kTilePx);
    // And the body's contents pouring out where it stood: a pool's worth dumped on the floor round its middle, thickest
    // in the centre, in an uneven blot (it then spreads by the thin-film flow like any pool).
    float wx, wy;
    b->toWorld(16, 17, wx, wy);
    float ground = (1 - b->lying) * (b->oy + 2) + b->lying * wy;
    float pour = std::min(total(*b) * 0.5f, 700.f);
    for (int k = 0; k < 90; k++) {
        float a = unit(rng) * 6.2832f, r = 12 * std::sqrt(unit(rng)) * (0.7f + 0.3f * std::sin(a * 3 + 1.3f));
        int i = floorIndex(wx + std::cos(a) * r, ground + std::sin(a) * r * 0.8f);
        float ml = pour / 90;
        ledger.released += ml, drain(*b, -1, ml);
        floorAdd(i, ml);
    }
}

void setTransform(const CByondValue& mob, const float m[6], bool dead) {
    Body* b = bodyOf(uid(&mob));
    if (!b) return;
    b->setTransform(m[0], m[1], m[2], m[3], m[4], m[5]);
    b->dead = dead;
}

void setPose(u4c id, int part, const float p[6]) {
    Body* b = bodyOf(id);
    if (!b || part < 0 || part >= 16) return;
    std::memcpy(b->pose[part], p, sizeof(float) * 6);
    b->hasPose[part] = true;
    b->posed = true;
    b->refreshPoses();
}

void clearPose(u4c id) {
    Body* b = bodyOf(id);
    if (!b) return;
    b->posed = false;
    for (bool& h : b->hasPose) h = false;
    b->refreshPoses();
}

void setShield(const CByondValue& mob, bool on) {
    if (Body* b = bodyOf(uid(&mob))) b->shielded = on;
}

float volume(const CByondValue& mob) {
    Body* b = bodyOf(uid(&mob));
    return b ? total(*b) : 0;
}

void fire(const CByondValue& shooter, float tx, float ty) {
    CByondPixLoc pl;
    if (!Byond_BoundPixLoc(&shooter, 0, &pl) || pl.z == 0 || ByondValue_IsNull(&bulletType)) return;
    float x = pl.x - 1, y = pl.y - 1, dx = tx - 1 - x, dy = ty - 1 - y, len = std::hypot(dx, dy);
    if (len < 1) return;
    dx /= len, dy /= len;
    CByondValue t = turfAt(int(x) / kTilePx, int(y) / kTilePx), obj = nullValue();
    if (!Byond_New(&bulletType, &t, 1, &obj)) return;
    ByondValue_IncRef(&obj);
    CByondValue deg = num(std::atan2(dy, dx) * 57.2958f), ret;
    Byond_CallProcByStrId(&obj, Byond_AddGetStrId("aim"), &deg, 1, &ret);
    Bullet u{x + dx * 10, y + dy * 10, dx, dy, 22, 1, uid(&shooter), obj};
    u.coast = kBulletCoast;  // used up only if time is stopped: it leaves the muzzle, then hangs
    bullets.push_back(u);
}

// One tick while time is stopped: only bullets fired during the stop move, and only for their coast.
void stepFrozen() {
    stepBullets(true);
}

void step() {
    auto t0 = clock::now();
    placeBodies();
    stepPieces();
    heatBodies();
    for (Body* b : bodies)
        if (b->placed) emit(*b);
    tally(0, t0);
    auto t1 = clock::now();
    for (Body* b : bodies)
        if (b->placed) flowBody(*b), feet(*b);
    tally(1, t1);
    auto t2 = clock::now();
    stepDrops();
    tally(2, t2);
    auto t3 = clock::now();
    stepFloor();
    tally(3, t3);
    auto t4 = clock::now();
    stepBullets();
    tally(4, t4);
    auto t5 = clock::now();
    drawBodies();
    if (floorTick % kFloorEvery == 0)
        for (int i : touched)
            if (watched((i % fw + 0.5f) * kCellPxF, (i / fw + 0.5f) * kCellPxF)) showFloor(i);
    tally(5, t5);
}

std::string stats() {
    double onBody = 0;
    int wounds = 0, cells = 0, burnt = 0, waving = 0;
    for (int i : waveCells) waving += std::abs(ripCur[i]) > kWaveStep * 0.5f;
    for (Body* b : bodies) {
        wounds += int(b->wounds.size());
        cells += int(b->active.size());
        for (int i = 0; i < kS * kS; i++) burnt += b->cells[i].burn >= 0.25f;
        for (int i = 0; i < kS * kS; i++) onBody += b->cells[i].v + b->cells[i].f + b->cells[i].c + b->cells[i].d;
    }
    double accounted = ledger.airborne + onBody + ledger.floorLiquid + ledger.floorGel + ledger.floorDry + ledger.stained +
                       ledger.lost + ledger.boiled;
    char buf[512];
    std::snprintf(buf, sizeof buf,
                  "%d wounds, %d drops, %d floor cells (%d waving), %d stains, %d body cells (%d burnt) | released %.0f ml = air %.0f + "
                  "bodies %.0f + floor %.0f/%.0f/%.0f (liquid/gel/dry) + stains %.0f + boiled %.0f + lost %.0f (balance %+.2f) | us: "
                  "emit %.0f body %.0f drops %.0f floor %.0f bullets %.0f draw %.0f",
                  wounds, int(drops.size()), int(floorActive.size()), waving, int(stains.size()), cells, burnt, ledger.released,
                  ledger.airborne, onBody, ledger.floorLiquid, ledger.floorGel, ledger.floorDry, ledger.stained, ledger.boiled, ledger.lost,
                  ledger.released - accounted, profileUs[0], profileUs[1], profileUs[2], profileUs[3], profileUs[4],
                  profileUs[5]);
    return buf;
}

}  // namespace sim::blood