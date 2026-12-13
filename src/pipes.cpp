// Turf water by the virtual-pipes shallow-water model (O'Brien and Hodgins 1995; Mei, Decaudin and Hu 2007), in the
// staggered form of lisyarus, "Simulating water over terrain" (lisyarus.github.io/blog), with the same steps as
// github.com/skairunner/FluidSim (virtualPipes.cpp):
//
//   flow acceleration:  flowX(x,y) = flowX(x,y) * frictionFactor + (H(x-1,y) - H(x,y)) * g * dt / dx
//                       (H = water + terrain; the floor is flat, so H = water), frictionFactor = pow(1 - friction, dt);
//   boundaries:         a flow through a wall edge is 0, which makes the wall act as one;
//   outflow scaling:    scale = min(1, water * dx * dy / dt / total outflow), applied to the cell's outgoing flows,
//                       so no cell gives away more water than it holds;
//   water update:       water(x,y) += (flowX(x,y) + flowY(x,y) - flowX(x+1,y) - flowY(x,y+1)) * dt / dx / dy.
//
// flowX(x,y) is the flow through the left edge of cell (x,y), positive from x-1 into x; flowY(x,y) the edge below it,
// positive from y-1 into y. Depth is in tiles, flow in tiles^3 per second.
//
// The player is not part of those sources. A body moving at speed v through water of depth d sweeps v * d of volume
// per second (per unit width) across its leading edge, so each tick that is added to the flow out of the player's
// tile in the direction it moves; the outflow scaling above still keeps the tile from going negative.
//
// Water enters only from sources, each holding a fixed volume it lets out at kSourceRate, so the total is conserved:
// floor water + water left in sources never grows. Tiles are tinted lighter where water runs fast (speed = flow /
// depth), which shows the flow; that tint is presentation only.
#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>

#include "liquid.h"

namespace sim::pipes {
namespace {

constexpr float kG = 9.81f;
constexpr float kDt = 1.0f / 60;   // seconds per tick (world.fps = 60)
constexpr float kDx = 1;           // a tile
constexpr float kFriction = 0.6f;  // per second; frictionFactor = pow(1 - friction, dt)
constexpr float kDry = 0.002f;     // below this a tile shows no water
constexpr float kSourceRate = 3;   // tiles^3 a second a source lets out

struct Source {
    int x, y;
    float total, left;
    CByondValue obj;  // persistent reference to the /obj that shows it
    int shownFill;    // the last fill sent to it, in twentieths
};
std::vector<Source> sources;

int w = 0, h = 0;
std::vector<float> water, flowX, flowY;  // w*h, (w+1)*h, w*(h+1)
CByondValue overlayType;
std::vector<CByondValue> overlay;  // per tile; null until the tile first gets wet
std::vector<int> shownAlpha, shownTint;

float& at(std::vector<float>& a, int stride, int x, int y) { return a[size_t(y) * stride + x]; }
float& W(int x, int y) { return at(water, w, x, y); }
float& FX(int x, int y) { return at(flowX, w + 1, x, y); }
float& FY(int x, int y) { return at(flowY, w, x, y); }

// Depth to opacity, in steps of 8 so a still pool writes nothing.
int alphaFor(float d) {
    if (d < kDry) return 0;
    int a = 60 + int(std::min(d, 1.5f) / 1.5f * 180);
    return a / 8 * 8;
}

// Flow speed to a tint: 0 still ... 3 fast, the water's colour lightened toward white. The overlay icon is white, so
// color is the water's colour.
char tints[4][8];
void makeTints(Rgb c) {
    const float toWhite[4] = {0, 0.15f, 0.35f, 0.6f};
    for (int i = 0; i < 4; i++) {
        auto ch = [&](int v) { return int(v + (255 - v) * toWhite[i]); };
        std::snprintf(tints[i], sizeof tints[i], "#%02x%02x%02x", ch(c.r), ch(c.g), ch(c.b));
    }
}
int tintFor(int x, int y) {
    float d = W(x, y);
    if (d < kDry) return 0;
    float u = (FX(x, y) + FX(x + 1, y)) / 2, v = (FY(x, y) + FY(x, y + 1)) / 2;
    float speed = std::sqrt(u * u + v * v) / std::max(d, 0.05f);  // tiles a second
    return speed < 0.4f ? 0 : speed < 1.2f ? 1 : speed < 2.5f ? 2 : 3;
}

void show(int x, int y) {
    size_t i = size_t(y) * w + x;
    int a = alphaFor(water[i]), tint = tintFor(x, y);
    if (a == shownAlpha[i] && (tint == shownTint[i] || !a)) return;
    if (ByondValue_IsNull(&overlay[i])) {
        if (!a) return;
        CByondValue t = turfAt(x, y), obj = nullValue();
        if (!Byond_New(&overlayType, &t, 1, &obj)) return;
        ByondValue_IncRef(&obj);  // one overlay per tile, kept for the life of the world
        overlay[i] = obj;
        shownTint[i] = -1;
    }
    if (a != shownAlpha[i]) {
        CByondValue v = num(float(a));
        Byond_WriteVarByStrId(&overlay[i], vars.alpha, &v);
        shownAlpha[i] = a;
    }
    if (a && tint != shownTint[i]) {
        CByondValue c = str(tints[tint]);
        Byond_WriteVarByStrId(&overlay[i], vars.color, &c);
        shownTint[i] = tint;
    }
}

void callProc(const CByondValue& obj, const char* name, const CByondValue* arg, u4c n) {
    CByondValue result = nullValue();
    Byond_CallProc(&obj, name, arg, n, &result);
}

// Each source lets out kSourceRate * dt onto its tile, tells its /obj how full it is, and dries up when empty.
void runSources() {
    for (Source& s : sources) {
        float out = std::min(s.left, kSourceRate * kDt);
        s.left -= out;
        W(s.x, s.y) += out;
        int fill = int(std::ceil(s.left / s.total * 20));
        if (fill != s.shownFill) {
            CByondValue f = num(fill / 20.0f);
            callProc(s.obj, "set_fill", &f, 1);
            s.shownFill = fill;
        }
    }
    std::erase_if(sources, [](Source& s) {
        if (s.left > 0) return false;
        callProc(s.obj, "dry_up", nullptr, 0);
        ByondValue_DecRef(&s.obj);
        return true;
    });
}

}  // namespace

void init(const CByondValue& type) {
    overlayType = type;
    w = solidMap.w, h = solidMap.h;
    water.assign(size_t(w) * h, 0);
    flowX.assign(size_t(w + 1) * h, 0);
    flowY.assign(size_t(w) * (h + 1), 0);
    overlay.assign(size_t(w) * h, nullValue());
    shownAlpha.assign(size_t(w) * h, 0);
    shownTint.assign(size_t(w) * h, -1);
    makeTints({42, 111, 214});
}

void setColor(Rgb c) {
    makeTints(c);
    std::fill(shownTint.begin(), shownTint.end(), -1);  // every wet tile rewrites its colour next tick
}

void addSource(int x, int y, float volume, const CByondValue& obj) {
    if (solidMap.wall(x, y) || volume <= 0) return;
    CByondValue kept = obj;
    ByondValue_IncRef(&kept);  // released when it dries up
    sources.push_back(Source{x, y, volume, volume, kept, 20});
}

float reserve() {
    float v = 0;
    for (const Source& s : sources) v += s.left;
    return v;
}

int sourceCount() { return int(sources.size()); }

float volume() {
    float v = 0;
    for (float d : water) v += d;
    return v * kDx * kDx;
}

void clear() {
    for (Source& s : sources) {
        callProc(s.obj, "dry_up", nullptr, 0);
        ByondValue_DecRef(&s.obj);
    }
    sources.clear();
    std::fill(water.begin(), water.end(), 0.f);
    std::fill(flowX.begin(), flowX.end(), 0.f);
    std::fill(flowY.begin(), flowY.end(), 0.f);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) show(x, y);
}

