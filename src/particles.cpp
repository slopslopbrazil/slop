// Particle liquids by double density relaxation (Clavet, Beaudoin and Poulin, "Particle-based Viscoelastic Fluid
// Simulation", SCA 2005), following the JavaScript implementation in github.com/hongru/fluid (src/ddra.*.js):
//
//   per particle: save the old position, advance by the velocity;
//   relax: for each neighbour j within radius h, q = 1 - r/h; density += q^2, near density += q^3;
//          P = k (density - rest), Pnear = kNear * near; move j by (P + Pnear q) q / 2 along i->j, and i the opposite way;
//   boundaries: a soft push of q^2 / 2 within h of a wall, then a hard clamp;
//   velocity = position - old position.
//
// The constants are that implementation's (h = 20 px, grid = 20 px, rest density 3, k = kNear = 0.5). Its gravity is
// dropped because this view is top-down; in its place a floor drag lets a puddle come to rest. Walls are the maze's
// tiles rather than the canvas edge, and a player is a solid circle that shoves droplets aside (the "resolve
// collisions" step of the paper's prediction-relaxation loop): a droplet pushed by a moving player picks the motion up
// through velocity = position - old position.
//
// Sticky mode adds Clavet's stickiness term for objects: a droplet within d_stick of a player's surface is pulled
// toward it by k_stick * d * (1 - d / d_stick), d being its distance from the surface. The equation here is the form
// the paper is generally cited with (not checked against the paper itself); two secondary sources confirm the idea (an attraction
// impulse within a distance of the object): a slide summary of the paper, and Goto et al., "The Efficient and Robust
// Sticky Viscoelastic Material Simulation" (SIGGRAPH 2014 poster), which builds on it. Because a clinging droplet is
// pulled along as the player moves, the water wraps round and trails them; how many cling sets the player's drag.
//
// Two kinds of liquid share the simulation, so they push on each other and mix: water, and blood, which keeps less of
// its velocity each tick (more floor drag, so it moves sluggishly), never clings, and slows a player wading through it.
// A reservoir is a rectangle of tiles topped up every tick to a number of droplets per tile, so it stays full however
// much is carried out of it.
//
// A player wades: water is never kept out of where they stand, so walking through a pond never leaves dry floor
// (only in sticky mode is there a small solid core, kCoreRadius, for water to cling to). Out to kWake, water gets the
// player's motion through an impulse of the form of Clavet's viscosity impulse (Algorithm 5 of the paper, in the form it
// is generally cited with; not checked against the paper itself): for
// inward relative speed u along the line from the player, I = (1 - q)(sigma u + beta u^2), q = r / kWake, applied to
// the droplet along that line. Only water the player moves toward is pushed, and only radially, so water to the side
// flows past rather than being carried along; the pushed water raises the density ahead, which the relaxation passes
// on through the pond as a wave, and behind the player the lower density draws the water back in. sigma and beta
// here are tuned by hand.
//
// Water also has a surface that carries waves: a height grid at block resolution (8 px) under the droplets, stepped by
// Hugo Elias's 2D water algorithm as the tutorials built on it give it (e.g. Microsoft's "Building the Realistic Water
// Ripples Sample in Silverlight"): next = (sum of the 4 neighbours of current) / 2 - next, times a damping factor, then
// the two buffers swap. It runs only where there is water (dry cells are held at 0, so waves bounce off the pond's
// edges and walls), every kRippleEvery ticks so the rings spread at a walking pace, and a player moving through water
// presses the surface down under them each tick, which leaves round waves and a wake spreading behind.
//
// A water droplet's look comes from depth and that surface: depth is how much water lies within kDepthRadius cells of
// it (a summed-area table over droplets per cell), so the water is faint near its edges and more opaque and deeper in
// colour toward the middle; a wave crest draws lighter, a trough darker.
//
// Each blood droplet is shaded by its density (the sum of q^2 the relaxation computes anyway): crowded droplets in the middle
// of a pond draw darker and opaque, sparse ones at its edge lighter and more see-through. That is presentation only.
#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <random>

#include "liquid.h"
#include <chrono>

namespace sim {

bool parseColor(const char* t, Rgb& out) {
    unsigned r, g, b;
    if (!t || std::sscanf(t, "#%2x%2x%2x", &r, &g, &b) != 3) return false;
    out = {int(r), int(g), int(b)};
    return true;
}

}  // namespace sim

