// The NO. screen's BYOND logos as physics: circles on the 480x480 screen that move at a constant speed and bounce
// elastically off the screen's edges, off each other, off the "NO." text, and off the character, who is a solid
// shape: his sprite's own pixels (the silhouette DM reads from icons/body_no.dmi), scaled up and leaning as his
// animation leans him.
//
// - Logo against logo: equal masses, so an elastic bounce swaps the two velocities' components along the line between
//   their centres; overlap is pushed apart half each way.
// - Against an edge, the text's box or the character: the logo is pushed back out to its radius and its velocity
//   reflected about the surface normal, v - 2 (v . n) n, which keeps its speed.
// - The character's lean is worked out from time with the same curve the client animates: four steps of NO_TIME
//   (0 to -sway, back to 0, to +sway, back to 0), each eased in and out with a sine, (1 - cos(pi u)) / 2. The text's
//   offset follows its own animation the same way. The nod's small squash is left out of the character's shape.
// - Every step each logo's speed is set back to the same value, so they never lose speed (or gain it).
//
// Each scene (one player's NO. screen) moves its logos by calling their DM proc place(x, y, angle) every tick.
#include <algorithm>
#include <cmath>
#include <random>
#include <string>
#include <unordered_map>

#include "liquid.h"

namespace sim::nophys {
namespace {

constexpr float kPi = 3.14159265f;

struct Logo {
    CByondValue obj;
    float x, y, vx, vy, angle, spin;
};

struct Params {
    float speed, spin;            // px and degrees per decisecond
    float radius;                 // a logo's, px
    float cx, cy, scale;          // the character's icon centre on screen, and its scale
    float hipX, hipY;             // the hips, sprite px (y up)
    float sway, stepTime;         // degrees; deciseconds per animation step
    float headHeight, nodDrop;    // px on screen: head above the hips; how far the head drops at the bottom of a nod
    float tx1, ty1, tx2, ty2;     // the text's box at rest, screen px
};

struct Scene {
    std::vector<Logo> logos;
    float start = 0, last = 0;
};

Params P;
uint8_t mask[32][32];  // [y up][x]: the character's silhouette
std::unordered_map<u4c, Scene> scenes;
std::mt19937 rng(2026);

float eased(float u) { return (1 - std::cos(kPi * u)) / 2; }

// The animation's step and how far through it (eased), at time t.
void phase(const Scene& s, float t, int steps, int& i, float& e) {
    float p = std::fmod(t - s.start, steps * P.stepTime);
    i = int(p / P.stepTime);
    e = eased((p - i * P.stepTime) / P.stepTime);
}

float swayAt(const Scene& s, float t) {  // degrees, clockwise
    int i;
    float e;
    phase(s, t, 4, i, e);
    const float k[4] = {-e, -(1 - e), e, 1 - e};
    return P.sway * k[i];
}

// The text's offset: the opposite of the head's movement, which at the end of steps 0 and 2 is a lean of -sway or
// +sway about the hips and the nod's drop.
void textOffset(const Scene& s, float t, float& ox, float& oy) {
    int i;
    float e;
    phase(s, t, 4, i, e);
    float lean = (i < 2 ? -P.sway : P.sway) * kPi / 180;
    float hx = std::sin(lean) * P.headHeight, hy = (std::cos(lean) - 1) * P.headHeight - P.nodDrop;
    float f = (i % 2 == 0) ? e : 1 - e;
    ox = -hx * f, oy = -hy * f;
}

// BYOND's Turn: clockwise, y up.
void turnCw(float deg, float& x, float& y) {
    float a = deg * kPi / 180, c = std::cos(a), sn = std::sin(a);
    float nx = x * c + y * sn, ny = -x * sn + y * c;
    x = nx, y = ny;
}

void reflect(Logo& l, float nx, float ny) {
    float d = l.vx * nx + l.vy * ny;
    if (d < 0) l.vx -= 2 * d * nx, l.vy -= 2 * d * ny;
}

// Against the character: into his sprite's frame (undo the scale and the lean about the hips), find the nearest solid
// pixel within the logo's radius, push out along the line from it and reflect, all turned back to the screen.
void collideCharacter(Logo& l, float lean) {
    const float hx = P.hipX - 16, hy = P.hipY - 16;
    float vx = (l.x - P.cx) / P.scale - hx, vy = (l.y - P.cy) / P.scale - hy;
    turnCw(-lean, vx, vy);
    float qx = vx + hx + 16, qy = vy + hy + 16;  // sprite pixels, y up
    const float r = P.radius / P.scale;
    float best = 1e9f, bx = 0, by = 0;
    for (int y = int(std::floor(qy - r)) - 1; y <= int(qy + r) + 1; y++)
        for (int x = int(std::floor(qx - r)) - 1; x <= int(qx + r) + 1; x++) {
            if (x < 0 || y < 0 || x >= 32 || y >= 32 || !mask[y][x]) continue;
            float cx = std::clamp(qx, float(x), float(x + 1)), cy = std::clamp(qy, float(y), float(y + 1));
            float d = std::hypot(qx - cx, qy - cy);
            if (d < best) best = d, bx = cx, by = cy;
        }
    if (best >= r) return;
    float nx = qx - bx, ny = qy - by;
    if (best < 1e-4f) nx = qx - 16, ny = qy - 12, best = std::hypot(nx, ny);  // inside: out from his middle
    nx /= best, ny /= best;
    qx = bx + nx * r, qy = by + ny * r;
    vx = qx - 16 - hx, vy = qy - 16 - hy;  // back to the screen
    turnCw(lean, vx, vy);
    l.x = P.cx + (vx + hx) * P.scale, l.y = P.cy + (vy + hy) * P.scale;
    turnCw(lean, nx, ny);
    reflect(l, nx, ny);
}

void collideBox(Logo& l, float x1, float y1, float x2, float y2) {
    float cx = std::clamp(l.x, x1, x2), cy = std::clamp(l.y, y1, y2);
    float nx = l.x - cx, ny = l.y - cy, d = std::hypot(nx, ny);
    if (d >= P.radius) return;
    if (d < 1e-4f) {  // inside: out the nearest side
        float dl = l.x - x1, dr = x2 - l.x, db = l.y - y1, dt = y2 - l.y, m = std::min({dl, dr, db, dt});
        nx = m == dl ? -1.f : m == dr ? 1.f : 0.f, ny = m == db ? -1.f : m == dt ? 1.f : 0.f;
        d = 0;
        cx = m == dl ? x1 : m == dr ? x2 : l.x, cy = m == db ? y1 : m == dt ? y2 : l.y;
    } else {
        nx /= d, ny /= d;
    }
    l.x = cx + nx * P.radius, l.y = cy + ny * P.radius;
    reflect(l, nx, ny);
}

void collideLogos(Logo& a, Logo& b) {
    float dx = b.x - a.x, dy = b.y - a.y, d = std::hypot(dx, dy);
    if (d >= 2 * P.radius || d < 1e-4f) return;
    float nx = dx / d, ny = dy / d, push = (2 * P.radius - d) / 2;
    a.x -= nx * push, a.y -= ny * push, b.x += nx * push, b.y += ny * push;
    float va = a.vx * nx + a.vy * ny, vb = b.vx * nx + b.vy * ny;
    if (va - vb <= 0) return;  // already parting
    a.vx += (vb - va) * nx, a.vy += (vb - va) * ny;
    b.vx += (va - vb) * nx, b.vy += (va - vb) * ny;
}

void step(Scene& s, float t) {
    float dt = std::clamp(t - s.last, 0.f, 1.f);
    s.last = t;
    const float lean = swayAt(s, t);
    float ox, oy;
    textOffset(s, t, ox, oy);
    for (Logo& l : s.logos) {
        l.x += l.vx * dt, l.y += l.vy * dt;
        l.angle = std::fmod(l.angle + l.spin * dt, 360.f);
    }
    for (size_t i = 0; i < s.logos.size(); i++)
        for (size_t j = i + 1; j < s.logos.size(); j++) collideLogos(s.logos[i], s.logos[j]);
    for (Logo& l : s.logos) {
        collideCharacter(l, lean);
        collideBox(l, P.tx1 + ox, P.ty1 + oy, P.tx2 + ox, P.ty2 + oy);
        // The screen's edges.
        if (l.x < P.radius) l.x = P.radius, l.vx = std::abs(l.vx);
        if (l.x > 480 - P.radius) l.x = 480 - P.radius, l.vx = -std::abs(l.vx);
        if (l.y < P.radius) l.y = P.radius, l.vy = std::abs(l.vy);
        if (l.y > 480 - P.radius) l.y = 480 - P.radius, l.vy = -std::abs(l.vy);
        float v = std::hypot(l.vx, l.vy);  // never losing (or gaining) speed
        if (v > 1e-4f) l.vx *= P.speed / v, l.vy *= P.speed / v;
        CByondValue args[3] = {num(l.x), num(l.y), num(l.angle)}, result = nullValue();
        Byond_CallProc(&l.obj, "place", args, 3, &result);
    }
}

}  // namespace

// The parameters and the character's silhouette: 1024 characters, '1' where his sprite is solid, row by row from the
// bottom (y up), x left to right.
void configure(const std::vector<float>& p, const std::string& silhouette) {
    P = Params{p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7], p[8], p[9], p[10], p[11], p[12], p[13], p[14], p[15]};
    for (int i = 0; i < 1024 && i < int(silhouette.size()); i++) mask[i / 32][i % 32] = silhouette[i] == '1';
}

void start(u4c id, float t, const std::vector<CByondValue>& objs, const std::vector<std::pair<float, float>>& at) {
    Scene& s = scenes[id];
    for (Logo& l : s.logos) ByondValue_DecRef(&l.obj);
    s.logos.clear();
    s.start = s.last = t;
    std::uniform_real_distribution<float> unit(0, 1);
    for (size_t i = 0; i < objs.size() && i < at.size(); i++) {
        float a = unit(rng) * 2 * kPi;
        CByondValue obj = objs[i];
        ByondValue_IncRef(&obj);  // released when the scene stops
        s.logos.push_back(Logo{obj, at[i].first, at[i].second, std::cos(a) * P.speed, std::sin(a) * P.speed,
                               unit(rng) * 360, (unit(rng) < 0.5f ? -1 : 1) * P.spin});
    }
}

void stop(u4c id) {
    auto it = scenes.find(id);
    if (it == scenes.end()) return;
    for (Logo& l : it->second.logos) ByondValue_DecRef(&l.obj);
    scenes.erase(it);
}

void stepAll(float t) {
    for (auto& [id, s] : scenes) step(s, t);
}

bool active() { return !scenes.empty(); }

}  // namespace sim::nophys
