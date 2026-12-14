// The flamethrower: fire particles, purely visual.
//
// Each fire particle is an /obj (icons/fire.dmi, animated Doom-fire flames built by tools/fire_icons.cpp). It leaves
// the nozzle fast as a hot streak, slows under a floor drag until it stops a few tiles out, catches (its flame grows
// over the first second: "burning up"), burns, dies down to embers and goes out 10 seconds after it was fired.
//
// Particles interact through the same double density relaxation as the liquids (Clavet, Beaudoin and Poulin 2005, via
// github.com/hongru/fluid; see particles.cpp): within h of each other they get density sum q^2 and near density
// sum q^3, and move by (P + Pnear q) q / 2 apart, P = k (density - rest). Below the rest density P is negative and
// pulls them together, which is the method's cohesion: scattered fire gathers into clumps, and a crowded clump pushes
// out until it holds its rest density, so streams that land on each other spread into a carpet of fire.
//
// Close particles also make one big fire. A particle's size score is its burn (0..1 over its life) raised by how
// crowded it is (its density); the score picks the flame f1..f4. Inside a clump only the particle with the highest
// score near it (a local maximum, as in non-maximum suppression) shows a big flame, f3 or f4; the rest of the clump
// shows smaller ones round it, so a clump reads as one big fire with smaller flames at its edges, not a pile of copies.
//
// Light: the burn of every particle on a tile adds to that tile's heat, which is smoothed over time; a tile with heat
// shows a radial glow added into the light map (light.cpp), an orange light on the floor, walls and players round it,
// brighter with more heat. Its alpha is written in 16 steps, only when the step changes; the flicker is an animate()
// loop on the client, so a burning tile costs the server nothing between changes. A hot tile also gets sparks and
// smoke from BYOND's particle system.
//
// Wind: a player blowing air (blow()) pushes the fire in a cone in front of them, out to kBlowRange and kBlowHalfAngle
// either side, weaker toward its edge and its far end; walls stop it. Fire in the wind drifts a little downwind, its
// flames lean that way and shorten, and it dims: each tick in the wind adds to its exposure, and at full strength it
// goes out after kBlowOut (3 s) of wind. Exposure fades slowly once the wind stops (kRecover), so a short gust only
// dims it for a while. A blown particle's size score, colour, alpha and light are all scaled by 1 - exposure.
//
// Catching: a flame still moving (flying, or sliding to a stop) that passes over a burnable body (blood::catchFire: anyone but the players) catches on it
// with a kCatchChance chance (rolled once a body, so most fire still lands on the floor). It rides that pixel of the
// body from then on (blood::cellWorld), burning as before but dying down from the moment it caught until it goes out
// kStuckLife later, and chars the limb it is on (blood::scorch) as it burns.
//
// Drawing in clusters: the floor is cut into kClusterPx cells, and a cell holding enough burning flames (kMergeAt; it
// stays merged down to kKeepAt, so it does not flicker at the edge) draws them as one patch: a row of tongues as wide
// as the cell (icons.cpp: p1..p3, taller with more heat), so neighbouring merged cells join into one spread-out carpet
// of fire rather than a point. Its members are taken off the map. Streaks, caught flames and lone flames still draw
// themselves. Every particle is still simulated (heat, light, catching, boiling, wind): only what is drawn joins.
// Nothing outside every player's view is drawn at all (watched()); it catches up the moment someone can see it.
//
// Contact: a player whose centre is within kTouch of a burning (landed, not yet embers) particle is in the fire. When
// that changes, its mob's fire_contact(in, flames) proc is called: an event from the simulation into DM.
#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdio>
#include <random>
#include <unordered_map>

#include "liquid.h"