namespace sim::particles {
namespace {

constexpr float kH = 20;             // interaction radius, px (hongru: particleRadius)
constexpr float kRest = 3;           // rest density (hongru: pressure - 3)
constexpr float kStiff = 0.5f;       // k
constexpr float kStiffNear = 0.5f;   // kNear
constexpr float kDropRadius = 6;     // a droplet's own size: how close it may come to a wall or a player
constexpr float kMaxSpeed = 14;      // px per tick; under half a tile, so nothing tunnels through a wall
constexpr float kStickDist = 14;     // d_stick, px from the player's surface
constexpr float kCoreRadius = 7;     // px: the solid part of a wading player
constexpr float kWake = 20;          // px: how far from the player's centre water feels them move
constexpr float kWadeSigma = 0.25f;  // sigma: the linear part of the wading impulse
constexpr float kWadeBeta = 0.02f;   // beta: the quadratic part
constexpr float kStick = 0.35f;      // k_stick, per tick
constexpr int kHitTicks = 15;        // how long a droplet flashes after a hit (0.25 s at 60 fps)
constexpr int kShades = 5;           // density shades per kind
constexpr int kRippleEvery = 3;          // ticks per surface step: rings spread about 3.5 tiles a second
constexpr float kRippleDamping = 0.94f;  // kept each surface step (the tutorials' 0.94)
constexpr float kRippleInject = 0.4f;    // surface pressed down per px a tick a wading player moves
constexpr float kWaveStep = 0.8f;        // surface height per wave shade
constexpr int kWaveLevels = 5;           // trough .. crest
constexpr int kDepthRadius = 6;          // cells (8 px) round a droplet counted as its depth: a 13x13 window
constexpr float kDepthFull = 110;        // water droplets in that window that count as full depth (a full room has ~125)
constexpr int kDepthLevels = 6;
constexpr int kSpawnPerTick = 24;    // a reservoir adds at most this many droplets a tick
constexpr float kSpawnGap = 9;       // a reservoir only fills a spot with no droplet this close: a gap, not a squeeze

struct KindInfo {
    const char* name;
    Rgb color;
    int alphaEdge, alphaDeep;  // a droplet's opacity at the pond's edge and in its middle (water: opaque, as its plane
                               // master makes the whole surface see-through and outlines it)
    float floorDrag;   // velocity kept each tick (replaces gravity, which a top-down floor does not have)
    int cap;           // most droplets of this kind at once
    bool canStick;     // clings to players in sticky mode
    int dragFull;      // this many droplets on a player is full drag (0: this kind never slows anyone)
    bool dragNeedsSticky;
    const char* flash; // the hit colour, chosen to stand out against the liquid
};
KindInfo kinds[KindCount] = {
    {"water", {110, 185, 225}, 255, 255, 0.96f, 2000, true, 40, true, "#ff3b30"},
    {"blood", {128, 6, 10}, 175, 250, 0.90f, 1200, false, 30, false, "#ffe14a"},
    {"red energy", {255, 40, 70}, 150, 255, 0.95f, 700, false, 0, false, "#ffffff"},
    {"blue energy", {30, 140, 255}, 150, 255, 0.95f, 700, false, 0, false, "#ffffff"},
    {"purple energy", {170, 50, 255}, 150, 255, 0.95f, 700, false, 0, false, "#ffffff"},
};
int colorVersion[KindCount] = {};  // bumped by setColor so every droplet rewrites its colour
bool showCollisions = false, stickyOn = false;

struct Particle {
    float x, y, ox, oy, vx = 0, vy = 0;
    Kind kind;
    CByondValue obj;                 // persistent reference to the /obj that shows it
    int tx = INT_MIN, ty = INT_MIN;  // the tile it was last placed on
    int shownX = INT_MIN, shownY = INT_MIN;
    float density = 0;               // from the last relaxation
    int hit = 0;                     // ticks left flashing
    int shownShade = -1, shownVersion = -1;
    float boil = 0;                  // 0..1: how much fire has boiled it; at 1 it is vapour
    int life = -1;                   // energy: ticks left (-1: lasts)
    int lifeMax = 1;
    bool held = false;               // a stasis field holds it still this tick
    bool awake = true;               // simulated and drawn this tick: a player can see it (or nearly)
    int simmer = 0;                  // ticks left simmering
    bool simmering = false;          // as last told to DM
};

struct Reservoir {
    Kind kind;
    int x1, y1, x2, y2;  // tiles, inclusive
    int target;
};

std::vector<Particle> parts;
std::vector<Reservoir> reservoirs;
CByondValue dropTypes[KindCount];
std::mt19937 rng(12345);
int counts[KindCount] = {};
// Object pools: a droplet boiled away or cleared keeps its object for the next droplet of its kind, so a refilling
// room reuses objects instead of making new ones (a new water droplet's New() also builds its outline image); bubbles
// come round a fixed ring of objects. Making and deleting objects is what costs DM time, not moving them.
std::vector<CByondValue> dropPool[KindCount];
CByondValue bubbleType;
constexpr int kBubblePool = 160;  // at 2 a tick and ~1.2 s a bubble, a little over what can be showing at once
std::vector<CByondValue> bubblePool;
int nextBubble = 0;
u4c procPop = 0;
u4c procSimmer = 0;  // the droplet proc boiling calls

// Neighbour search: a uniform grid of h-sized buckets rebuilt every step, as hongru's FluidCollection does.
int gw = 0, gh = 0;
std::vector<int> bucketHead, nextInBucket;
void rebuildGrid() {
    gw = solidMap.w * kTilePx / int(kH) + 1;
    gh = solidMap.h * kTilePx / int(kH) + 1;
    bucketHead.assign(size_t(gw) * gh, -1);
    nextInBucket.assign(parts.size(), -1);
    for (int i = 0; i < int(parts.size()); i++) {
        int bx = std::clamp(int(parts[i].x / kH), 0, gw - 1), by = std::clamp(int(parts[i].y / kH), 0, gh - 1);
        nextInBucket[i] = bucketHead[size_t(by) * gw + bx];
        bucketHead[size_t(by) * gw + bx] = i;
    }
}

struct Near {
    int j;
    float q, ux, uy;  // q and the unit vector i->j
};
std::vector<Near> nearby;

std::vector<std::pair<int, int>> mixes;  // red-blue pairs touching this tick

// Turns a droplet purple: a fresh, short life, and its colour rewritten.
void mixPurple(Particle& p) {
    if (p.kind != EnergyRed && p.kind != EnergyBlue) return;
    counts[p.kind]--;
    p.kind = EnergyPurple;
    counts[EnergyPurple]++;
    p.life = p.lifeMax = 40 + int(p.life > 0 ? std::min(p.life, 40) : 0);
    p.shownShade = INT_MIN;
}

void relax(int i) {
    Particle& p = parts[i];
    float density = 0, nearDensity = 0;
    nearby.clear();
    int bx = int(p.x / kH), by = int(p.y / kH);
    for (int dy = -1; dy <= 1; dy++)
        for (int dx = -1; dx <= 1; dx++) {
            int cx = bx + dx, cy = by + dy;
            if (cx < 0 || cy < 0 || cx >= gw || cy >= gh) continue;
            for (int j = bucketHead[size_t(cy) * gw + cx]; j != -1; j = nextInBucket[j]) {
                if (j == i) continue;
                float ex = parts[j].x - p.x, ey = parts[j].y - p.y, r2 = ex * ex + ey * ey;
                if (r2 >= kH * kH || r2 < 1e-8f) continue;  // the square root only for real neighbours
                float r = std::sqrt(r2), q = 1 - r / kH;
                density += q * q;
                nearDensity += q * q * q;
                nearby.push_back({j, q, ex / r, ey / r});
            }
        }
    p.density = density;
    // Red and blue energy that touch mix into purple (both droplets), marked here and turned after the pass.
    if (p.kind == EnergyRed || p.kind == EnergyBlue) {
        Kind other = p.kind == EnergyRed ? EnergyBlue : EnergyRed;
        for (const Near& n : nearby)
            if (parts[n.j].kind == other && n.q > 1 - 6.f / kH) {
                mixes.push_back({i, n.j});
                break;
            }
    }
    const float pressure = kStiff * (density - kRest), nearPressure = kStiffNear * nearDensity;
    for (const Near& n : nearby) {
        float d = (pressure + nearPressure * n.q) * n.q / 2;
        if (parts[n.j].awake) {  // a frozen neighbour holds still: it pushes back but is not pushed
            parts[n.j].x += n.ux * d;
            parts[n.j].y += n.uy * d;
            p.x -= n.ux * d;
            p.y -= n.uy * d;
        } else {
            p.x -= n.ux * d * 2;
            p.y -= n.uy * d * 2;
        }
    }
}

// Walls: within h of a solid box a droplet gets hongru's soft push (q^2 / 2 away from it); closer than its own radius,
// or inside, it is moved straight out. An intact wall tile is one 32 px box; a drilled one is its remaining 8 px
// blocks, so water runs into whatever the drill has opened.
void collideBox(Particle& p, float left, float bottom, float size) {
    float right = left + size, top = bottom + size;
    float cx = std::clamp(p.x, left, right), cy = std::clamp(p.y, bottom, top);
    float ex = p.x - cx, ey = p.y - cy, d = std::sqrt(ex * ex + ey * ey);
    if (d < 1e-4f) {
        // Inside: leave by the nearest side whose next block over is open.
        float best = 1e9f, nx = 0, ny = 0;
        auto open = [](float x, float y) { return !solidMap.cell(int(std::floor(x / kCellPx)), int(std::floor(y / kCellPx))); };
        auto tryExit = [&](float dist, float ox, float oy, float dx, float dy) {
            if (dist < best && open(ox, oy)) best = dist, nx = dx, ny = dy;
        };
        tryExit(p.x - left, left - 1, p.y, -1, 0);
        tryExit(right - p.x, right + 1, p.y, 1, 0);
        tryExit(p.y - bottom, p.x, bottom - 1, 0, -1);
        tryExit(top - p.y, p.x, top + 1, 0, 1);
        if (best < 1e8f) p.x += nx * (best + kDropRadius), p.y += ny * (best + kDropRadius);
        p.hit = kHitTicks;
        return;
    }
    float ux = ex / d, uy = ey / d;
    if (d < kH) {
        float q = 1 - d / kH;
        p.x += ux * q * q * 0.5f, p.y += uy * q * q * 0.5f;
        d += q * q * 0.5f;
    }
    if (d < kDropRadius) {
        p.x += ux * (kDropRadius - d), p.y += uy * (kDropRadius - d);
        p.hit = kHitTicks;
    }
}

void collideWalls(Particle& p) {
    int tx0 = int(std::floor((p.x - kH) / kTilePx)), tx1 = int(std::floor((p.x + kH) / kTilePx));
    int ty0 = int(std::floor((p.y - kH) / kTilePx)), ty1 = int(std::floor((p.y + kH) / kTilePx));
    for (int ty = ty0; ty <= ty1; ty++)
        for (int tx = tx0; tx <= tx1; tx++) {
            if (!solidMap.wall(tx, ty)) continue;
            if (solidMap.full(tx, ty)) {
                collideBox(p, float(tx * kTilePx), float(ty * kTilePx), kTilePx);
                continue;
            }
            for (int j = 0; j < kCellsPerTile; j++)
                for (int i = 0; i < kCellsPerTile; i++) {
                    int cx = tx * kCellsPerTile + i, cy = ty * kCellsPerTile + j;
                    if (solidMap.cell(cx, cy)) collideBox(p, float(cx * kCellPx), float(cy * kCellPx), kCellPx);
                }
        }
}

// A wading player: the wading impulse within kWake, a solid core, and in sticky mode a pull toward the core's surface.
// Droplets within the wake (or clinging) count toward that player's drag, per kind.
void collidePlayers(Particle& p, const std::vector<Collider>& players, std::vector<int>& onPlayer) {
    const KindInfo& k = kinds[p.kind];
    const bool sticks = stickyOn && k.canStick;
    const float reach = kCoreRadius + kDropRadius;
    for (size_t n = 0; n < players.size(); n++) {
        const Collider& c = players[n];
        float ex = p.x - c.x, ey = p.y - c.y, d = std::sqrt(ex * ex + ey * ey);
        if (d >= std::max(kWake, reach + kStickDist)) continue;
        if (d < 1e-4f) ex = c.vx, ey = c.vy, d = std::sqrt(ex * ex + ey * ey);  // dead centre: out the way it moves
        if (d < 1e-4f) ex = 1, ey = 0, d = 1;
        float ux = ex / d, uy = ey / d;
        if (d < kWake) {
            // u: how fast the player closes on the droplet along the line between them (droplet's motion this step
            // is p - old p, as velocity is in this method).
            float u = (c.vx - (p.x - p.ox)) * ux + (c.vy - (p.y - p.oy)) * uy;
            if (u > 0) {
                float impulse = (1 - d / kWake) * (kWadeSigma * u + kWadeBeta * u * u);
                p.x += ux * impulse, p.y += uy * impulse;
            }
        }
        if (d < reach) {
            p.hit = kHitTicks;  // touching the player's legs
            if (sticks) {       // clinging water needs a surface to cling to
                p.x += ux * (reach - d), p.y += uy * (reach - d);
                d = reach;
            }
        }
        if (sticks && d < reach + kStickDist) {
            float s = d - reach;  // distance from the core's surface
            float pull = kStick * s * (1 - s / kStickDist);
            p.x -= ux * pull, p.y -= uy * pull;
        }
        bool wading = d < kWake;
        if (k.dragFull && (sticks ? d < reach + kStickDist : !k.dragNeedsSticky && wading)) onPlayer[n * KindCount + p.kind]++;
    }
}

// --- Water's surface: ripples and depth, on the block grid ---
int rw = 0, rh = 0, surfaceTick = 0;
std::vector<float> ripCur, ripPrev;
std::vector<uint16_t> perCell;  // water droplets per cell this tick
std::vector<uint8_t> wet;
std::vector<int> sat;           // summed-area table of perCell, (rw+1) x (rh+1)

void surfaceInit() {
    rw = solidMap.w * kCellsPerTile, rh = solidMap.h * kCellsPerTile;
    ripCur.assign(size_t(rw) * rh, 0), ripPrev.assign(size_t(rw) * rh, 0);
    perCell.assign(size_t(rw) * rh, 0), wet.assign(size_t(rw) * rh, 0);
    sat.assign(size_t(rw + 1) * (rh + 1), 0);
}

int cellOf(float x, float y) {
    int cx = std::clamp(int(x / kCellPx), 0, rw - 1), cy = std::clamp(int(y / kCellPx), 0, rh - 1);
    return cy * rw + cx;
}

// The surface is worked out only round the water that is awake (its bounding box, plus a margin as wide as the depth
// window); with none awake, not at all.
void surfaceStep(const std::vector<Collider>& players) {
    if (!rw) return;
    int bx0 = INT_MAX, by0 = INT_MAX, bx1 = INT_MIN, by1 = INT_MIN;
    for (const Particle& p : parts)
        if (p.kind == Water && p.awake) {
            int c = cellOf(p.x, p.y);
            bx0 = std::min(bx0, c % rw), bx1 = std::max(bx1, c % rw), by0 = std::min(by0, c / rw), by1 = std::max(by1, c / rw);
        }
    if (bx0 == INT_MAX) return;
    const int m = kDepthRadius + 3;
    const int x0 = std::max(0, bx0 - m), x1 = std::min(rw, bx1 + m + 1), y0 = std::max(0, by0 - m), y1 = std::min(rh, by1 + m + 1);
    for (int y = y0; y < y1; y++) std::fill(&perCell[size_t(y) * rw + x0], &perCell[size_t(y) * rw + x1], 0);
    for (const Particle& p : parts)
        if (p.kind == Water) {
            int cx = int(p.x / kCellPx), cy = int(p.y / kCellPx);
            if (cx >= x0 && cx < x1 && cy >= y0 && cy < y1) perCell[size_t(cy) * rw + cx]++;
        }
    // Depth: a summed-area table over the box (zero along its low edges), so any window in it is four lookups.
    for (int x = x0; x <= x1; x++) sat[size_t(y0) * (rw + 1) + x] = 0;
    for (int y = y0; y <= y1; y++) sat[size_t(y) * (rw + 1) + x0] = 0;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++)
            sat[size_t(y + 1) * (rw + 1) + x + 1] = perCell[size_t(y) * rw + x] + sat[size_t(y) * (rw + 1) + x + 1] +
                                                    sat[size_t(y + 1) * (rw + 1) + x] - sat[size_t(y) * (rw + 1) + x];
    // A wading player presses the surface down where they stand.
    for (const Collider& c : players) {
        int i = cellOf(c.x, c.y);
        float speed = std::sqrt(c.vx * c.vx + c.vy * c.vy);
        if (perCell[i] || wet[i]) ripCur[i] -= kRippleInject * speed;
    }
    if (++surfaceTick % kRippleEvery) return;
    // Water is where a droplet is in the cell or next to it; the rest is held flat.
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            bool any = false;
            for (int dy = -1; dy <= 1 && !any; dy++)
                for (int dx = -1; dx <= 1 && !any; dx++) {
                    int nx = x + dx, ny = y + dy;
                    any = nx >= 0 && ny >= 0 && nx < rw && ny < rh && perCell[size_t(ny) * rw + nx];
                }
            wet[size_t(y) * rw + x] = any && !solidMap.cell(x, y);
        }
    auto at = [&](int x, int y) { return x < x0 || y < y0 || x >= x1 || y >= y1 ? 0.f : ripCur[size_t(y) * rw + x]; };
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            size_t i = size_t(y) * rw + x;
            if (!wet[i]) {
                ripPrev[i] = 0;
                continue;
            }
            ripPrev[i] = ((at(x - 1, y) + at(x + 1, y) + at(x, y - 1) + at(x, y + 1)) / 2 - ripPrev[i]) * kRippleDamping;
        }
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) std::swap(ripCur[size_t(y) * rw + x], ripPrev[size_t(y) * rw + x]);
}

