// Vapour: the steam liquid gives off when fire boils it (particles.cpp and blood.cpp boil, fire.cpp heats).
//
// Steam is pre-generated, not simulated: nothing in the game reads where vapour is, so it needs no motion of its own.
// icons/steam.dmi is a looping column of puffs rising, swelling, swaying and fading (made by tools/icons.cpp), and the
// client plays it. What the server keeps is one number a tile, its steam: every boil event (spawn) adds to it, and it
// fades by kKeep a tick, so a tile steams while something boils on it and for about a second and a half after. A tile
// with steam shows one steam object (from a pool; never made or deleted while the game runs, only placed), its alpha
// and size by how much steam, in its liquid's vapour colour. Those are written only when they change a step, and only
// where a player can see. The blower thins the steam in its cone. Steam is kept on cells of 2x2 tiles, each column
// scaled up to cover one: a quarter of the objects for the client to draw, which steam is the dearest of to draw.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <unordered_map>

#include "liquid.h"

namespace sim::vapor {
namespace {

constexpr float kKeep = 0.985f;       // steam kept a tick: it fades over about 1.5 s
constexpr int kCell = 2;              // tiles a steam cell is across
constexpr float kShow = 1.2f;         // a cell shows steam from this much
constexpr float kFull = 60;           // this much is full steam
constexpr int kAlphas = 12, kSizes = 4;
constexpr float kBlowThin = 0.9f;     // steam kept a tick in full wind
constexpr float kWindRange = 200, kWindCos = 0.82f;

struct Tile {
    float level = 0;
    float r = 0, g = 0, b = 0;        // colour, weighted by what was added
    float weight = 0;
    CByondValue obj{};
    bool placed = false;
    int shownAlpha = -1, shownSize = -1, shownColor = -1;
};

struct Blower {
    float x, y, dx, dy;
};

CByondValue steamType;
u4c procSize = 0;
std::unordered_map<int, Tile> tiles;  // by tile index
std::vector<CByondValue> pool;
std::vector<Blower> blowers;
int shown = 0;

void writeNum(CByondValue& obj, u4c var, float v) {
    CByondValue n = num(v);
    Byond_WriteVarByStrId(&obj, var, &n);
}

void unplace(Tile& t) {
    if (!t.placed) return;
    CByondValue none = nullValue();
    Byond_WriteVarByStrId(&t.obj, vars.loc, &none);
    pool.push_back(t.obj);
    t.placed = false, t.shownAlpha = t.shownSize = t.shownColor = -1;
}

}  // namespace

void init(const CByondValue& type) {
    steamType = type;
    procSize = Byond_AddGetStrId("size");
}

void spawn(float x, float y, Rgb color, float strength) {
    int tx = int(x) / (kTilePx * kCell), ty = int(y) / (kTilePx * kCell);
    if (tx < 0 || ty < 0 || tx * kCell >= solidMap.w || ty * kCell >= solidMap.h) return;
    Tile& t = tiles[ty * solidMap.w + tx];
    t.level += strength;
    // The colour drifts toward what is boiling now; the old weight fades with the steam.
    t.r += color.r * strength, t.g += color.g * strength, t.b += color.b * strength, t.weight += strength;
}

void blow(float cx, float cy, float dx, float dy) { blowers.push_back({cx, cy, dx, dy}); }

void step() {
    shown = 0;
    for (auto it = tiles.begin(); it != tiles.end();) {
        int key = it->first;
        Tile& t = it->second;
        float x = (key % solidMap.w + 0.5f) * kTilePx * kCell, y = (key / solidMap.w + 0.5f) * kTilePx * kCell;
        float keep = kKeep;
        for (const Blower& b : blowers) {
            float ex = x - b.x, ey = y - b.y, along = ex * b.dx + ey * b.dy;
            if (along <= 0 || along >= kWindRange) continue;
            float c = along / std::max(1e-3f, std::hypot(ex, ey));
            if (c >= kWindCos) keep *= 1 - (1 - kBlowThin) * (c - kWindCos) / (1 - kWindCos) * (1 - along / kWindRange);
        }
        t.level *= keep;
        t.r *= keep, t.g *= keep, t.b *= keep, t.weight *= keep;
        if (t.level < kShow * 0.5f) {  // gone: its object back to the pool
            unplace(t);
            it = tiles.erase(it);
            continue;
        }
        ++it;
        if (t.level < kShow || !watched(x, y)) {  // too faint, or nobody can see it
            unplace(t);
            continue;
        }
        shown++;
        if (!t.placed) {
            CByondValue turf = turfAt(key % solidMap.w * kCell, key / solidMap.w * kCell);
            if (!pool.empty()) {
                t.obj = pool.back();
                pool.pop_back();
                Byond_WriteVarByStrId(&t.obj, vars.loc, &turf);
            } else {
                CByondValue obj = nullValue();
                if (!Byond_New(&steamType, &turf, 1, &obj)) continue;
                ByondValue_IncRef(&obj);
                t.obj = obj;
            }
            t.placed = true;
            writeNum(t.obj, vars.pixel_x, kTilePx * kCell / 2.f - 24);  // the 48 px column centred on the cell
            writeNum(t.obj, vars.pixel_y, 8);
        }
        float f = std::min(1.f, t.level / kFull);
        int alpha = int(std::lround(std::sqrt(f) * (kAlphas - 1)));
        if (alpha != t.shownAlpha) writeNum(t.obj, vars.alpha, 30 + 170.f * alpha / (kAlphas - 1)), t.shownAlpha = alpha;
        int size = std::min(kSizes - 1, int(f * kSizes));
        if (size != t.shownSize) {
            CByondValue s = num((0.8f + 0.25f * size) * 1.5f), ret;  // scaled to cover a cell
            Byond_CallProcByStrId(&t.obj, procSize, &s, 1, &ret);
            t.shownSize = size;
        }
        // Colour in steps of 16 a channel.
        int r = int(t.r / t.weight) & ~15, g = int(t.g / t.weight) & ~15, b = int(t.b / t.weight) & ~15;
        int c = (r << 16) | (g << 8) | b;
        if (c != t.shownColor) {
            char text[8];
            std::snprintf(text, sizeof text, "#%02x%02x%02x", std::min(255, r + 8), std::min(255, g + 8), std::min(255, b + 8));
            CByondValue v = str(text);
            Byond_WriteVarByStrId(&t.obj, vars.color, &v);
            t.shownColor = c;
        }
    }
    blowers.clear();
}

int count() { return shown; }

}  // namespace sim::vapor