namespace sim::fire {
namespace {

// Profiling: every BYOND write and proc call this file makes is counted, and the step is timed in two parts.
long writes = 0, calls = 0;
bool countedWrite(CByondValue const* obj, u4c var, CByondValue const* v) {
    writes++;
    return Byond_WriteVarByStrId(obj, var, v);
}
bool countedCall(CByondValue const* obj, u4c proc, CByondValue const* args, u4c n, CByondValue* ret) {
    calls++;
    return Byond_CallProcByStrId(obj, proc, args, n, ret);
}
float simUs = 0, drawUs = 0, writesPerTick = 0, callsPerTick = 0;  // smoothed
bool mergeOn = true;

constexpr float kFps = 60;
constexpr int kLife = int(10 * kFps);   // ticks: every particle goes out 10 s after it was fired
int kCap = 900;                         // the oldest go out early past this many (setCap)
constexpr int kPerTick = 2;             // particles a tick while firing: 120 a second
constexpr float kMuzzle = 14;           // px from the player's centre to where the fire leaves
constexpr float kSpeed = 6.5f;          // px a tick as it leaves (390 px a second), +- kSpeedJitter
constexpr float kSpeedJitter = 1.3f;
constexpr float kSpread = 0.077f;       // radians either side of the aim (4.4 degrees)
constexpr float kKeepMin = 0.91f, kKeepMax = 0.95f;  // velocity kept a tick: it stops 2.5 to 5 tiles out
constexpr float kJetSpeed = 1.6f;       // faster than this, it shows as a streak
// Relaxation, as particles.cpp's with fire's own constants: a smaller h and a soft pressure, so fire clumps loosely.
constexpr float kH = 16, kRest = 1.6f, kStiff = 0.08f, kStiffNear = 0.3f;
constexpr float kRadius = 3;            // px it keeps from a wall
constexpr float kBigReach = 20;         // px: within this a bigger flame makes this one stay small
constexpr int kTints = 5;
constexpr float kLightKeep = 0.9f;      // a tile's light keeps this much of its heat a tick, gains the rest
constexpr int kClusterPx = 20, kMergeAt = 4, kKeepAt = 2;
constexpr int kSlowEvery = 4;           // ticks between light, contact and heat-map updates (15 a second)
constexpr float kTouch = 14;            // px from a player's centre to a flame that counts as standing in it
constexpr float kBlowRange = 160;       // px: the blower reaches 5 tiles
constexpr float kBlowCos = 0.866f;      // cos of kBlowHalfAngle, 30 degrees
constexpr float kBlowOut = 3;           // s of full wind that put a fire out
constexpr float kBlowPush = 0.11f;      // px a tick a landed flame drifts in full wind (6.6 px a second)
constexpr float kBlowJet = 0.06f;       // px a tick^2 the wind adds to a flying one
constexpr float kRecover = 0.12f;       // exposure lost a second out of the wind
constexpr float kLeanMax = 0.6f;        // most lean: the flame's top moves 0.6 px sideways per px up
constexpr float kCatchChance = 0.7f;
constexpr int kStuckLife = int(4 * kFps);  // ticks a caught flame burns
constexpr float kScorch = 0.45f;        // char added to its limb over a caught flame's whole life

struct Particle {
    float x, y, ox, oy, vx, vy;
    float keep;
    int age = 0;
    int variant;
    float density = 0, score = 0;
    CByondValue obj;
    bool jet = true;
    int tx = INT_MIN, ty = INT_MIN, shownX = INT_MIN, shownY = INT_MIN, shownLayer = INT_MIN;
    int shownState = -1, shownTint = -1, shownAlpha = -1;
    float blown = 0;                 // wind exposure, 0..1: at 1 it goes out
    float windX = 0, windY = 0;      // the wind it feels, smoothed: sets its lean
    int shownLean = 0, shownSquash = 0;
    u4c stuckTo = 0;                 // the body it caught on (0: none)
    int stuckCell = -1, stuckAge = 0;
    u4c triedBody = 0;               // the last body it rolled to catch on
    u4c owner = 0;                   // who fired it (uidOf their mob): it neither catches on them nor hurts them
    bool merged = false, hidden = false;  // drawn by its cell's blaze instead of itself; off the map
    bool settled = false;            // landed and still: skips motion and relaxation (it still burns, lights, heats)
};

struct Blaze {
    CByondValue obj;
    int variant;
    int shownState = -1, shownScale = -1, shownTint = -1, shownLayer = INT_MIN;
    int tx = INT_MIN, ty = INT_MIN, shownX = INT_MIN, shownY = INT_MIN;
};
std::unordered_map<int, Blaze> blazes;  // by cluster cell
std::vector<CByondValue> blazePool;     // objects of blazes that went out, for reuse
u4c procBlaze = 0;
int drawnLast = 0;

struct Blower {
    float x, y, dx, dy;  // where the air leaves and its direction (unit)
};
std::vector<Blower> blowers;  // this tick's

struct Light {
    CByondValue obj;
    float heat = 0;
    int shownAlpha = -1, shownLevel = 0;
};

CByondValue flameType, lightType;
u4c procAim = 0, procSettle = 0, procSetLevel = 0, procContact = 0, procLean = 0, procBurned = 0, varLayer = 0;
std::unordered_map<u4c, int> inFire;  // players standing in fire, by mob ref: how many flames last tick
std::vector<Particle> parts;
std::unordered_map<int, Light> lights;  // by tile index
std::mt19937 rng(777);
std::uniform_real_distribution<float> unit(0, 1);
int tick = 0;

float smooth(float t) {
    t = std::clamp(t, 0.f, 1.f);
    return t * t * (3 - 2 * t);
}

// How hard a particle burns at an age, 0..1: it catches over its first second, burns until 7 s, dies down to 0.2 by
// 9.2 s and smoulders as embers until it goes out at 10 s.
float burn(int age) {
    float t = age / kFps;
    if (t < 1) return 0.25f + 0.75f * smooth(t);
    if (t < 7) return 1;
    if (t < 9.2f) return 1 - 0.8f * smooth((t - 7) / 2.2f);
    return 0.2f;
}

// How brightly it burns now: its age's burn, less what the wind has taken.
float heat(const Particle& p) {
    float h = burn(p.age) * (1 - p.blown);
    if (p.stuckTo) h *= 1 - float(p.stuckAge) / kStuckLife;  // a caught flame dies down to nothing
    return h;
}

// Neighbour search: a grid of h-sized buckets, rebuilt every step.
int gw = 0, gh = 0;
std::vector<int> head, nextIn;
void rebuildGrid() {
    gw = solidMap.w * kTilePx / int(kH) + 1;
    gh = solidMap.h * kTilePx / int(kH) + 1;
    head.assign(size_t(gw) * gh, -1);
    nextIn.assign(parts.size(), -1);
    for (int i = 0; i < int(parts.size()); i++) {
        int bx = std::clamp(int(parts[i].x / kH), 0, gw - 1), by = std::clamp(int(parts[i].y / kH), 0, gh - 1);
        nextIn[i] = head[size_t(by) * gw + bx];
        head[size_t(by) * gw + bx] = i;
    }
}

template <class F>
void forNear(float x, float y, float r, F f) {
    int reach = int(std::ceil(r / kH)), bx = int(x / kH), by = int(y / kH);
    for (int cy = by - reach; cy <= by + reach; cy++)
        for (int cx = bx - reach; cx <= bx + reach; cx++) {
            if (cx < 0 || cy < 0 || cx >= gw || cy >= gh) continue;
            for (int j = head[size_t(cy) * gw + cx]; j != -1; j = nextIn[j]) f(j);
        }
}

struct Near {
    int j;
    float q, ux, uy;
};
std::vector<Near> nearby;

// Double density relaxation, as particles.cpp's relax().
void relax(int i) {
    Particle& p = parts[i];
    float density = 0, nearDensity = 0;
    nearby.clear();
    forNear(p.x, p.y, kH, [&](int j) {
        if (j == i) return;
        float ex = parts[j].x - p.x, ey = parts[j].y - p.y, r = std::sqrt(ex * ex + ey * ey);
        if (r >= kH || r < 1e-4f) return;
        float q = 1 - r / kH;
        density += q * q;
        nearDensity += q * q * q;
        nearby.push_back({j, q, ex / r, ey / r});
    });
    p.density = density;
    const float pressure = kStiff * (density - kRest), nearPressure = kStiffNear * nearDensity;
    for (const Near& n : nearby) {
        float d = (pressure + nearPressure * n.q) * n.q / 2;
        if (parts[n.j].settled) {  // a settled flame holds still: it pushes back but is not pushed
            p.x -= n.ux * d, p.y -= n.uy * d;
            continue;
        }
        parts[n.j].x += n.ux * d, parts[n.j].y += n.uy * d;
        p.x -= n.ux * d, p.y -= n.uy * d;
    }
}

bool solidAt(float x, float y) { return solidMap.cell(int(std::floor(x / kCellPx)), int(std::floor(y / kCellPx))); }

// Walls stop fire: a move into a solid block is undone along each axis that hit one, and the particle bounces off it
// losing most of that speed. kRadius keeps it from touching the wall.
void collideWalls(Particle& p) {
    auto blocked = [](float x, float y) {
        return solidAt(x - kRadius, y - kRadius) || solidAt(x + kRadius, y - kRadius) || solidAt(x - kRadius, y + kRadius) ||
               solidAt(x + kRadius, y + kRadius);
    };
    if (!blocked(p.x, p.y)) return;
    if (!blocked(p.x, p.oy)) {
        p.y = p.oy, p.vy *= -0.3f;
    } else if (!blocked(p.ox, p.y)) {
        p.x = p.ox, p.vx *= -0.3f;
    } else {
        p.x = p.ox, p.y = p.oy, p.vx *= -0.3f, p.vy *= -0.3f;
    }
}

// Flame size from the score: 1..4 for f1..f4, 0 for embers.
int levelFor(float score, int age) {
    if (age > int(9.2f * kFps)) return 0;
    if (score < 0.8f) return 1;
    if (score < 1.3f) return 2;
    if (score < 2.0f) return 3;
    return 4;
}

void remove(Particle& p) {
    CByondValue none = nullValue();
    countedWrite(&p.obj, vars.loc, &none);
    ByondValue_DecRef(&p.obj);
}

void writeNum(CByondValue& obj, u4c var, float v) {
    CByondValue n = num(v);
    countedWrite(&obj, var, &n);
}

void show(Particle& p, int level) {
    // The state shown, as a number: 100 the streak, else level * 10 + variant.
    int state = p.jet ? 100 : level * 10 + p.variant + (p.stuckTo ? 500 : 0);
    if (state != p.shownState) {
        if (p.shownState == 100) {  // it landed: stand the flame up
            CByondValue ret;
            countedCall(&p.obj, procSettle, nullptr, 0, &ret);
        }
        char name[8];
        if (p.jet) std::snprintf(name, sizeof name, "jet");
        else if (p.stuckTo) std::snprintf(name, sizeof name, "c%d_%d", std::clamp(level, 1, 2), p.variant);  // a candle
        else if (level == 0) std::snprintf(name, sizeof name, "ember");
        else std::snprintf(name, sizeof name, "f%d_%d", level, p.variant);
        CByondValue s = str(name);
        countedWrite(&p.obj, vars.icon_state, &s);
        p.shownState = state;
    }
    int tx = int(std::floor(p.x / kTilePx)), ty = int(std::floor(p.y / kTilePx));
    if (tx != p.tx || ty != p.ty) {
        CByondValue t = turfAt(tx, ty);
        countedWrite(&p.obj, vars.loc, &t);
        p.tx = tx, p.ty = ty;
        p.shownX = p.shownY = INT_MIN;
    }
    // The icon is 64x80; a flame's base is its pixel (32, 16), a streak's centre (32, 40).
    int sx = int(std::lround(p.x - tx * kTilePx)) - 32, sy = int(std::lround(p.y - ty * kTilePx)) - (p.jet ? 40 : 16);
    if (sx != p.shownX) writeNum(p.obj, vars.pixel_x, float(sx)), p.shownX = sx;
    if (sy != p.shownY) writeNum(p.obj, vars.pixel_y, float(sy)), p.shownY = sy;
    // Nearer the bottom of the screen draws in front: layer falls with height on the map, in 2 px steps.
    int band = int(p.y / 2);
    if (band != p.shownLayer) {
        writeNum(p.obj, varLayer, 5 - band / 10000.f);
        p.shownLayer = band;
    }
    // Lean in the wind: a skew whose base stays put (DM: lean()), and a little shorter the stronger the wind.
    if (!p.jet) {
        int lean = int(std::lround(std::clamp(p.windX, -1.f, 1.f) * 6));
        int squash = int(std::lround(std::min(1.f, std::sqrt(p.windX * p.windX + p.windY * p.windY)) * 3));
        if (lean != p.shownLean || squash != p.shownSquash) {
            CByondValue args[2] = {num(lean / 6.f * kLeanMax), num(1 - 0.08f * squash)}, ret;
            countedCall(&p.obj, procLean, args, 2, &ret);
            p.shownLean = lean, p.shownSquash = squash;
        }
    }
    // Colour: white (as drawn) while it burns hard, redder as it dies down or the wind takes it.
    float b = heat(p);
    int tint = std::min(kTints - 1, int((1 - b) / 0.8f * kTints));
    if (tint != p.shownTint) {
        float k = 1 - tint / float(kTints - 1);  // 1 white .. 0 red
        char c[8];
        std::snprintf(c, sizeof c, "#%02x%02x%02x", 255, int(110 + 145 * k), int(80 + 175 * k));
        CByondValue v = str(c);
        countedWrite(&p.obj, vars.color, &v);
        p.shownTint = tint;
    }
    // The last 0.8 s fade out.
    float stuckFade = p.stuckTo ? std::sqrt(1 - float(p.stuckAge) / kStuckLife) : 1;
    int alpha = std::clamp(int(255 * (kLife - p.age) / (0.8f * kFps) * (1 - p.blown * p.blown) * stuckFade), 0, 255);
    if (std::abs(alpha - p.shownAlpha) >= 8 || (alpha == 0) != (p.shownAlpha == 0)) {
        writeNum(p.obj, vars.alpha, float(alpha));
        p.shownAlpha = alpha;
    }
}

// One cell's patch: p1..p3 by the cell's total heat, centred across the cell and at its flames' heat-weighted depth,
// tinted by their average heat. Patches of cells that stopped burning go back to the pool.
template <class Sums>
void drawBlazes(const Sums& sums, int cw) {
    for (auto it = blazes.begin(); it != blazes.end();)
        if (!sums.count(it->first)) {
            CByondValue none = nullValue();
            countedWrite(&it->second.obj, vars.loc, &none);
            blazePool.push_back(it->second.obj);
            it = blazes.erase(it);
        } else {
            ++it;
        }
    for (const auto& [key, s] : sums) {
        auto found = blazes.find(key);
        if (found == blazes.end()) {
            Blaze b;
            if (!blazePool.empty()) {
                b.obj = blazePool.back();
                blazePool.pop_back();
            } else {
                CByondValue t = turfAt(0, 0), obj = nullValue();
                if (!Byond_New(&flameType, &t, 1, &obj)) continue;
                ByondValue_IncRef(&obj);
                b.obj = obj;
            }
            b.variant = int(rng() % 3);
            found = blazes.emplace(key, b).first;
        }
        Blaze& b = found->second;
        drawnLast++;
        float x = (key % cw + 0.5f) * kClusterPx, y = s.y / s.heat, avg = s.heat / s.n;
        int level = s.heat < 1.8f ? 1 : s.heat < 3.5f ? 2 : 3;
        int state = level * 10 + b.variant;
        if (state != b.shownState) {
            char name[8];
            std::snprintf(name, sizeof name, "p%d_%d", std::clamp(level, 1, 3), std::clamp(b.variant, 0, 2));
            CByondValue v = str(name);
            countedWrite(&b.obj, vars.icon_state, &v);
            b.shownState = state;
        }
        int tx = int(std::floor(x / kTilePx)), ty = int(std::floor(y / kTilePx));
        if (tx != b.tx || ty != b.ty) {
            CByondValue t = turfAt(tx, ty);
            countedWrite(&b.obj, vars.loc, &t);
            b.tx = tx, b.ty = ty, b.shownX = b.shownY = INT_MIN;
        }
        int sx = int(std::lround(x - tx * kTilePx)) - 32, sy = int(std::lround(y - ty * kTilePx)) - 16;
        if (sx != b.shownX) writeNum(b.obj, vars.pixel_x, float(sx)), b.shownX = sx;
        if (sy != b.shownY) writeNum(b.obj, vars.pixel_y, float(sy)), b.shownY = sy;
        int band = int(y / 2);
        if (band != b.shownLayer) writeNum(b.obj, varLayer, 5 - band / 10000.f), b.shownLayer = band;
        int tint = std::min(kTints - 1, int((1 - avg) / 0.8f * kTints));
        if (tint != b.shownTint) {
            float k = 1 - tint / float(kTints - 1);
            char c[8];
            std::snprintf(c, sizeof c, "#%02x%02x%02x", 255, int(110 + 145 * k), int(80 + 175 * k));
            CByondValue v = str(c);
            countedWrite(&b.obj, vars.color, &v);
            b.shownTint = tint;
        }
    }
}

// Per tile, the heat of the flames on it (dense, cleared where written), for the lights.
std::vector<float> tileHeat;
std::vector<int> tileTouched;

void stepLights() {
    if (tileHeat.empty()) tileHeat.assign(size_t(solidMap.w) * solidMap.h, 0.f);
    for (int k : tileTouched) tileHeat[k] = 0;
    tileTouched.clear();
    for (const Particle& p : parts) {
        int tx = int(std::floor(p.x / kTilePx)), ty = int(std::floor(p.y / kTilePx));
        if (tx < 0 || ty < 0 || tx >= solidMap.w || ty >= solidMap.h) continue;
        int k = ty * solidMap.w + tx;
        if (tileHeat[k] == 0) tileTouched.push_back(k);
        tileHeat[k] += sim::fire::heat(p) * (p.jet ? 0.5f : 1);
    }
    // A light is only an object where someone can see it: it lights nothing the game reads.
    for (int k : tileTouched)
        if (!lights.count(k) && watched((k % solidMap.w + 0.5f) * kTilePx, (k / solidMap.w + 0.5f) * kTilePx)) {
            CByondValue t = turfAt(k % solidMap.w, k / solidMap.w), obj = nullValue();
            if (!Byond_New(&lightType, &t, 1, &obj)) continue;
            ByondValue_IncRef(&obj);
            lights[k] = Light{obj, 0, -1, 0};
        }
    const float keep = std::pow(kLightKeep, float(kSlowEvery));  // the same fade per second as every tick
    for (auto it = lights.begin(); it != lights.end();) {
        Light& l = it->second;
        float h = tileHeat[it->first];
        l.heat = l.heat * keep + h * (1 - keep);
        bool seen = watched((it->first % solidMap.w + 0.5f) * kTilePx, (it->first / solidMap.w + 0.5f) * kTilePx);
        if ((l.heat < 0.02f && h == 0) || !seen) {  // cold, or nobody can see it: the light goes
            CByondValue none = nullValue();
            countedWrite(&l.obj, vars.loc, &none);
            ByondValue_DecRef(&l.obj);
            it = lights.erase(it);
            continue;
        }
        // Brighter with more fire, but not much past a few particles' worth; 16 steps, so a steady fire writes nothing.
        int alpha = std::clamp(int(std::lround(15 * (1 - std::exp(-l.heat / 2.5f)))) * 14, 0, 255);
        if (alpha != l.shownAlpha) writeNum(l.obj, vars.alpha, float(alpha)), l.shownAlpha = alpha;
        // 1: sparks, 2: sparks and smoke; up at 2 and 6, down only below 1.4 and 4.5, so they do not flicker.
        int level = l.shownLevel;
        if (l.heat > 6) level = 2;
        else if (l.heat > 2 && level < 1) level = 1;
        if (level == 2 && l.heat < 4.5f) level = 1;
        if (level >= 1 && l.heat < 1.4f) level = 0;
        if (level != l.shownLevel) {
            CByondValue arg = num(float(level)), ret;
            countedCall(&l.obj, procSetLevel, &arg, 1, &ret);
            l.shownLevel = level;
        }
        ++it;
    }
}

}  // namespace

void init(const CByondValue& flame, const CByondValue& light) {
    flameType = flame;
    lightType = light;
    procAim = Byond_AddGetStrId("aim");
    procSettle = Byond_AddGetStrId("settle");
    procSetLevel = Byond_AddGetStrId("set_level");
    procContact = Byond_AddGetStrId("fire_contact");
    procBurned = Byond_AddGetStrId("burned");
    procLean = Byond_AddGetStrId("lean");
    procBlaze = Byond_AddGetStrId("blaze");
    varLayer = Byond_AddGetStrId("layer");
}

// At the cap, the oldest go out to make room: a hundredth of the cap at once, so the list is not shifted for each.
void makeRoom() {
    if (int(parts.size()) < kCap) return;
    int k = std::min(int(parts.size()), std::max(1, kCap / 100));
    for (int i = 0; i < k; i++) remove(parts[i]);
    parts.erase(parts.begin(), parts.begin() + k);
}

// A flame already burning on the floor at world px (x, y): no flight, it starts settled, at a random point of its life
// (so a field lit at once does not all go out at once).
void ignite(float x, float y, u4c owner) {
    if (ByondValue_IsNull(&flameType) || solidAt(x, y)) return;
    makeRoom();
    int tx = int(std::floor(x / kTilePx)), ty = int(std::floor(y / kTilePx));
    CByondValue t = turfAt(tx, ty), obj = nullValue();
    if (!Byond_New(&flameType, &t, 1, &obj)) return;
    ByondValue_IncRef(&obj);
    Particle p{x, y, x, y, 0, 0, 0.9f};
    p.variant = int(rng() % 3);
    p.age = int(kFps) + int(rng() % int(7 * kFps));
    p.jet = false, p.settled = true;
    p.owner = owner;
    p.obj = obj;
    parts.push_back(p);
}

void setCap(int cap) { kCap = std::max(1, cap); }

// A burst of flames from world px (x, y): n flames flung out all round at speed..2*speed px a tick, owned by owner.
void burst(float x, float y, int n, float speed, u4c owner) {
    if (ByondValue_IsNull(&flameType)) return;
    for (int k = 0; k < n; k++) {
        makeRoom();
        float a = unit(rng) * 6.2832f, s = speed * (1 + unit(rng));
        int tx = int(std::floor(x / kTilePx)), ty = int(std::floor(y / kTilePx));
        CByondValue t = turfAt(tx, ty), obj = nullValue();
        if (!Byond_New(&flameType, &t, 1, &obj)) return;
        ByondValue_IncRef(&obj);
        Particle p{x, y, x, y, std::cos(a) * s, std::sin(a) * s, kKeepMin + unit(rng) * (kKeepMax - kKeepMin)};
        p.variant = int(rng() % 3);
        p.owner = owner;
        p.obj = obj;
        CByondValue deg = num(a * 57.29578f), ret;
        countedCall(&p.obj, procAim, &deg, 1, &ret);
        parts.push_back(p);
    }
}

// Puts out the flames within r px of world px (x, y): what the erasing sphere passes through.
int eraseAt(float x, float y, float r) {
    int n = 0;
    std::erase_if(parts, [&](Particle& p) {
        if ((p.x - x) * (p.x - x) + (p.y - y) * (p.y - y) >= r * r) return false;
        remove(p), n++;
        return true;
    });
    return n;
}

// One flame at world px (x, y) flying at (vx, vy) px a tick: what gathers into Divine Flame's bow.
void fling(float x, float y, float vx, float vy, u4c owner) {
    if (ByondValue_IsNull(&flameType) || solidAt(x, y)) return;
    makeRoom();
    CByondValue t = turfAt(int(std::floor(x / kTilePx)), int(std::floor(y / kTilePx))), obj = nullValue();
    if (!Byond_New(&flameType, &t, 1, &obj)) return;
    ByondValue_IncRef(&obj);
    Particle p{x, y, x, y, vx, vy, kKeepMin + unit(rng) * (kKeepMax - kKeepMin)};
    p.owner = owner;
    p.variant = int(rng() % 3);
    p.obj = obj;
    CByondValue deg = num(std::atan2(vy, vx) * 57.29578f), ret;
    countedCall(&p.obj, procAim, &deg, 1, &ret);
    parts.push_back(p);
}

void emit(float cx, float cy, float dx, float dy, u4c owner) {
    float len = std::sqrt(dx * dx + dy * dy);
    if (len < 1e-3f || ByondValue_IsNull(&flameType)) return;
    dx /= len, dy /= len;
    float mx = cx + dx * kMuzzle, my = cy + dy * kMuzzle;
    if (solidAt(mx, my)) mx = cx, my = cy;
    for (int k = 0; k < kPerTick; k++) {
        makeRoom();
        float a = std::atan2(dy, dx) + (unit(rng) * 2 - 1) * kSpread;
        float s = kSpeed + (unit(rng) * 2 - 1) * kSpeedJitter;
        float x = mx + (unit(rng) - 0.5f) * 3, y = my + (unit(rng) - 0.5f) * 3;
        int tx = int(std::floor(x / kTilePx)), ty = int(std::floor(y / kTilePx));
        CByondValue t = turfAt(tx, ty), obj = nullValue();
        if (!Byond_New(&flameType, &t, 1, &obj)) return;
        ByondValue_IncRef(&obj);
        Particle p{x, y, x, y, std::cos(a) * s, std::sin(a) * s, kKeepMin + unit(rng) * (kKeepMax - kKeepMin)};
        p.owner = owner;
        p.variant = int(rng() % 3);
        p.age = int(rng() % 20);  // so they do not all go out on the same tick
        p.obj = obj;
        CByondValue deg = num(a * 57.29578f), ret;
        countedCall(&p.obj, procAim, &deg, 1, &ret);  // turns the streak toward where it flies
        parts.push_back(p);
    }
}

void blow(float cx, float cy, float dx, float dy) {
    float len = std::sqrt(dx * dx + dy * dy);
    if (len < 1e-3f) return;
    blowers.push_back({cx, cy, dx / len, dy / len});
    vapor::blow(cx, cy, dx / len, dy / len);
}

namespace {
// The burning flames as of the last heat update: a copy, so it stays right while the fire's own list changes between
// updates (new particles, the cap removing old ones).
struct Hot {
    float x, y, heat;
};
constexpr float kBoilReach = 14;
std::vector<Hot> hot;
int hw = 0, hh = 0;  // the heat map's size in cells

// The heat map: every burning flame's heat added once into a grid of kHeatCell px cells, over the disc of kBoilReach
// round it, so "how hot is it here" is one lookup (boiling, burning and blood ask it for every droplet and pixel).
// Only the cells written last time are cleared.
constexpr int kHeatCell = 8;  // finer than a flame; a quarter of the work of 4 px
std::vector<float> heatGrid;
std::vector<int> heatTouched;

void snapshotHeat() {
    hot.clear();
    hw = solidMap.w * kTilePx / kHeatCell, hh = solidMap.h * kTilePx / kHeatCell;
    if (heatGrid.empty()) heatGrid.assign(size_t(hw) * hh, 0.f);
    for (int i : heatTouched) heatGrid[i] = 0;
    heatTouched.clear();
    const int r = int(std::ceil(kBoilReach / kHeatCell));
    for (const Particle& p : parts) {
        if (p.jet) continue;
        float h = heat(p);
        if (h <= 0.25f) continue;
        hot.push_back({p.x, p.y, h});
        int cx = int(p.x / kHeatCell), cy = int(p.y / kHeatCell);
        for (int y = std::max(0, cy - r); y <= std::min(hh - 1, cy + r); y++)
            for (int x = std::max(0, cx - r); x <= std::min(hw - 1, cx + r); x++) {
                float ex = (x + 0.5f) * kHeatCell - p.x, ey = (y + 0.5f) * kHeatCell - p.y;
                if (ex * ex + ey * ey >= kBoilReach * kBoilReach) continue;
                size_t i = size_t(y) * hw + x;
                if (heatGrid[i] == 0) heatTouched.push_back(int(i));
                heatGrid[i] += h;
            }
    }
}
}  // namespace

float heatAt(float x, float y) {
    if (hot.empty()) return 0;
    int cx = int(x / kHeatCell), cy = int(y / kHeatCell);
    if (cx < 0 || cy < 0 || cx >= hw || cy >= hh) return 0;
    return heatGrid[size_t(cy) * hw + cx];
}

namespace {
// Is the line from the blower to (x, y) open? 4 px steps, half a wall block.
bool windReaches(const Blower& b, float x, float y) {
    float ex = x - b.x, ey = y - b.y, len = std::sqrt(ex * ex + ey * ey);
    int steps = int(len / 4);
    for (int i = 1; i < steps; i++) {
        float t = i * 4 / len;
        if (solidAt(b.x + ex * t, b.y + ey * t)) return false;
    }
    return true;
}

// This tick's wind on every particle: push, exposure, lean.
void applyWind() {
    for (Particle& p : parts) {
        float wx = 0, wy = 0, strength = 0;
        for (const Blower& b : blowers) {
            float ex = p.x - b.x, ey = p.y - b.y, along = ex * b.dx + ey * b.dy;
            if (along <= 0 || along >= kBlowRange) continue;
            float dist = std::sqrt(ex * ex + ey * ey), c = along / dist;
            if (c < kBlowCos) continue;
            // Full strength in the middle of the cone out to 60% of the range, fading to 0 at its edge and its end.
            float s = std::sqrt((c - kBlowCos) / (1 - kBlowCos)) * std::min(1.f, 2.5f * (1 - along / kBlowRange));
            if (s <= 0 || !windReaches(b, p.x, p.y)) continue;
            wx += b.dx * s, wy += b.dy * s, strength += s;
        }
        strength = std::min(strength, 1.f);
        if (strength > 0) {
            if (p.jet) p.vx += wx * kBlowJet, p.vy += wy * kBlowJet;
            else p.x += wx * kBlowPush, p.y += wy * kBlowPush;
            p.blown = std::min(1.f, p.blown + strength / (kBlowOut * kFps));
            p.settled = false;  // the wind moves it
        } else {
            p.blown = std::max(0.f, p.blown - kRecover / kFps);
        }
        // The lean follows the wind over about a sixth of a second.
        p.windX += (wx - p.windX) * 0.1f, p.windY += (wy - p.windY) * 0.1f;
    }
    blowers.clear();
}

// Which players stand in fire now; mobs whose state changed are told.
// Players and fire: the flames burning round a player, and the ones caught on them, that someone else fired. Each hurts
// (DM: burned) by kBurnHurt a second, up to kBurnHurtMax; a player's own fire never hurts them.
constexpr float kBurnHurt = 9, kBurnHurtMax = 25;
void contacts(const std::vector<Collider>& players, const std::vector<CByondValue>& mobs) {
    for (size_t n = 0; n < players.size(); n++) {
        const Collider& c = players[n];
        const u4c me = uidOf(mobs[n]);
        int flames = 0;
        if (!parts.empty())
            forNear(c.x, c.y, kTouch, [&](int j) {
                if (j >= int(parts.size())) return;
                const Particle& p = parts[j];
                float ex = p.x - c.x, ey = p.y - c.y;
                if (p.owner != me && !p.jet && !p.stuckTo && p.age < int(9.2f * kFps) && p.blown < 0.8f &&
                    ex * ex + ey * ey < kTouch * kTouch)
                    flames++;
            });
        for (const Particle& p : parts)
            if (p.stuckTo == me) flames++;
        if (flames) {
            CByondValue arg = num(std::min(kBurnHurtMax, flames * kBurnHurt) * kSlowEvery / kFps), ret;
            countedCall(&mobs[n], procBurned, &arg, 1, &ret);
        }
        auto it = inFire.find(c.id);
        bool was = it != inFire.end();
        if (bool(flames) == was) continue;
        if (flames) inFire[c.id] = flames;
        else inFire.erase(it);
        CByondValue args[2] = {num(flames ? 1.f : 0.f), num(float(flames))}, ret;
        countedCall(&mobs[n], procContact, args, 2, &ret);
    }
}
}  // namespace

void step(const std::vector<Collider>& players, const std::vector<CByondValue>& mobs) {
    auto t0 = std::chrono::steady_clock::now();
    long w0 = writes, c0 = calls;
    tick++;
    for (Particle& p : parts) p.age++;
    std::erase_if(parts, [](Particle& p) {
        if (p.age < kLife && p.blown < 1 && (!p.stuckTo || p.stuckAge < kStuckLife)) return false;  // burnt or blown out
        remove(p);
        return true;
    });
    if (parts.empty()) {
        blowers.clear();
        hot.clear();
        if (tick % kSlowEvery == kSlowEvery / 2 && !lights.empty()) stepLights();
        if (tick % kSlowEvery == 0 && !inFire.empty()) contacts(players, mobs);
        return;
    }
    // A flame that has landed and stopped settles: it skips motion and relaxation from then on (most of a fire's
    // life), until the wind moves it.
    const bool fields = forces::any();
    for (Particle& p : parts) {
        if (fields && !p.stuckTo) {  // the powers' force fields: a pull or push wakes a settled flame; stasis holds it
            float ax, ay;
            if (forces::sample(p.x, p.y, ax, ay)) {
                p.vx = p.vy = 0, p.ox = p.x, p.oy = p.y;
                continue;
            }
            if (ax * ax + ay * ay > 1e-4f) p.settled = false, p.vx += ax, p.vy += ay;
        }
        if (!p.settled && !p.jet && !p.stuckTo && p.age > int(1.5f * kFps) && p.vx * p.vx + p.vy * p.vy < 0.0625f)
            p.settled = true;
        if (p.settled) continue;
        p.vx *= p.keep, p.vy *= p.keep;
        p.ox = p.x, p.oy = p.y;
        p.x += p.vx, p.y += p.vy;
    }
    applyWind();
    rebuildGrid();
    for (int i = 0; i < int(parts.size()); i++)
        if (!parts[i].settled) relax(i);
    for (Particle& p : parts) {
        if (p.settled) {
            p.score = heat(p) * (1 + 0.55f * std::min(p.density, 4.f));
            continue;
        }
        if (p.stuckTo) {
            // Riding its body: back onto its pixel (the relaxation may have nudged it), burning down, charring.
            float x, y;
            if (blood::cellWorld(p.stuckTo, p.stuckCell, x, y)) {
                p.x = p.ox = x, p.y = p.oy = y, p.vx = p.vy = 0;
                p.stuckAge++;
                blood::scorch(p.stuckTo, p.stuckCell, kScorch / kStuckLife);
            } else {
                p.stuckTo = 0;  // its body (or that part of it) is gone: it falls off and burns on the floor
            }
            p.score = heat(p) * (1 + 0.55f * std::min(p.density, 4.f));
            continue;
        }
        collideWalls(p);
        p.vx = p.x - p.ox, p.vy = p.y - p.oy;
        if (p.jet || (p.age < 3 * kFps && p.vx * p.vx + p.vy * p.vy > 0.09f)) {
            // A flame still moving (a streak, or one sliding to a stop) over a body? Checked halfway along this tick's
            // move and at its end, so a fast streak cannot skip a limb.
            u4c body;
            int cell;
            for (float t : {0.5f, 1.f}) {
                if (!blood::catchFire(p.ox + (p.x - p.ox) * t, p.oy + (p.y - p.oy) * t, p.owner, body, cell) ||
                    body == p.triedBody)
                    continue;
                p.triedBody = body;
                if (unit(rng) < kCatchChance) {
                    p.stuckTo = body, p.stuckCell = cell, p.stuckAge = 0;
                    p.jet = false, p.vx = p.vy = 0;
                    blood::cellWorld(body, cell, p.x, p.y);
                }
                break;
            }
            if (p.stuckTo) {
                p.score = heat(p);
                continue;
            }
        }
        if (p.jet && p.vx * p.vx + p.vy * p.vy < kJetSpeed * kJetSpeed) p.jet = false;
        p.score = heat(p) * (1 + 0.55f * std::min(p.density, 4.f));
    }
    // The suppression below wants the grid as positions are now; it only matters if someone can see some fire.
    bool anyWatched = false;
    for (const Particle& p : parts)
        if (watched(p.x, p.y)) {
            anyWatched = true;
            break;
        }
    if (anyWatched) rebuildGrid();
    auto t1 = std::chrono::steady_clock::now();
    // Clusters: which cells draw as one blaze this tick.
    struct Sum {
        int n = 0;
        float heat = 0, x = 0, y = 0;
    };
    std::unordered_map<int, Sum> sums;
    const int cw = solidMap.w * kTilePx / kClusterPx + 1;
    auto cellOf = [&](const Particle& p) { return int(p.y / kClusterPx) * cw + int(p.x / kClusterPx); };
    auto mergeable = [](const Particle& p) { return !p.jet && !p.stuckTo && p.age < int(9.2f * kFps) && heat(p) > 0.15f; };
    for (const Particle& p : parts)
        if (mergeable(p) && watched(p.x, p.y)) {
            Sum& s = sums[cellOf(p)];
            float h = heat(p);
            s.n++, s.heat += h, s.x += p.x * h, s.y += p.y * h;
        }
    if (!mergeOn) sums.clear();
    for (auto it = sums.begin(); it != sums.end();)
        if (it->second.n >= (blazes.count(it->first) ? kKeepAt : kMergeAt)) ++it;
        else it = sums.erase(it);
    drawnLast = 0;
    for (int i = 0; i < int(parts.size()); i++) {
        Particle& p = parts[i];
        if (!watched(p.x, p.y)) continue;  // nobody can see it: nothing to draw (it catches up when seen)
        p.merged = mergeable(p) && sums.count(cellOf(p));
        if (p.merged) {
            if (!p.hidden) {
                CByondValue none = nullValue();
                countedWrite(&p.obj, vars.loc, &none);
                p.hidden = true, p.tx = p.ty = INT_MIN;
            }
            continue;
        }
        p.hidden = false;
        drawnLast++;
        int level = levelFor(p.score, p.age);
        if (p.stuckTo) level = std::min(level, heat(p) > 0.45f ? 2 : 1);  // a caught flame is smaller: f2, then f1
        if (level >= 3) {
            // Only the biggest near it stays big (ties go to the lower index): one big flame a clump.
            bool beaten = false;
            forNear(p.x, p.y, kBigReach, [&](int j) {
                if (j == i || beaten || parts[j].jet) return;
                float ex = parts[j].x - p.x, ey = parts[j].y - p.y;
                if (ex * ex + ey * ey >= kBigReach * kBigReach) return;
                if (parts[j].score > p.score || (parts[j].score == p.score && j < i)) beaten = true;
            });
            if (beaten) level = 2;
        }
        show(p, level);
    }
    drawBlazes(sums, cw);
    // Light, contact and the heat map (boiling, burning) need not follow every tick: every kSlowEvery-th, the lights
    // half a period after the rest so the two never land on the same tick.
    if (tick % kSlowEvery == 0) {
        contacts(players, mobs);
        snapshotHeat();
    }
    if (tick % kSlowEvery == kSlowEvery / 2) stepLights();
    auto t2 = std::chrono::steady_clock::now();
    auto us = [](auto a, auto b) { return std::chrono::duration<float, std::micro>(b - a).count(); };
    simUs = simUs * 0.95f + us(t0, t1) * 0.05f, drawUs = drawUs * 0.95f + us(t1, t2) * 0.05f;
    writesPerTick = writesPerTick * 0.95f + (writes - w0) * 0.05f, callsPerTick = callsPerTick * 0.95f + (calls - c0) * 0.05f;
}

int count() { return int(parts.size()); }
int drawnCount() { return drawnLast; }
int settledCount() {
    int n = 0;
    for (const Particle& p : parts) n += p.settled;
    return n;
}
void setMerge(bool on) { mergeOn = on; }
std::string profile() {
    char buf[200];
    std::snprintf(buf, sizeof buf, "per tick: %.0f writes, %.1f proc calls; sim %.0f us, draw %.0f us (lights, contacts incl.)",
                  writesPerTick, callsPerTick, simUs, drawUs);
    return buf;
}
int stuckCount() {
    int n = 0;
    for (const Particle& p : parts) n += p.stuckTo != 0;
    return n;
}

// Puts every fire out: the flames, the patches drawing merged ones, the lights, the heat map (so nothing goes on boiling
// or burning) and who was standing in fire.
void clear() {
    CByondValue none = nullValue();
    for (Particle& p : parts) remove(p);
    parts.clear();
    for (auto& [k, b] : blazes) {
        countedWrite(&b.obj, vars.loc, &none);
        blazePool.push_back(b.obj);
    }
    blazes.clear();
    for (auto& [k, l] : lights) {
        countedWrite(&l.obj, vars.loc, &none);
        ByondValue_DecRef(&l.obj);
    }
    lights.clear();
    hot.clear();
    for (int i : heatTouched) heatGrid[i] = 0;
    heatTouched.clear();
    inFire.clear();
    drawnLast = 0;
}

}  // namespace sim::fire