// A water droplet's look: depth level (0 edge .. kDepthLevels-1 deep) and wave level (0 trough .. kWaveLevels-1 crest),
// as one number.
int waterShade(const Particle& p) {
    int cx = std::clamp(int(p.x / kCellPx), 0, rw - 1), cy = std::clamp(int(p.y / kCellPx), 0, rh - 1);
    int x0 = std::max(0, cx - kDepthRadius), x1 = std::min(rw, cx + kDepthRadius + 1);
    int y0 = std::max(0, cy - kDepthRadius), y1 = std::min(rh, cy + kDepthRadius + 1);
    int n = sat[size_t(y1) * (rw + 1) + x1] - sat[size_t(y0) * (rw + 1) + x1] - sat[size_t(y1) * (rw + 1) + x0] +
            sat[size_t(y0) * (rw + 1) + x0];
    int depth = std::min(kDepthLevels - 1, int(std::min(1.f, n / kDepthFull) * kDepthLevels));
    int wave = std::clamp(int(std::lround(ripCur[size_t(cy) * rw + cx] / kWaveStep)), -2, 2) + 2;
    return depth * kWaveLevels + wave;
}

void waterColor(const Rgb& c, int shade, char* out, int& alpha) {
    float t = (shade / kWaveLevels) / float(kDepthLevels - 1);  // 0 shallow .. 1 deep
    int w = shade % kWaveLevels - 2;                             // -2 trough .. 2 crest
    float k = (1.15f - 0.35f * t) * (1 + 0.04f * w);
    float toWhite = std::max(0, w) * 0.06f;
    auto ch = [&](int v) { return std::clamp(int(v * k + (255 - v) * toWhite), 0, 255); };
    std::snprintf(out, 8, "#%02x%02x%02x", ch(c.r), ch(c.g), ch(c.b));
    // Each pixel of a pond is covered by a few overlapping droplets, whose alphas add up: per droplet this runs from
    // about 12% (edge) to 33% (middle), which comes to roughly 30% to 60% on screen.
    alpha = std::clamp(int(30 + 55 * t + 4 * w), 15, 255);
}

