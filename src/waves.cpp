// The wave pool's ripples. The look is BYOND's ripple filter (DM reference, "Ripple filter"): a ring of distortion
// size * sin(2 pi r') / (2.5 * falloff * r'^2 + 1), r' = (radius - distance) / repeat, animated from radius 0 outward
// with size falling to 0, as the reference recommends. This side decides each ripple from the players' motion:
//
//   - Moving through the pool, a player starts a ripple every kSpacing pixels travelled, just ahead of them (the bow),
//     its size growing with their speed. The rings left along the path overlap into a V-shaped wake behind a player
//     who moves faster than the waves spread.
//   - Standing in the pool, a player starts a small ripple every kIdleTicks, as a body at rest still stirs the water.
//   - Every ring spreads at the phase speed of a water wave of its wavelength, from the linear (Airy) dispersion
//     relation for capillary-gravity waves in deep water: c = sqrt(g * lambda / (2 pi) + 2 pi * sigma / (rho * lambda)),
//     with 1 tile = 1 m, so a ring's lifetime is its final radius over c.
//
// The reference stacks at most 10 ripples in one filter pass when they share repeat, falloff and flags, so every ripple
// here uses the same repeat, and at most kMaxActive (two passes) are alive at once.
#include <algorithm>
#include <cmath>
#include <unordered_map>

#include "liquid.h"

namespace sim::waves {
namespace {

constexpr float kTicksPerSecond = 60;
constexpr float kPxPerMetre = kTilePx;  // 1 tile = 1 m
constexpr float kG = 9.81f;             // m/s^2
constexpr float kSigma = 0.072f;        // surface tension of water, N/m
constexpr float kRho = 1000;            // density of water, kg/m^3
constexpr float kRepeat = 8;            // ripple wavelength, px (the filter's repeat)
constexpr float kSpacing = 28;          // px a player moves between ripples
constexpr int kIdleTicks = 70;          // ticks between ripples from a player standing still
constexpr float kMovingRadius = 48;     // px a ripple from motion spreads to (2.4 s at this wavelength)
constexpr float kIdleRadius = 30;       // px an idle ripple spreads to
constexpr int kMaxActive = 20;          // two filter passes of 10

bool ready = false;
CByondValue controller;
float left, bottom, right, top, cx, cy;  // the pool, world px

struct PlayerState {
    float travelled = 0;
    int idle = 0;
    bool seen = false;
};
std::unordered_map<u4c, PlayerState> state;
int slotEnds[kMaxActive] = {};  // the tick each ripple filter slot comes free
int tick = 0;

// Phase speed of a capillary-gravity wave in deep water, px per second.
float waveSpeedPx(float wavelengthPx) {
    const float lambda = wavelengthPx / kPxPerMetre, twoPi = 6.2831853f;
    return std::sqrt(kG * lambda / twoPi + twoPi * kSigma / (kRho * lambda)) * kPxPerMetre;
}

// The pool keeps kMaxActive ripple filters for good and reuses them, so no filter is ever added or removed while the
// idle waves animate; this picks a free one, or skips the ripple if all are busy.
void ripple(float x, float y, float size, float radius) {
    int slot = -1;
    for (int i = 0; i < kMaxActive && slot < 0; i++)
        if (slotEnds[i] <= tick) slot = i;
    if (slot < 0) return;
    const float seconds = radius / waveSpeedPx(kRepeat);
    slotEnds[slot] = tick + int(seconds * kTicksPerSecond) + 1;
    CByondValue args[6] = {num(float(slot + 1)), num(x - cx), num(y - cy), num(size), num(radius), num(seconds * 10)};
    CByondValue result = nullValue();
    Byond_CallProc(&controller, "ripple", args, 6, &result);
}

}  // namespace

void init(const CByondValue& ctl, int x1, int y1, int x2, int y2) {
    controller = ctl;
    ByondValue_IncRef(&controller);  // kept for the life of the world
    left = float(x1 * kTilePx), bottom = float(y1 * kTilePx);
    right = float((x2 + 1) * kTilePx), top = float((y2 + 1) * kTilePx);
    cx = (left + right) / 2, cy = (bottom + top) / 2;
    ready = true;
}

void step(const std::vector<Collider>& players) {
    if (!ready) return;
    tick++;
    for (auto& [id, s] : state) s.seen = false;
    for (const Collider& c : players) {
        if (c.x < left || c.x >= right || c.y < bottom || c.y >= top) continue;
        PlayerState& s = state[c.id];
        s.seen = true;
        const float speed = std::sqrt(c.vx * c.vx + c.vy * c.vy);  // px per tick
        if (speed > 0.3f) {
            s.idle = 0;
            s.travelled += speed;
            if (s.travelled >= kSpacing) {
                s.travelled = 0;
                // Just ahead of the player: the water piles up at the front of a moving body.
                float ahead = kPlayerRadiusPx * 0.6f / speed;
                float size = std::min(3.5f, 0.8f + speed * 0.45f);
                ripple(c.x + c.vx * ahead, c.y + c.vy * ahead, size, kMovingRadius);
            }
        } else if (++s.idle >= kIdleTicks) {
            s.idle = 0;
            ripple(c.x, c.y, 0.7f, kIdleRadius);
        }
    }
    std::erase_if(state, [](const auto& kv) { return !kv.second.seen; });
}

}  // namespace sim::waves
