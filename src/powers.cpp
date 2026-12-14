// The Limitless powers. Each is an orb: charged at the caster's hand or thrown, and made of the other systems rather than
// sprites of its own. It drives force fields (forces.cpp) that everything obeys, its body is energy fluid
// (particles.cpp: red, blue, purple droplets that swirl round it, glow and bloom), it throws sparks, sets fire
// (fire.cpp), breaks walls (dig.cpp), erases bodies (blood.cpp), and carries a coloured light of its own. DM is told who
// is hit (blast_hit, pulled, erased) and handles health, knockback and which limbs come off.
//
//   Red              charges 0.5 s at the hand (energy spirals in), then flies; bursts on a wall, a body or where it
//                    was thrown: a repel blast, an energy shower, a ring of fire, a hole in the walls, heavy hits.
//   Blue             thrown to where it was aimed, then holds for 3 s: a vortex that pulls in liquids, fire, debris
//                    and bodies and eats the walls it sits by; implodes at the end.
//   Hollow Purple    a red and a blue orb converge at the hand into a purple sphere that flies straight through
//                    everything, erasing walls, liquids, fire and whatever part of a body it passes through.
//   Purple Explosion thrown, charges 2 s as a growing purple vortex, then a blast that craters the map.
//   Infinity         a stasis field round the caster (DM keeps its meter).
#include <algorithm>
#include <climits>
#include <cmath>
#include <random>

#include "liquid.h"
#include <chrono>
#include <string>