// The droplet's colour for a shade: shade 0 (sparse, the pond's edge) is the colour lightened toward white and at the
// kind's edge opacity, kShades-1 (crowded, the middle) the colour darkened and at its deep opacity.
// Blood's look by how crowded the droplet is: as real blood, by absorption, not whitening: a thin edge is a brighter,
// more see-through red (1.3x the colour), the deep middle a near-black maroon (0.45x). No channel is pushed toward
// white, which read as pink.
void shadeColor(const KindInfo& kind, int shade, char* out, int& alpha) {
    const Rgb& c = kind.color;
    float t = shade / float(kShades - 1);  // 0 edge .. 1 middle
    float k = 1.3f - 0.85f * t;
    auto ch = [&](int v) { return std::clamp(int(v * k), 0, 255); };
    std::snprintf(out, 8, "#%02x%02x%02x", ch(c.r), ch(c.g), ch(c.b));
    alpha = int(kind.alphaEdge + (kind.alphaDeep - kind.alphaEdge) * t);
}

int shadeFor(float density) {
    float t = std::clamp((density - 0.6f) / (kRest + 0.6f - 0.6f), 0.f, 1.f);
    return std::min(kShades - 1, int(t * kShades));
}

// Colour and alpha in one write, as #rrggbbaa: half the writes, and one appearance change, not two.
void writeColorAlpha(Particle& p, int r, int g, int b, int a) {
    char c[10];
    std::snprintf(c, sizeof c, "#%02x%02x%02x%02x", r, g, b, std::clamp(a, 0, 255));
    CByondValue v = str(c);
    Byond_WriteVarByStrId(&p.obj, vars.color, &v);
}