void step(const std::vector<Collider>& players) {
    if (!w) return;
    runSources();
    const float friction = std::pow(1 - kFriction, kDt);
    // Flow acceleration; edges on a wall, and the map's outer edges, carry nothing.
    for (int y = 0; y < h; y++)
        for (int x = 0; x <= w; x++) {
            if (solidMap.wall(x - 1, y) || solidMap.wall(x, y)) {
                FX(x, y) = 0;
                continue;
            }
            FX(x, y) = FX(x, y) * friction + (W(x - 1, y) - W(x, y)) * kG * kDt / kDx;
        }
    for (int y = 0; y <= h; y++)
        for (int x = 0; x < w; x++) {
            if (solidMap.wall(x, y - 1) || solidMap.wall(x, y)) {
                FY(x, y) = 0;
                continue;
            }
            FY(x, y) = FY(x, y) * friction + (W(x, y - 1) - W(x, y)) * kG * kDt / kDx;
        }
    // The players' push: v * d across the leading edges of the tile each stands on (tiles per second).
    for (const Collider& c : players) {
        int x = int(std::floor(c.x / kTilePx)), y = int(std::floor(c.y / kTilePx));
        if (solidMap.wall(x, y)) continue;
        float d = W(x, y), vx = c.vx / kTilePx / kDt, vy = c.vy / kTilePx / kDt;
        if (vx > 0 && !solidMap.wall(x + 1, y)) FX(x + 1, y) += vx * d * kDx;
        if (vx < 0 && !solidMap.wall(x - 1, y)) FX(x, y) += vx * d * kDx;
        if (vy > 0 && !solidMap.wall(x, y + 1)) FY(x, y + 1) += vy * d * kDx;
        if (vy < 0 && !solidMap.wall(x, y - 1)) FY(x, y) += vy * d * kDx;
    }
    // Outflow scaling.
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            float out = std::max(0.f, -FX(x, y)) + std::max(0.f, -FY(x, y)) + std::max(0.f, FX(x + 1, y)) +
                        std::max(0.f, FY(x, y + 1));
            if (out <= 0) continue;
            float scale = std::min(1.f, W(x, y) * kDx * kDx / kDt / out);
            if (FX(x, y) < 0) FX(x, y) *= scale;
            if (FY(x, y) < 0) FY(x, y) *= scale;
            if (FX(x + 1, y) > 0) FX(x + 1, y) *= scale;
            if (FY(x, y + 1) > 0) FY(x, y + 1) *= scale;
        }
    // Water columns.
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            W(x, y) = std::max(0.f, W(x, y) + (FX(x, y) + FY(x, y) - FX(x + 1, y) - FY(x, y + 1)) * kDt / kDx / kDx);
            show(x, y);
        }
}

}  // namespace sim::pipes