namespace sim::powers {
namespace {

enum Kind { Red = 1, Blue = 2, Purple = 3, Nuke = 5,
            // Sukuna's (Shrine): the slashes and the fire arrow
            Dismantle = 11, DismantleRush = 12, Cleave = 13, CleaveRush = 14, Open = 15, Arrow = 16 };

struct Orb {
    Kind kind;
    CByondValue caster;
    u4c casterId;
    float x, y, dx, dy;  // position, aim (unit)
    float tx, ty;        // where it was thrown to
    int age = 0;
    bool flying = false, holding = false, done = false;
    int field = 0, field2 = 0;
    int ball = 0;  // its Core field: keeps its energy a round ball
    // Sukuna's moves
    float len = 0, power = 1;   // a slash's length; how hard it hits
    int delay = 0, shots = 0;   // ticks of warning before it lands; a rush's slashes left
    bool released = false;      // Divine Flame: the key is let go (it looses once drawn)
    CByondValue target{};       // Cleave's mark
    u4c targetId = 0;
    CByondValue light{}, core{};
    int ltx = INT_MIN, lty = INT_MIN, lsx = INT_MIN, lsy = INT_MIN;
    float coreScale = -1;
};

std::vector<Orb> orbs;
std::vector<std::pair<u4c, int>> infinity;  // caster -> stasis field
CByondValue lightType, coreType;
u4c procBlast = 0, procPulled = 0, procShake = 0, procSize = 0, procSetup = 0;
u4c varClient = 0, varAimX = 0, varAimY = 0;
u4c procFx = 0, procSlashHit = 0;
std::vector<Orb> spawned;  // moves started by other moves this tick (a rush's slashes): added after the step
std::mt19937 rng(31337);
std::uniform_real_distribution<float> unit(0, 1);

using particles::EnergyBlue;
using particles::EnergyPurple;
using particles::EnergyRed;

bool centre(const CByondValue& mob, float& x, float& y) {
    CByondPixLoc pl;
    if (!Byond_BoundPixLoc(&mob, 0, &pl) || pl.z == 0) return false;
    x = pl.x - 1, y = pl.y - 1;
    return true;
}
bool solid(float x, float y) { return solidMap.cell(int(std::floor(x / kCellPx)), int(std::floor(y / kCellPx))); }

// The caster's mouse, in world pixels (from client.aim_x/aim_y), if they have a client and it has aimed.
bool mouseOf(const CByondValue& mob, float& x, float& y) {
    CByondValue c, ax, ay;
    if (!Byond_ReadVarByStrId(&mob, varClient, &c) || ByondValue_IsNull(&c)) return false;
    if (!Byond_ReadVarByStrId(&c, varAimX, &ax) || !Byond_ReadVarByStrId(&c, varAimY, &ay)) return false;
    if (!ByondValue_IsNum(&ax) || !ByondValue_IsNum(&ay)) return false;
    x = ByondValue_GetNum(&ax) - 1, y = ByondValue_GetNum(&ay) - 1;
    return x != -1 || y != -1;
}

// Follows the mouse: the target becomes where it is now, and the heading turns toward it, at most `turn` radians a
// tick (a charging orb, at the hand, turns at once: pass a big turn).
void follow(Orb& o, float turn) {
    float mx, my;
    if (!mouseOf(o.caster, mx, my)) return;
    o.tx = mx, o.ty = my;
    float wx = mx - o.x, wy = my - o.y, len = std::hypot(wx, wy);
    if (len < 12) return;  // on it: keep going straight rather than spin round it
    float want = std::atan2(wy, wx), have = std::atan2(o.dy, o.dx), d = want - have;
    while (d > 3.14159f) d -= 6.28318f;
    while (d < -3.14159f) d += 6.28318f;
    float a = have + std::clamp(d, -turn, turn);
    o.dx = std::cos(a), o.dy = std::sin(a);
}
// At the hand, the aim is from the caster, not from the orb.
void followFrom(Orb& o, float cx, float cy) {
    float mx, my;
    if (!mouseOf(o.caster, mx, my)) return;
    float wx = mx - cx, wy = my - cy, len = std::hypot(wx, wy);
    if (len < 4) return;
    o.dx = wx / len, o.dy = wy / len, o.tx = mx, o.ty = my;
}

// The orb's light (in the light map) and its hot core (on the fire plane), moved with it, only where someone can see.
void showOrb(Orb& o, float scale) {
    if (!watched(o.x, o.y)) return;
    int tx = int(std::floor(o.x / kTilePx)), ty = int(std::floor(o.y / kTilePx));
    CByondValue t = turfAt(tx, ty);
    int sx = int(std::lround(o.x - tx * kTilePx)), sy = int(std::lround(o.y - ty * kTilePx));
    for (CByondValue* obj : {&o.light, &o.core}) {
        if (ByondValue_IsNull(obj)) continue;
        if (tx != o.ltx || ty != o.lty) Byond_WriteVarByStrId(obj, vars.loc, &t);
        CByondValue px = num(float(sx)), py = num(float(sy));
        Byond_WriteVarByStrId(obj, vars.pixel_x, &px);
        Byond_WriteVarByStrId(obj, vars.pixel_y, &py);
    }
    o.ltx = tx, o.lty = ty;
    if (std::abs(scale - o.coreScale) > 0.05f && !ByondValue_IsNull(&o.core)) {
        CByondValue s = num(scale), ret;
        Byond_CallProcByStrId(&o.core, procSize, &s, 1, &ret);
        Byond_CallProcByStrId(&o.light, procSize, &s, 1, &ret);
        o.coreScale = scale;
    }
}

void makeVisuals(Orb& o) {
    CByondValue t = turfAt(int(o.x) / kTilePx, int(o.y) / kTilePx);
    for (auto [type, obj] : {std::pair{&lightType, &o.light}, {&coreType, &o.core}}) {
        if (!Byond_New(type, &t, 1, obj)) continue;
        ByondValue_IncRef(obj);
        CByondValue k = num(float(o.kind)), ret;
        Byond_CallProcByStrId(obj, procSetup, &k, 1, &ret);
    }
}

void dropVisuals(Orb& o) {
    CByondValue none = nullValue();
    for (CByondValue* obj : {&o.light, &o.core})
        if (!ByondValue_IsNull(obj)) {
            Byond_WriteVarByStrId(obj, vars.loc, &none);
            ByondValue_DecRef(obj);
            *obj = CByondValue{};
        }
}

// Energy spiralling in to (x, y) from a ring of radius r: what feeds an orb.
void feed(particles::Kind k, float x, float y, float r, int n, float swirl) {
    for (int i = 0; i < n; i++) {
        float a = unit(rng) * 6.2832f, rr = r * (0.7f + 0.3f * unit(rng));
        float px = x + std::cos(a) * rr, py = y + std::sin(a) * rr;
        float in = 1.2f + unit(rng), round = swirl * (0.8f + 0.4f * unit(rng));
        particles::spawnEnergy(k, px, py, -std::cos(a) * in - std::sin(a) * round, -std::sin(a) * in + std::cos(a) * round,
                               30 + int(unit(rng) * 30));
    }
}

// Sparks: small fast energy flung off (x, y), short-lived.
void sparks(particles::Kind k, float x, float y, int n, float speed) {
    for (int i = 0; i < n; i++) {
        float a = unit(rng) * 6.2832f, s = speed * (0.5f + unit(rng));
        particles::spawnEnergy(k, x, y, std::cos(a) * s, std::sin(a) * s, 10 + int(unit(rng) * 18));
    }
}

// Everyone near the blast is told (DM: blast_hit decides damage, knockback and lost limbs); the caster is spared.
void hitBodies(const Orb& o, float x, float y, float radius, float power) {
    for (const blood::Near& n : blood::bodiesNear(x, y, radius)) {
        if (n.id == o.casterId || n.piece) continue;
        CByondValue args[5] = {num(x + 1), num(y + 1), num(radius), num(power), o.caster}, ret;
        Byond_CallProcByStrId(&n.mob, procBlast, args, 5, &ret);
    }
}

// A burst: a repel field, an energy shower, fire, a hole in the walls, and the hits. scale 1 is Red's.
void explode(Orb& o, float x, float y, float scale, particles::Kind k) {
    if (o.field) forces::remove(o.field), o.field = 0;
    forces::add(forces::Repel, x, y, 200 * scale, 7 * scale, 10, o.casterId);
    for (int i = 0; i < int(150 * scale); i++) {
        float a = unit(rng) * 6.2832f, s = (4 + unit(rng) * 10) * std::sqrt(scale);
        particles::spawnEnergy(k, x, y, std::cos(a) * s, std::sin(a) * s, 35 + int(unit(rng) * 45));
    }
    sparks(k, x, y, int(60 * scale), 14);
    fire::burst(x, y, int(34 * scale), 2.6f * std::sqrt(scale), o.casterId);
    dig::drill(x, y, 42 * scale);
    hitBodies(o, x, y, 200 * scale, scale);
    // The caster feels it too (a shake), as do players near: DM shakes their screens.
    CByondValue args[3] = {num(x + 1), num(y + 1), num(scale)}, ret;
    Byond_CallProcByStrId(&o.caster, procShake, args, 3, &ret);
}

void stepRed(Orb& o) {
    float cx, cy;
    if (!o.flying) {
        if (!centre(o.caster, cx, cy)) return void(o.done = true);
        followFrom(o, cx, cy);
        o.x = cx + o.dx * 30, o.y = cy + o.dy * 30;
        if (!o.field) o.field = forces::add(forces::Attract, o.x, o.y, 44, 0.8f, -1, o.casterId);
        forces::move(o.field, o.x, o.y);
        feed(EnergyRed, o.x, o.y, 40, 4, 2.4f);
        if (o.age % 4 == 0) sparks(EnergyRed, o.x, o.y, 2, 4);
        showOrb(o, 0.3f + o.age / 30.f * 0.5f);
        if (o.age >= 30) o.flying = true;
        return;
    }
    // Thrown: flies 9 px a tick, steering after the mouse, trailing sparks; bursts on a wall, a body, or when it
    // runs out (it doesn't stop at the mouse: it is steered, not aimed).
    follow(o, 0.09f);
    float nx = o.x + o.dx * 9, ny = o.y + o.dy * 9;
    bool hit = solid(nx, ny) || o.age > 130;
    for (const blood::Near& n : blood::bodiesNear(nx, ny, 16))
        if (n.id != o.casterId && !n.piece) hit = true;
    o.x = nx, o.y = ny;
    forces::move(o.field, o.x, o.y);
    feed(EnergyRed, o.x, o.y, 22, 2, 2);
    sparks(EnergyRed, o.x, o.y, 2, 2);
    showOrb(o, 0.8f);
    if (hit) explode(o, o.x, o.y, 1, EnergyRed), o.done = true;
}

void stepBlue(Orb& o) {
    if (!o.holding) {  // flies to the mouse (stopping at a wall)
        follow(o, 0.25f);
        float nx = o.x + o.dx * 7, ny = o.y + o.dy * 7;
        if (solid(nx, ny) || std::hypot(o.tx - o.x, o.ty - o.y) < 8 || o.age > 90) {
            o.holding = true, o.age = 0;
        } else {
            o.x = nx, o.y = ny;
        }
        if (!o.field) o.field = forces::add(forces::Attract, o.x, o.y, 60, 1, -1, o.casterId);
        forces::move(o.field, o.x, o.y);
        feed(EnergyBlue, o.x, o.y, 30, 3, 2.5f);
        showOrb(o, 0.6f);
        return;
    }
    // Holding: the vortex. It grows over a second, pulls everything within 180 px, eats walls, then implodes at 3 s.
    float grow = std::min(1.f, o.age / 60.f);
    {  // the vortex drifts after the mouse, 2 px a tick (not through walls)
        float mx, my;
        if (mouseOf(o.caster, mx, my)) {
            float wx = mx - o.x, wy = my - o.y, len = std::hypot(wx, wy);
            if (len > 3) {
                float nx = o.x + wx / len * std::min(2.f, len), ny = o.y + wy / len * std::min(2.f, len);
                if (!solid(nx, ny)) o.x = nx, o.y = ny;
            }
        }
    }
    forces::move(o.field, o.x, o.y);
    forces::set(o.field, 60 + 120 * grow, 0.6f + 0.7f * grow);
    feed(EnergyBlue, o.x, o.y, 80 + 60 * grow, 6, 3.2f);
    if (o.age % 3 == 0) sparks(EnergyBlue, o.x, o.y, 3, 5);
    if (o.age % 8 == 0) dig::drill(o.x, o.y, 22 + 14 * grow);
    if (o.age % 2 == 0)
        for (const blood::Near& n : blood::bodiesNear(o.x, o.y, 60 + 120 * grow)) {
            if (n.id == o.casterId || n.piece) continue;
            CByondValue args[3] = {num(o.x + 1), num(o.y + 1), num(0.6f + 0.6f * grow)}, ret;
            Byond_CallProcByStrId(&n.mob, procPulled, args, 3, &ret);
        }
    showOrb(o, 0.8f + 0.6f * grow);
    if (o.age >= 180) {  // implodes: a short sharp push, a burst of blue, hits
        forces::remove(o.field), o.field = 0;
        forces::add(forces::Repel, o.x, o.y, 110, 4, 6, o.casterId);
        for (int i = 0; i < 90; i++) {
            float a = unit(rng) * 6.2832f, s = 3 + unit(rng) * 8;
            particles::spawnEnergy(EnergyBlue, o.x, o.y, std::cos(a) * s, std::sin(a) * s, 30 + int(unit(rng) * 30));
        }
        dig::drill(o.x, o.y, 40);
        hitBodies(o, o.x, o.y, 110, 0.6f);
        o.done = true;
    }
}

void stepPurple(Orb& o) {
    float cx, cy;
    if (!o.flying) {
        // Red and blue converge at the hand: on either side of the aim, closing in over a second.
        if (!centre(o.caster, cx, cy)) return void(o.done = true);
        followFrom(o, cx, cy);
        float px = -o.dy, py = o.dx, gap = 40 * (1 - std::min(1.f, o.age / 60.f));
        float hx = cx + o.dx * 30, hy = cy + o.dy * 30;
        feed(EnergyBlue, hx - px * gap, hy - py * gap, 18, 3, 2.5f);
        feed(EnergyRed, hx + px * gap, hy + py * gap, 18, 3, 2.5f);
        o.x = hx, o.y = hy;
        if (o.age >= 60) {
            feed(EnergyPurple, hx, hy, 30, 10, 3);
            sparks(EnergyPurple, hx, hy, 20, 8);
        }
        showOrb(o, 0.3f + 0.7f * std::min(1.f, o.age / 60.f));
        if (o.age >= 75) {
            o.flying = true, o.age = 0;
            o.field = forces::add(forces::Attract, o.x, o.y, 54, 1.2f, -1, o.casterId);
        }
        return;
    }
    // The sphere: flies 7 px a tick through everything for 3 s, erasing what it passes through.
    constexpr float kR = 26;
    follow(o, 0.05f);  // heavy: it turns slowly
    o.x += o.dx * 7, o.y += o.dy * 7;
    forces::move(o.field, o.x, o.y);
    feed(EnergyPurple, o.x, o.y, 40, 6, 3.4f);
    sparks(EnergyPurple, o.x - o.dx * 20, o.y - o.dy * 20, 3, 3);
    if (o.age % 3 == 0) {
        dig::drill(o.x, o.y, kR);
        particles::erase(o.x, o.y, kR * 0.8f);  // (not its own swirl at the rim)
        fire::eraseAt(o.x, o.y, kR);
        blood::eraseDisc(o.x, o.y, kR, o.casterId);
    }
    showOrb(o, 1.4f);
    bool gone = o.x < 0 || o.y < 0 || o.x > solidMap.w * kTilePx || o.y > solidMap.h * kTilePx;
    if (o.age >= 180 || gone) o.done = true;
}

void stepNuke(Orb& o) {
    if (!o.holding) {  // thrown like Blue, to the mouse
        follow(o, 0.25f);
        float nx = o.x + o.dx * 6, ny = o.y + o.dy * 6;
        if (solid(nx, ny) || std::hypot(o.tx - o.x, o.ty - o.y) < 8 || o.age > 100) o.holding = true, o.age = 0;
        else o.x = nx, o.y = ny;
        if (!o.field) o.field = forces::add(forces::Attract, o.x, o.y, 60, 1, -1, o.casterId);
        forces::move(o.field, o.x, o.y);
        feed(EnergyPurple, o.x, o.y, 30, 4, 3);
        showOrb(o, 0.7f);
        return;
    }
    // Charging: a growing purple vortex pulling everything in, red and blue feeding it; at 2 s, the blast.
    float grow = std::min(1.f, o.age / 120.f);
    forces::set(o.field, 80 + 200 * grow, 0.8f + 1.2f * grow);
    feed(EnergyPurple, o.x, o.y, 90 + 120 * grow, 8, 3.6f);
    feed(o.age % 2 ? EnergyRed : EnergyBlue, o.x, o.y, 140 + 80 * grow, 3, 4);
    if (o.age % 2 == 0) sparks(EnergyPurple, o.x, o.y, 5, 6 + 6 * grow);
    if (o.age % 6 == 0)
        for (const blood::Near& n : blood::bodiesNear(o.x, o.y, 80 + 200 * grow)) {
            if (n.id == o.casterId || n.piece) continue;
            CByondValue args[3] = {num(o.x + 1), num(o.y + 1), num(0.8f * grow)}, ret;
            Byond_CallProcByStrId(&n.mob, procPulled, args, 3, &ret);
        }
    showOrb(o, 1 + 2 * grow);
    if (o.age >= 120) {
        explode(o, o.x, o.y, 2.4f, EnergyPurple);
        for (int ring = 0; ring < 3; ring++) {  // the crater: rings of broken walls out to 5 tiles
            float r = 60.f + ring * 50;
            for (int k = 0; k < 24; k++) {
                float a = k * 6.2832f / 24 + ring * 0.13f;
                dig::drill(o.x + std::cos(a) * r, o.y + std::sin(a) * r, 40);
            }
        }
        o.done = true;
    }
}


// ---- Sukuna (Shrine): Dismantle, Cleave, Divine Flame ----
// What the players see is DM's: the caster is asked for sukuna_fx(style, x0, y0, x1, y1, size), drawn there and
// animated by the clients. Here: what the moves do to the map, the liquids, the fire and the bodies.
enum Fx { FxWarn = 1, FxSlash = 2, FxMark = 3, FxCleave = 4, FxBow = 5, FxBoom = 6, FxName = 7 };

void fx(const Orb& o, int style, float x0, float y0, float x1, float y1, float size) {
    CByondValue args[6] = {num(float(style)), num(x0 + 1), num(y0 + 1), num(x1 + 1), num(y1 + 1), num(size)}, ret;
    Byond_CallProcByStrId(&o.caster, procFx, args, 6, &ret);
}

// A slash along (x0, y0)-(x1, y1): a slit through the walls, liquids and flames flung off both sides, red sparks
// sprayed along it, and everything it crosses (bodies and pieces, the caster's own aside) sliced by DM.
void slashLine(const Orb& o, float x0, float y0, float x1, float y1, float power, float width) {
    float len = std::hypot(x1 - x0, y1 - y0);
    if (len < 1) return;
    float dx = (x1 - x0) / len, dy = (y1 - y0) / len, nx = -dy, ny = dx;
    fx(o, FxSlash, x0, y0, x1, y1, width);
    for (float t = 0; t <= len; t += 5) {  // a slit through the walls, chips flying where it cuts stone
        float x = x0 + dx * t, y = y0 + dy * t;
        if (solid(x, y) && dig::drill(x, y, 3 + width * 2) > 0 && unit(rng) < 0.5f) {
            float side = unit(rng) < 0.5f ? -1.f : 1.f, s = 2 + unit(rng) * 3;
            particles::spawnEnergy(EnergyRed, x, y, nx * s * side, ny * s * side, 6 + int(unit(rng) * 6));
        }
    }
    for (float t = 0; t <= len; t += 30) {
        float x = x0 + dx * t, y = y0 + dy * t;
        forces::add(forces::Repel, x, y, 20 + 6 * width, 5 * width, 3, o.casterId);
    }
    std::vector<u4c> seen;
    for (float t = 0; t <= len + 12; t += 16) {
        float x = x0 + dx * std::min(t, len), y = y0 + dy * std::min(t, len);
        for (const blood::Near& n : blood::bodiesNear(x, y, 22)) {
            if (n.id == o.casterId || std::find(seen.begin(), seen.end(), n.id) != seen.end()) continue;
            seen.push_back(n.id);
            CByondValue args[7] = {num(x0 + 1), num(y0 + 1), num(x1 + 1), num(y1 + 1), o.caster, num(power), num(0)}, ret;
            Byond_CallProcByStrId(&n.mob, procSlashHit, args, 7, &ret);
        }
    }
}

// Dismantle: a warning line flickers for `delay` ticks, then the cut lands along it, len px from the caster's hand.
void stepDismantle(Orb& o) {
    float x1 = o.x + o.dx * o.len, y1 = o.y + o.dy * o.len;
    if (o.age == 1 && o.delay > 1) fx(o, FxWarn, o.x, o.y, x1, y1, o.power);
    if (o.age < o.delay) return;
    slashLine(o, o.x, o.y, x1, y1, o.power, o.power);
    CByondValue args[3] = {num(o.x + 1), num(o.y + 1), num(0.25f * o.power)}, ret;
    Byond_CallProcByStrId(&o.caster, procShake, args, 3, &ret);
    o.done = true;
}

// Dismantle Rush: a slash every 5 ticks for ~1.2 s, each from the hand toward the mouse, fanned out at random.
void stepDismantleRush(Orb& o) {
    float cx, cy;
    if (!centre(o.caster, cx, cy)) return void(o.done = true);
    followFrom(o, cx, cy);
    if (o.age == 1) fx(o, FxName, cx, cy, 0, 0, 2);
    if (o.age % 5 != 1) return;
    float a = std::atan2(o.dy, o.dx) + (unit(rng) - 0.5f) * 0.3f;  // a tight fan: the barrage lands on what is aimed at
    Orb s;
    s.kind = Dismantle;
    s.caster = o.caster;
    ByondValue_IncRef(&s.caster);
    s.casterId = o.casterId;
    s.dx = std::cos(a), s.dy = std::sin(a);
    float off = (unit(rng) - 0.5f) * 16;  // from a little to either side of the hand
    s.x = cx + s.dx * 14 - s.dy * off, s.y = cy + s.dy * 14 + s.dx * off;
    s.len = 200 + unit(rng) * 140, s.delay = 1, s.power = 0.8f, s.shots = 1;
    spawned.push_back(s);
    if (++o.shots >= 14) o.done = true;
}

// Who Cleave takes: the nearest living body (else a piece) within reach in front of the caster.
bool cleaveTarget(const Orb& o, float cx, float cy, float reach, blood::Near& out) {
    float bx = cx + o.dx * reach * 0.5f, by = cy + o.dy * reach * 0.5f, best = 1e9f;
    bool found = false, live = false;
    for (const blood::Near& n : blood::bodiesNear(bx, by, reach)) {
        if (n.id == o.casterId) continue;
        float d = std::hypot(n.cx - cx, n.cy - cy) + (n.piece ? 200 : 0);
        if (d < best) best = d, out = n, found = true, live = !n.piece;
    }
    (void)live;
    return found;
}

// Cleave: the nearest body in front is marked (a red grid flashes on it), then cut by a net of slashes crossing it;
// more slashes the healthier it is (Cleave adapts to what it cuts). Nothing in reach: one wide slash in front.
void stepCleave(Orb& o) {
    float cx, cy;
    if (!centre(o.caster, cx, cy)) return void(o.done = true);
    if (o.age == 1) {
        followFrom(o, cx, cy);
        blood::Near n;
        if (o.shots == 0) fx(o, FxName, cx, cy, 0, 0, 3);
        if (!cleaveTarget(o, cx, cy, 90, n)) {
            float a = std::atan2(o.dy, o.dx);
            float x0 = cx + std::cos(a + 1.1f) * 40, y0 = cy + std::sin(a + 1.1f) * 40;
            float x1 = cx + std::cos(a - 1.1f) * 40 + o.dx * 30, y1 = cy + std::sin(a - 1.1f) * 40 + o.dy * 30;
            slashLine(o, x0, y0, x1, y1, 1.2f, 1.4f);
            return void(o.done = true);
        }
        o.target = n.mob;
        ByondValue_IncRef(&o.target);
        o.targetId = n.id;
        o.x = n.cx, o.y = n.cy;
        fx(o, FxMark, n.cx, n.cy, 0, 0, 1);
        o.len = n.piece ? 2 : 4;  // slashes to land
        return;
    }
    float tx, ty;
    if (!centre(o.target, tx, ty)) tx = o.x, ty = o.y;
    else o.x = tx, o.y = ty;
    if (o.age < 9 || (o.age - 9) % 3) return;
    int k = (o.age - 9) / 3;
    if (k >= int(o.len)) {
        CByondValue args[3] = {num(tx + 1), num(ty + 1), num(0.9f)}, ret;
        Byond_CallProcByStrId(&o.caster, procShake, args, 3, &ret);
        return void(o.done = true);
    }
    // Each cut crosses the body through a point near its middle, at an angle a quarter turn and a bit from the last.
    float a = (k * 1.9f + unit(rng) * 0.5f), r = 44;
    float ox = tx + (unit(rng) - 0.5f) * 10, oy = ty + (unit(rng) - 0.5f) * 14;
    float x0 = ox - std::cos(a) * r, y0 = oy - std::sin(a) * r, x1 = ox + std::cos(a) * r, y1 = oy + std::sin(a) * r;
    fx(o, FxCleave, x0, y0, x1, y1, 1);
    slashLine(o, x0, y0, x1, y1, 1.4f, 1.1f);
}

// Cleave Rush: a Cleave every 12 ticks on whoever is nearest in front, five times.
void stepCleaveRush(Orb& o) {
    if (o.age == 1) {
        float cx, cy;
        if (centre(o.caster, cx, cy)) fx(o, FxName, cx, cy, 0, 0, 4);
    }
    if (o.age % 12 != 1) return;
    Orb s;
    s.kind = Cleave;
    s.caster = o.caster;
    ByondValue_IncRef(&s.caster);
    s.casterId = o.casterId;
    s.dx = o.dx, s.dy = o.dy, s.shots = 1;
    spawned.push_back(s);
    if (++o.shots >= 5) o.done = true;
}

// ■ Open (Divine Flame): held, it charges up to 10 s, and everything it does scales with how long (power 1 at the
// 1.2 s draw, 8.3 at 10 s: at full charge the explosion takes out about half the map). For 1.2 s flames are drawn into the hand and a bow of fire is drawn there (DM), aimed at the
// mouse; then the arrow flies, steering a little after the mouse and leaving a trail of fire, and where it lands the
// fire explodes: a fireball, a ring of burning ground, a crater, the blast.
void stepOpen(Orb& o) {
    float cx, cy;
    if (!centre(o.caster, cx, cy)) return void(o.done = true);
    followFrom(o, cx, cy);
    o.x = cx + o.dx * 22, o.y = cy + o.dy * 22;
    if (o.age == 1) fx(o, FxName, cx, cy, 0, 0, 5);
    if (o.age % 2 == 1) fx(o, FxBow, o.x, o.y, o.x + o.dx * 10, o.y + o.dy * 10, o.age / 72.f);
    float charge = std::max(1.f, o.age / 72.f);  // 1 .. 8.3
    if (o.age > 72 && o.age % 30 == 0) {  // over-charging: the ground shakes, harder and harder
        CByondValue args[3] = {num(o.x + 1), num(o.y + 1), num(0.3f * charge)}, ret;
        Byond_CallProcByStrId(&o.caster, procShake, args, 3, &ret);
    }
    if (o.age % std::max(1, int(4 / charge)) == 0) {  // flames gathering into the hand (its ball holds them there)
        float a = unit(rng) * 6.2832f, r = 40 + unit(rng) * 20;
        float px = o.x + std::cos(a) * r, py = o.y + std::sin(a) * r, s = 1.4f + unit(rng) * 0.8f;
        fire::fling(px, py, -std::cos(a) * s - std::sin(a) * 1.2f, -std::sin(a) * s + std::cos(a) * 1.2f, o.casterId);
    }
    if (o.age % 3 == 0) sparks(EnergyRed, o.x, o.y, 3, 3);
    if (o.age % 3 == 0 && charge > 1) sparks(EnergyRed, o.x, o.y, int(charge * 2), 2 + charge);
    showOrb(o, 0.4f + 0.8f * std::min(1.f, o.age / 72.f) + 0.25f * (charge - 1));
    if (o.age < 72 || (!o.released && o.age < 600)) return;
    // Loosed: becomes the arrow, as strong as the charge.
    o.power = charge;
    o.kind = Arrow, o.age = 0, o.flying = true;
    o.x = cx + o.dx * 30, o.y = cy + o.dy * 30;
    CByondValue args[3] = {num(o.x + 1), num(o.y + 1), num(0.6f)}, ret;
    Byond_CallProcByStrId(&o.caster, procShake, args, 3, &ret);
}

void stepArrow(Orb& o) {
    follow(o, 0.04f);
    float nx = o.x + o.dx * 12, ny = o.y + o.dy * 12;
    bool hit = solid(nx, ny) || o.age > 110;
    for (const blood::Near& n : blood::bodiesNear(nx, ny, 18))
        if (n.id != o.casterId && !n.piece) hit = true;
    o.x = nx, o.y = ny;
    fx(o, FxBow, o.x, o.y, o.x + o.dx * 10, o.y + o.dy * 10, -o.power);  // the arrow's heading and size (DM)
    for (int k = 0; k < (o.age % 2 == 0) + int(o.power / 3); k++) {
        float spread = 8 * std::sqrt(o.power);
        fire::ignite(o.x - o.dx * 10 + (unit(rng) - 0.5f) * spread, o.y - o.dy * 10 + (unit(rng) - 0.5f) * spread, o.casterId);
    }
    fire::fling(o.x - o.dx * 6, o.y - o.dy * 6, -o.dx * 2 + (unit(rng) - 0.5f) * 2, -o.dy * 2 + (unit(rng) - 0.5f) * 2, o.casterId);
    sparks(EnergyRed, o.x, o.y, 2, 3);
    showOrb(o, 1.1f + 0.3f * (o.power - 1));
    if (!hit) return;
    // The explosion, scaled by the charge k (1 .. 8.3): at full charge a crater ~25 tiles across each way.
    float x = o.x, y = o.y, k = o.power, sk = std::sqrt(k);
    if (o.field) forces::remove(o.field), o.field = 0;
    forces::add(forces::Repel, x, y, 240 * std::pow(k, 0.8f), 8 * sk, 10 + int(4 * sk), o.casterId);
    fire::burst(x, y, std::min(420, int(130 * k)), 3.6f * sk, o.casterId);
    int ring = std::min(260, int(36 * k));
    for (int n = 0; n < ring; n++) {  // burning ground, out past the crater
        float a = unit(rng) * 6.2832f, r = (50 + unit(rng) * 70) * std::pow(k, 1.1f);
        fire::ignite(x + std::cos(a) * r, y + std::sin(a) * r, o.casterId);
    }
    for (int i = 0; i < int(120 * std::min(k, 3.f)); i++) {
        float a = unit(rng) * 6.2832f, s = (4 + unit(rng) * 10) * sk;
        particles::spawnEnergy(EnergyRed, x, y, std::cos(a) * s, std::sin(a) * s, 20 + int(unit(rng) * 30));
    }
    dig::drill(x, y, 56 * std::pow(k, 1.26f));
    fx(o, FxBoom, x, y, 0, 0, k);
    hitBodies(o, x, y, 230 * std::pow(k, 1.1f), 1.3f * sk);
    CByondValue args[3] = {num(x + 1), num(y + 1), num(2.2f * sk)}, ret;
    Byond_CallProcByStrId(&o.caster, procShake, args, 3, &ret);
    o.done = true;
}
}  // namespace

void init(const CByondValue& light, const CByondValue& core) {
    lightType = light, coreType = core;
    procBlast = Byond_AddGetStrId("blast_hit");
    procPulled = Byond_AddGetStrId("pulled");
    procShake = Byond_AddGetStrId("power_shake");
    procSize = Byond_AddGetStrId("size");
    procSetup = Byond_AddGetStrId("setup");
    varClient = Byond_AddGetStrId("client");
    varAimX = Byond_AddGetStrId("aim_x");
    varAimY = Byond_AddGetStrId("aim_y");
    procFx = Byond_AddGetStrId("sukuna_fx");
    procSlashHit = Byond_AddGetStrId("slash_hit");
}

bool cast(const CByondValue& caster, int kind, float aimX, float aimY, float fromX, float fromY) {
    float cx, cy;
    if (!centre(caster, cx, cy)) return false;
    float dx = aimX - 1 - cx, dy = aimY - 1 - cy, len = std::hypot(dx, dy);
    if (len < 1) dx = 1, dy = 0, len = 1;
    Orb o;
    o.kind = Kind(kind);
    o.caster = caster;
    ByondValue_IncRef(&o.caster);
    o.casterId = uidOf(caster);
    o.dx = dx / len, o.dy = dy / len;
    o.x = cx + o.dx * 30, o.y = cy + o.dy * 30;  // in front of the caster, toward the mouse
    o.tx = aimX - 1, o.ty = aimY - 1;
    if (o.kind == Dismantle) {
        // At once, from any distance, strong: along the line the caster drew (right-drag), lengthened a little at each
        // end; with no line (the key), straight across the line of sight through the mouse.
        o.delay = 0, o.power = 2.2f;
        float lx = aimX - fromX, ly = aimY - fromY, ll = std::hypot(lx, ly);
        if (fromX >= 0 && ll >= 4) {
            o.dx = lx / ll, o.dy = ly / ll, o.len = ll + 24;
            o.x = fromX - 1 - o.dx * 12, o.y = fromY - 1 - o.dy * 12;
        } else {
            float a = std::atan2(o.dy, o.dx) + 1.5708f;
            o.len = 120, o.dx = std::cos(a), o.dy = std::sin(a);
            o.x = aimX - 1 - o.dx * o.len / 2, o.y = aimY - 1 - o.dy * o.len / 2;
        }
    }
    if (o.kind == Open) {  // held while there is a key to let go; one with no client (an NPC) looses at once
        CByondValue c;
        o.released = !Byond_ReadVarByStrId(&caster, varClient, &c) || ByondValue_IsNull(&c);
    }
    if (o.kind != Dismantle && o.kind != DismantleRush && o.kind != Cleave && o.kind != CleaveRush) makeVisuals(o);
    orbs.push_back(o);
    return true;
}

void infinityOn(const CByondValue& caster, bool on) {
    u4c id = uidOf(caster);
    auto it = std::find_if(infinity.begin(), infinity.end(), [&](auto& p) { return p.first == id; });
    blood::setShield(caster, on);
    if (on && it == infinity.end()) {
        float x, y;
        if (centre(caster, x, y)) infinity.push_back({id, forces::add(forces::Stasis, x, y, 46, 0, -1, id)});
    } else if (!on && it != infinity.end()) {
        forces::remove(it->second);
        infinity.erase(it);
    }
}

// A flying Red that meets a Blue (either flying or holding) fuses with it into Hollow Purple, there, already thrown,
// heading on in Red's direction, Red's caster's. Both go.
void fuse() {
    std::vector<Orb> born;
    for (Orb& r : orbs) {
        if (r.kind != Red || !r.flying || r.done) continue;
        for (Orb& b : orbs) {
            if (b.kind != Blue || b.done || std::hypot(b.x - r.x, b.y - r.y) > 40) continue;
            float x = (r.x + b.x) / 2, y = (r.y + b.y) / 2;
            r.done = b.done = true;
            for (int i = 0; i < 160; i++) {  // the flash of the two mixing
                float a = unit(rng) * 6.2832f, s = 2 + unit(rng) * 7;
                particles::spawnEnergy(EnergyPurple, x, y, std::cos(a) * s, std::sin(a) * s, 25 + int(unit(rng) * 30));
            }
            sparks(EnergyPurple, x, y, 50, 12);
            Orb o;
            o.kind = Purple;
            o.caster = r.caster;
            ByondValue_IncRef(&o.caster);
            o.casterId = r.casterId;
            o.dx = r.dx, o.dy = r.dy;
            o.x = x, o.y = y, o.tx = r.tx, o.ty = r.ty;
            o.flying = true;
            o.field = forces::add(forces::Attract, x, y, 54, 1.2f, -1, o.casterId);
            born.push_back(o);
            break;
        }
    }
    for (Orb& o : born) {
        makeVisuals(o);
        orbs.push_back(o);
    }
}

// The orb's ball: a Core field on it, its radius by kind and state (0: none yet).
void updateBall(Orb& o) {
    float r = 0;
    switch (o.kind) {
    case Red: r = o.flying ? 40 : 18 + 22 * std::min(1.f, o.age / 30.f); break;
    case Blue: r = o.holding ? 40 + 22 * std::min(1.f, o.age / 60.f) : 38; break;
    case Purple: r = o.flying ? 64 : (o.age >= 60 ? 40 : 0); break;
    case Nuke: r = o.holding ? 50 + 60 * std::min(1.f, o.age / 120.f) : 40; break;
    case Open: r = 34; break;   // the fire gathered at the hand
    case Arrow: r = 30; break;  // ...pulled along after the arrow
    default: break;             // the slashes have no ball
    }
    if (r <= 0) return;
    if (!o.ball) o.ball = forces::add(forces::Core, o.x, o.y, r, 2.6f, -1, o.casterId);
    forces::move(o.ball, o.x, o.y);
    forces::set(o.ball, r, 2.6f);
}

void step(const std::vector<Collider>& players, const std::vector<CByondValue>& mobs) {
    // Infinity's fields follow their casters.
    for (size_t n = 0; n < mobs.size(); n++)
        for (auto& [id, field] : infinity)
            if (id == uidOf(mobs[n])) forces::move(field, players[n].x, players[n].y);
    for (Orb& o : orbs) {
        o.age++;
        switch (o.kind) {
        case Red: stepRed(o); break;
        case Blue: stepBlue(o); break;
        case Purple: stepPurple(o); break;
        case Nuke: stepNuke(o); break;
        case Dismantle: stepDismantle(o); break;
        case DismantleRush: stepDismantleRush(o); break;
        case Cleave: stepCleave(o); break;
        case CleaveRush: stepCleaveRush(o); break;
        case Open: stepOpen(o); break;
        case Arrow: stepArrow(o); break;
        }
        if (!o.done) updateBall(o);
    }
    fuse();
    for (Orb& s : spawned) orbs.push_back(s);
    spawned.clear();
    std::erase_if(orbs, [](Orb& o) {
        if (!o.done) return false;
        if (o.field) forces::remove(o.field);
        if (o.ball) forces::remove(o.ball);
        if (o.targetId) ByondValue_DecRef(&o.target);
        dropVisuals(o);
        ByondValue_DecRef(&o.caster);
        return true;
    });
}

int count() { return int(orbs.size()); }

void release(const CByondValue& caster) {
    u4c id = uidOf(caster);
    for (Orb& o : orbs)
        if (o.casterId == id && o.kind == Open) o.released = true;
}

}  // namespace sim::powers