void writeColor(Particle& p, const char* color, int alpha) {
    CByondValue c = str(color), a = num(float(alpha));
    Byond_WriteVarByStrId(&p.obj, vars.color, &c);
    Byond_WriteVarByStrId(&p.obj, vars.alpha, &a);
}

// Shows a droplet: its /obj sits on the tile under it, offset by whole pixels. Only what changed is written.
void show(Particle& p) {
    int tx = int(std::floor(p.x / kTilePx)), ty = int(std::floor(p.y / kTilePx));
    if (tx != p.tx || ty != p.ty) {
        CByondValue t = turfAt(tx, ty);
        Byond_WriteVarByStrId(&p.obj, vars.loc, &t);
        p.tx = tx, p.ty = ty;
    }
    // Water's icon is 32x32, blood's 16x16: either way centred on the droplet.
    const float half = p.kind == Water ? kTilePx / 2.0f : 8;
    int sx = int(std::lround(p.x - tx * kTilePx - half)), sy = int(std::lround(p.y - ty * kTilePx - half));
    if (sx != p.shownX) {
        CByondValue v = num(float(sx));
        Byond_WriteVarByStrId(&p.obj, vars.pixel_x, &v);
        p.shownX = sx;
    }
    if (sy != p.shownY) {
        CByondValue v = num(float(sy));
        Byond_WriteVarByStrId(&p.obj, vars.pixel_y, &v);
        p.shownY = sy;
    }
    if (p.hit) p.hit--;
    const bool flash = showCollisions && p.hit > 0;
    int shade = flash ? -2 : p.kind == Water ? waterShade(p) : shadeFor(p.density);
    if (isEnergy(p.kind))  // energy: 4 density steps by 4 life steps (few looks, few writes)
        shade = (shade * 4 / kShades) * 4 + (p.life >= 0 ? std::min(3, p.life * 4 / std::max(1, p.lifeMax)) : 3);
    if (shade == p.shownShade && p.shownVersion == colorVersion[p.kind]) return;
    if (flash) {
        writeColor(p, kinds[p.kind].flash, 255);
    } else if (p.kind == Water) {
        char c[8];
        int alpha;
        waterColor(kinds[p.kind].color, shade, c, alpha);
        writeColor(p, c, alpha);
    } else if (isEnergy(p.kind)) {
        // Energy: drawn over itself (not added), so where it crowds it builds up into the solid colour, a little
        // brighter, and its loose edge stays separate glowing dots; it fades out over its life.
        const Rgb& k = kinds[p.kind].color;
        int density = shade / 4, life = shade % 4;
        float t = density / 3.f;
        auto ch = [&](int v) { return std::clamp(int(v + (255 - v) * 0.22f * t), 0, 255); };
        float fade = (life + 1) / 4.f;  // fading over its life
        writeColorAlpha(p, ch(k.r), ch(k.g), ch(k.b), int((150 + 105 * t) * fade));
    } else {
        char c[8];
        int alpha;
        shadeColor(kinds[p.kind], shade, c, alpha);
        writeColor(p, c, alpha);
    }
    p.shownShade = shade, p.shownVersion = colorVersion[p.kind];
}

