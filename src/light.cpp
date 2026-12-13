// Lighting: lamps that cast smooth light and are blocked by walls, plus moving lights (fire, the player) that are not.
//
// The light map is drawn on one plane that its master multiplies onto everything under it (BLEND_MULTIPLY): white
// leaves the scene as it is, black blacks it out. The plane holds:
//   - a backdrop the size of the screen in the ambient colour (DM: /obj/lighting_backdrop), so darkness costs one
//     sprite and no tile with only ambient light needs anything;
//   - one /obj per lit tile, its 32x32 icon a gradient whose red, green and blue hold the bilinear weights of the
//     tile's south-west, south-east and north-west corners (icons.cpp: lighting.png). A colour matrix turns those
//     weights into the corners' light colours, so the tile shows its four corner colours smoothly blended, and a
//     row of tiles reads as one continuous gradient. This is the corner technique SS13's lighting uses
//     (tgstation's lighting objects); the fourth corner here is 1 - r - g - b through the matrix's constant row, so
//     the icon is opaque and no weight rides on alpha:
//         out = r * (SW - NE) + g * (SE - NE) + b * (NW - NE) + NE
//   - additive glows (BLEND_ADD) for moving lights: fire (fire.cpp) and each player's own faint light (DM). They
//     cost the server nothing while they move, since the client moves them.
//
// A corner's light is the ambient light plus, for each lamp that can see it, colour * intensity * falloff, with the
// windowed falloff (1 - (d / R)^2)^2: smooth, and exactly 0 at the radius R. Seeing is a march along the line from
// the lamp to the corner through the 8 px wall blocks, so the drill's holes let light through; the last 3 px are not
// checked, so a wall's own corners facing the lamp are lit and the wall's face shows the light.
//
// Cost. Each lamp caches what it adds to every corner in its square; the light map is the sum of those caches. A
// lamp is recomputed only when it is added or the drill breaks a block within its radius (mapChanged). After a
// change, each tile's four corners are compared with what it shows (quantised to 1/255, which is all a colour channel
// holds), and only tiles that differ are written, with one var write each (color). With nothing changed, step()
// returns at its first line: no byondapi call at all. LightStats() reports the times and write counts.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>

#include "liquid.h"