bool spawn(Kind kind, float x, float y) {
    if (counts[kind] >= kinds[kind].cap) return false;
    int tx = int(std::floor(x / kTilePx)), ty = int(std::floor(y / kTilePx));
    if (solidMap.cell(int(std::floor(x / kCellPx)), int(std::floor(y / kCellPx)))) return false;
    CByondValue t = turfAt(tx, ty), obj = nullValue();
    if (!dropPool[kind].empty()) {  // reuse a pooled droplet: it only needs putting back on the map
        obj = dropPool[kind].back();
        dropPool[kind].pop_back();
        Byond_WriteVarByStrId(&obj, vars.loc, &t);
    } else {
        if (!Byond_New(&dropTypes[kind], &t, 1, &obj)) return false;
        ByondValue_IncRef(&obj);  // keep it past this tick; it goes to the pool when removed
    }
    Particle p{x, y, x, y};
    p.kind = kind;
    p.obj = obj;
    parts.push_back(p);
    counts[kind]++;
    return true;
}

// Is any droplet within r of (x, y)? Uses the grid from this step, so droplets spawned this tick are not seen;
// kSpawnPerTick keeps that small.
bool crowded(float x, float y, float r) {
    int bx = int(x / kH), by = int(y / kH);
    for (int dy = -1; dy <= 1; dy++)
        for (int dx = -1; dx <= 1; dx++) {
            int cx = bx + dx, cy = by + dy;
            if (cx < 0 || cy < 0 || cx >= gw || cy >= gh) continue;
            for (int j = bucketHead[size_t(cy) * gw + cx]; j != -1; j = nextInBucket[j])
                if (j < int(nextInBucket.size())) {
                    float ex = parts[j].x - x, ey = parts[j].y - y;
                    if (ex * ex + ey * ey < r * r) return true;
                }
        }
    return false;
}

// Tops each reservoir up toward its target, placing new droplets in its emptiest spots.
void fillReservoirs() {
    std::uniform_real_distribution<float> unit(0, 1);
    for (const Reservoir& r : reservoirs) {
        int inside = 0;
        float left = float(r.x1 * kTilePx), bottom = float(r.y1 * kTilePx);
        float right = float((r.x2 + 1) * kTilePx), top = float((r.y2 + 1) * kTilePx);
        for (const Particle& p : parts)
            if (p.kind == r.kind && p.x >= left && p.x < right && p.y >= bottom && p.y < top) inside++;
        int want = std::min(kSpawnPerTick, r.target - inside);
        for (int tries = 0; want > 0 && tries < want * 6; tries++) {
            float x = left + kDropRadius + unit(rng) * (right - left - 2 * kDropRadius);
            float y = bottom + kDropRadius + unit(rng) * (top - bottom - 2 * kDropRadius);
            if (crowded(x, y, kSpawnGap)) continue;
            if (fire::heatAt(x, y) > 0) continue;  // not where it is burning: a room on fire boils down, refills after
            if (!spawn(r.kind, x, y)) break;
            want--;
        }
    }
}

}  // namespace

void init(const CByondValue& waterType, const CByondValue& bloodType, const CByondValue& bubble, const CByondValue& energyType) {
    dropTypes[Water] = waterType;
    dropTypes[Blood] = bloodType;
    dropTypes[EnergyRed] = dropTypes[EnergyBlue] = dropTypes[EnergyPurple] = energyType;
    bubbleType = bubble;
    procPop = Byond_AddGetStrId("pop");
    procSimmer = Byond_AddGetStrId("simmer");
    surfaceInit();
}

void setShowCollisions(bool on) { showCollisions = on; }  // show() puts each droplet's colour right next tick
void setSticky(bool on) { stickyOn = on; }
void setColor(Kind kind, Rgb color) {
    kinds[kind].color = color;
    colorVersion[kind]++;
}
int count(Kind kind) { return counts[kind]; }

int bloodNear(float x, float y, float r) {
    int n = 0, bx = int(x / kH), by = int(y / kH);
    for (int dy = -1; dy <= 1; dy++)
        for (int dx = -1; dx <= 1; dx++) {
            int cx = bx + dx, cy = by + dy;
            if (cx < 0 || cy < 0 || cx >= gw || cy >= gh) continue;
            for (int j = bucketHead[size_t(cy) * gw + cx]; j != -1; j = nextInBucket[j]) {
                if (j >= int(parts.size()) || parts[j].kind != Blood) continue;
                float ex = parts[j].x - x, ey = parts[j].y - y;
                if (ex * ex + ey * ey < r * r) n++;
            }
        }
    return n;
}

void addReservoir(Kind kind, int x1, int y1, int x2, int y2, int perTile) {
    reservoirs.push_back({kind, std::min(x1, x2), std::min(y1, y2), std::max(x1, x2), std::max(y1, y2),
                          perTile * (std::abs(x2 - x1) + 1) * (std::abs(y2 - y1) + 1)});
}

int pour(Kind kind, float x, float y, int n) {
    int added = 0;
    std::uniform_real_distribution<float> unit(0, 1);
    for (int k = 0; k < n; k++) {
        // Spread over a small disc so the droplets do not start on top of each other.
        float a = unit(rng) * 6.2831853f, r = std::sqrt(unit(rng)) * 10;
        if (spawn(kind, x + std::cos(a) * r, y + std::sin(a) * r)) added++;
    }
    return added;
}

// A bubble at world px (x, y): the next object of the ring, moved there and told to play (DM: pop).
void bubbleAt(float x, float y, Rgb color) {
    if (ByondValue_IsNull(&bubbleType) || !watched(x, y)) return;
    if (bubblePool.empty()) bubblePool.assign(kBubblePool, nullValue());
    CByondValue& b = bubblePool[nextBubble];
    nextBubble = (nextBubble + 1) % kBubblePool;
    int tx = int(std::floor(x / kTilePx)), ty = int(std::floor(y / kTilePx));
    CByondValue t = turfAt(tx, ty);
    if (ByondValue_IsNull(&b)) {
        if (!Byond_New(&bubbleType, &t, 1, &b)) return;
        ByondValue_IncRef(&b);
    } else {
        Byond_WriteVarByStrId(&b, vars.loc, &t);
    }
    char text[8];
    std::snprintf(text, sizeof text, "#%02x%02x%02x", color.r, color.g, color.b);
    CByondValue args[3] = {num(std::round(x - tx * kTilePx - 8)), num(std::round(y - ty * kTilePx - 8)), str(text)}, ret;
    Byond_CallProcByStrId(&b, procPop, args, 3, &ret);
}

// Takes a droplet off the map into its kind's pool (no longer simmering).
void toPool(Particle& p) {
    if (p.simmering) {
        CByondValue arg = num(0), ret;
        Byond_CallProcByStrId(&p.obj, procSimmer, &arg, 1, &ret);
    }
    CByondValue none = nullValue();
    Byond_WriteVarByStrId(&p.obj, vars.loc, &none);
    dropPool[p.kind].push_back(p.obj);
    counts[p.kind]--;
}

bool spawnEnergy(Kind kind, float x, float y, float vx, float vy, int life) {
    if (!isEnergy(kind) || !spawn(kind, x, y)) return false;
    Particle& p = parts.back();
    p.ox = x - vx, p.oy = y - vy, p.vx = vx, p.vy = vy;
    p.life = p.lifeMax = std::max(1, life);
    return true;
}

int erase(float x, float y, float r) {
    int n = 0;
    std::erase_if(parts, [&](Particle& p) {
        if ((p.x - x) * (p.x - x) + (p.y - y) * (p.y - y) >= r * r) return false;
        toPool(p), n++;
        return true;
    });
    return n;
}


// Fire boils liquid: a droplet touched by burning fire (fire::heatAt, one flame at full heat = 1) fills its boil meter
// over kBoilTime seconds at heat 1, faster with more flames (up to kBoilMaxHeat), giving off wisps as it goes; full,
// it turns into a vapour puff (vapor.cpp) and is gone. Out of the fire the meter stays: it was heated, not cooled.
// The vapour's colour is the liquid's own colour washed toward white, so a recoloured liquid steams in its colour.
//
// Heated liquid bubbles, without moving: a heated water droplet simmers (its DM simmer(1)), which makes the disc it
// adds to the water's outline swell and shrink on a sine loop that the client runs, so the pond's border shakes where
// it is hot; it stops (simmer(0)) kSimmerHold ticks after the heat goes. And now and then (kBubbleChance per tick at
// heat 1) a heated droplet of either kind shows a bubble (its DM bubble(colour)): a ring that grows and pops, in the
// liquid's vapour colour. Both are a call only when something starts; the animation is the client's.
constexpr float kBoilTime = 4, kBoilMaxHeat = 2;
constexpr int kSimmerHold = 90;          // ticks: it keeps simmering 1.5 s after the heat goes, so a flickering edge
                                         // does not toggle it