namespace sim::light {
namespace {

struct Lamp {
    float x, y, radius;  // world px
    Rgb color;
    float intensity;
    bool dirty = true;
    int x0 = 0, y0 = 0, x1 = -1, y1 = -1;  // its corner square, inclusive
    std::vector<float> add;                // r, g, b per corner of its square
};

struct Tile {
    CByondValue obj{};
    bool made = false;
    uint8_t shown[12] = {};  // the four corners' r, g, b last written: SW, SE, NW, NE
};

CByondValue tileType;
std::vector<Lamp> lamps;
std::vector<Tile> tiles;
std::vector<float> corners;  // (w + 1) * (h + 1) * 3
float ambient[3] = {0.18f, 0.18f, 0.24f};
bool anyDirty = false;
int cw = 0, ch = 0;  // corner grid size

// Stats.
double lastRebuildUs = 0, lastRaysUs = 0;
long totalWrites = 0, lastWrites = 0, rebuilds = 0, raysCast = 0;

bool clearLine(float x0, float y0, float x1, float y1) {
    float dx = x1 - x0, dy = y1 - y0, len = std::sqrt(dx * dx + dy * dy);
    if (len <= 3) return true;
    int steps = int((len - 3) / 3);  // 3 px steps: under half a block, so a block is never stepped over
    float sx = dx / len * 3, sy = dy / len * 3, x = x0, y = y0;
    for (int i = 0; i < steps; i++) {
        x += sx, y += sy;
        if (solidMap.cell(int(std::floor(x / kCellPx)), int(std::floor(y / kCellPx)))) return false;
    }
    return true;
}

void computeLamp(Lamp& l) {
    l.x0 = std::max(0, int(std::floor((l.x - l.radius) / kTilePx)));
    l.y0 = std::max(0, int(std::floor((l.y - l.radius) / kTilePx)));
    l.x1 = std::min(cw - 1, int(std::ceil((l.x + l.radius) / kTilePx)));
    l.y1 = std::min(ch - 1, int(std::ceil((l.y + l.radius) / kTilePx)));
    int w = l.x1 - l.x0 + 1, h = l.y1 - l.y0 + 1;
    l.add.assign(size_t(w) * h * 3, 0.f);
    for (int cy = l.y0; cy <= l.y1; cy++)
        for (int cx = l.x0; cx <= l.x1; cx++) {
            float px = float(cx * kTilePx), py = float(cy * kTilePx), ex = px - l.x, ey = py - l.y;
            float d2 = (ex * ex + ey * ey) / (l.radius * l.radius);
            if (d2 >= 1) continue;
            raysCast++;
            if (!clearLine(l.x, l.y, px, py)) continue;
            float f = (1 - d2) * (1 - d2) * l.intensity;
            float* a = &l.add[(size_t(cy - l.y0) * w + (cx - l.x0)) * 3];
            a[0] = f * l.color.r / 255.f, a[1] = f * l.color.g / 255.f, a[2] = f * l.color.b / 255.f;
        }
    l.dirty = false;
}

uint8_t quantise(float v) { return uint8_t(std::lround(std::clamp(v, 0.f, 1.f) * 255)); }

void writeTile(int tx, int ty, const uint8_t q[12]) {
    Tile& t = tiles[size_t(ty) * solidMap.w + tx];
    if (!t.made) {
        CByondValue turf = turfAt(tx, ty), obj = nullValue();
        if (!Byond_New(&tileType, &turf, 1, &obj)) return;
        ByondValue_IncRef(&obj);
        t.obj = obj, t.made = true;
    }
    float c[12];
    for (int i = 0; i < 12; i++) c[i] = q[i] / 255.f;
    const float* sw = c;
    const float* se = c + 3;
    const float* nw = c + 6;
    const float* ne = c + 9;
    // Rows: what the icon's red, green, blue and alpha give to red, green, blue and alpha out; then a constant.
    CByondValue m[20] = {
        num(sw[0] - ne[0]), num(sw[1] - ne[1]), num(sw[2] - ne[2]), num(0),
        num(se[0] - ne[0]), num(se[1] - ne[1]), num(se[2] - ne[2]), num(0),
        num(nw[0] - ne[0]), num(nw[1] - ne[1]), num(nw[2] - ne[2]), num(0),
        num(0), num(0), num(0), num(1),
        num(ne[0]), num(ne[1]), num(ne[2]), num(0),
    };
    CByondValue list = nullValue();
    if (!Byond_CreateList(&list) || !Byond_WriteList(&list, m, 20)) return;
    Byond_WriteVarByStrId(&t.obj, vars.color, &list);
    std::copy(q, q + 12, t.shown);
    lastWrites++;
}

void rebuild() {
    using clock = std::chrono::steady_clock;
    auto t0 = clock::now();
    for (Lamp& l : lamps)
        if (l.dirty) computeLamp(l);
    auto t1 = clock::now();
    for (size_t i = 0; i < corners.size(); i += 3) corners[i] = ambient[0], corners[i + 1] = ambient[1], corners[i + 2] = ambient[2];
    for (const Lamp& l : lamps) {
        int w = l.x1 - l.x0 + 1;
        for (int cy = l.y0; cy <= l.y1; cy++)
            for (int cx = l.x0; cx <= l.x1; cx++) {
                const float* a = &l.add[(size_t(cy - l.y0) * w + (cx - l.x0)) * 3];
                float* c = &corners[(size_t(cy) * cw + cx) * 3];
                c[0] += a[0], c[1] += a[1], c[2] += a[2];
            }
    }
    lastWrites = 0;
    const uint8_t amb[3] = {quantise(ambient[0]), quantise(ambient[1]), quantise(ambient[2])};
    for (int ty = 0; ty < solidMap.h; ty++)
        for (int tx = 0; tx < solidMap.w; tx++) {
            uint8_t q[12];
            const int at[4][2] = {{tx, ty}, {tx + 1, ty}, {tx, ty + 1}, {tx + 1, ty + 1}};  // SW, SE, NW, NE
            bool onlyAmbient = true;
            for (int k = 0; k < 4; k++)
                for (int ch3 = 0; ch3 < 3; ch3++) {
                    q[k * 3 + ch3] = quantise(corners[(size_t(at[k][1]) * cw + at[k][0]) * 3 + ch3]);
                    onlyAmbient &= q[k * 3 + ch3] == amb[ch3];
                }
            Tile& t = tiles[size_t(ty) * solidMap.w + tx];
            if (!t.made && onlyAmbient) continue;  // the backdrop already shows it
            if (t.made && std::equal(q, q + 12, t.shown)) continue;
            writeTile(tx, ty, q);
        }
    totalWrites += lastWrites;
    rebuilds++;
    auto t2 = clock::now();
    lastRaysUs = std::chrono::duration<double, std::micro>(t1 - t0).count();
    lastRebuildUs = std::chrono::duration<double, std::micro>(t2 - t0).count();
    anyDirty = false;
}

}  // namespace

void init(const CByondValue& type, Rgb amb) {
    tileType = type;
    ambient[0] = amb.r / 255.f, ambient[1] = amb.g / 255.f, ambient[2] = amb.b / 255.f;
    cw = solidMap.w + 1, ch = solidMap.h + 1;
    corners.assign(size_t(cw) * ch * 3, 0.f);
    tiles.assign(size_t(solidMap.w) * solidMap.h, Tile{});
}

void addLamp(float x, float y, float radius, Rgb color, float intensity) {
    lamps.push_back({x, y, radius, color, intensity});
    anyDirty = true;
}

void mapChanged(float x, float y) {
    for (Lamp& l : lamps) {
        float ex = x - l.x, ey = y - l.y, reach = l.radius + kTilePx;
        if (ex * ex + ey * ey < reach * reach) l.dirty = anyDirty = true;
    }
}

void step() {
    if (!anyDirty) return;
    rebuild();
}

std::string stats() {
    int made = 0;
    for (const Tile& t : tiles) made += t.made;
    char buf[256];
    std::snprintf(buf, sizeof buf,
                  "%d lamps, %d lit tiles of %d; last change: %.0f us (%.0f us of it line of sight), %ld tiles written; "
                  "%ld changes, %ld writes, %ld rays in all",
                  int(lamps.size()), made, int(tiles.size()), lastRebuildUs, lastRaysUs, lastWrites, rebuilds, totalWrites,
                  raysCast);
    return buf;
}

}  // namespace sim::light