constexpr float kBubbleChance = 0.012f;  // bubbles a tick per droplet at heat 1 (0.7 a second)
Rgb vaporColor(Kind kind) {
    const Rgb& c = kinds[kind].color;
    auto wash = [](int v) { return int(v + (255 - v) * 0.55f); };
    return {wash(c.r), wash(c.g), wash(c.b)};
}

constexpr int kBubblesPerTick = 2;  // each is a new object the client animates: a boiling pond is capped at 120 a second

void boil() {
    std::uniform_real_distribution<float> unit(0, 1);
    int bubbles = 0;
    for (Particle& p : parts) {
        if (isEnergy(p.kind)) continue;  // energy does not boil
        float h = std::min(fire::heatAt(p.x, p.y), kBoilMaxHeat);
        if (h <= 0) continue;
        p.boil += h / (kBoilTime * 60);
        p.simmer = kSimmerHold;
        if (bubbles < kBubblesPerTick && unit(rng) < kBubbleChance * h) {
            bubbles++;
            bubbleAt(p.x + (unit(rng) - 0.5f) * 10, p.y + (unit(rng) - 0.5f) * 10, vaporColor(p.kind));
        }
        if (p.boil >= 1) vapor::spawn(p.x, p.y, vaporColor(p.kind), 1);
        else if (unit(rng) < h * 0.012f) vapor::spawn(p.x, p.y, vaporColor(p.kind), 0.35f);  // a wisp
    }
    for (Particle& p : parts) {
        if (p.simmer > 0) p.simmer--;
        bool on = p.simmer > 0 && p.boil < 1 && (p.simmering || watched(p.x, p.y));
        if (p.kind == Water && on != p.simmering) {
            CByondValue arg = num(on ? 1.f : 0.f), ret;
            Byond_CallProcByStrId(&p.obj, procSimmer, &arg, 1, &ret);
            p.simmering = on;
        }
    }
    std::erase_if(parts, [](Particle& p) {
        if (p.boil < 1) return false;
        toPool(p);
        return true;
    });
}


void step(const std::vector<Collider>& players, std::vector<float>& drag) {
    // Energy droplets live out their lives; the faded ones go back to the pool.
    std::erase_if(parts, [](Particle& p) {
        if (p.life < 0 || --p.life > 0) return false;
        toPool(p);
        return true;
    });
    boil();
    std::vector<int> onPlayer(players.size() * KindCount, 0);
    drag.assign(players.size(), 0.f);
    // Only liquid a player can see (or nearly) moves; the rest holds where it is until someone comes near.
    for (Particle& p : parts) p.awake = watched(p.x, p.y, 64);
    const bool fields = forces::any();
    for (Particle& p : parts) {
        if (!p.awake) continue;
        p.held = false;
        if (fields) {  // the powers' force fields: pulled, pushed, or held still
            float ax, ay;
            p.held = forces::sample(p.x, p.y, ax, ay);
            if (p.held) p.vx = p.vy = 0;
            else p.vx += ax, p.vy += ay;
            float cx, cy;  // inside a moving orb's ball: carried along with it (not as velocity: no fling when it stops)
            if (!p.held && forces::carry(p.x, p.y, cx, cy)) p.x += cx, p.y += cy, p.ox += cx, p.oy += cy;
        }
        float keep = kinds[p.kind].floorDrag;
        p.vx *= keep, p.vy *= keep;
        float s = std::sqrt(p.vx * p.vx + p.vy * p.vy);
        if (s > kMaxSpeed) p.vx *= kMaxSpeed / s, p.vy *= kMaxSpeed / s;
        p.ox = p.x, p.oy = p.y;
        p.x += p.vx, p.y += p.vy;
    }
    rebuildGrid();
    mixes.clear();
    for (int i = 0; i < int(parts.size()); i++)
        if (parts[i].awake) relax(i);
    for (auto [a, b] : mixes) mixPurple(parts[a]), mixPurple(parts[b]);
    for (Particle& p : parts) {
        if (!p.awake) continue;
        collidePlayers(p, players, onPlayer);
        collideWalls(p);
        if (p.held) p.x = p.ox, p.y = p.oy;  // held still by stasis
        p.vx = p.x - p.ox, p.vy = p.y - p.oy;
    }
    surfaceStep(players);
    for (Particle& p : parts)
        if (p.awake) show(p);
    for (size_t n = 0; n < players.size(); n++) {
        float d = 0;
        for (int k = 0; k < KindCount; k++)
            if (kinds[k].dragFull) d += onPlayer[n * KindCount + k] / float(kinds[k].dragFull);
        drag[n] = std::min(1.f, d);
    }
    fillReservoirs();
}

void clear() {
    CByondValue none = nullValue();
    (void)none;
    for (Particle& p : parts) toPool(p);  // off the map, kept for reuse
    parts.clear();
    for (int& c : counts) c = 0;
}

void clearKind(Kind kind) {
    CByondValue none = nullValue();
    (void)none;
    std::erase_if(parts, [&](Particle& p) {
        if (p.kind != kind) return false;
        toPool(p);
        return true;
    });
}

}  // namespace sim::particles
