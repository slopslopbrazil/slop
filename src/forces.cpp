// Force fields: what the Limitless powers do to everything else. A field is a circle on the floor that pulls toward its
// middle (attract: Blue), pushes out of it (repel: Red), or holds still what is in it (stasis: Infinity). Every
// simulation asks the fields about the things it moves each tick: liquid and energy droplets (particles.cpp), flames
// (fire.cpp), blood drops in flight and severed pieces (blood.cpp). Players are pushed by the powers themselves
// (DM: knockback), so a field is the one place all the systems meet.
//
// Attract pulls with strength * sqrt(1 - d / r) toward the middle and a third of that sideways (anticlockwise), so what
// it pulls spirals in as a vortex instead of piling up in a line. Repel pushes outward with strength * (1 - d / r)^2.
// Stasis does not push: inside it, motion stops.
// Core is an orb's ball: inside its core (the inner 40% of the radius) nothing pulls; outside, a spring pulls back in,
// linear in how far out, `strength` at the rim. The fluid's own pressure spreads what is inside evenly, so the energy
// fills a round ball. As the orb moves, the core carries its contents along, so the ball stays round in flight.
#include <algorithm>
#include <cmath>

#include "liquid.h"

namespace sim::forces {
namespace {

struct Field {
    int id;
    Type type;
    float x, y, radius, strength;
    int ttl;  // ticks left (-1: until removed)
    u4c owner;
    float mx = 0, my = 0;  // moved this tick
};
std::vector<Field> fields;
int nextId = 1;

}  // namespace

int add(Type type, float x, float y, float radius, float strength, int ttl, u4c owner) {
    fields.push_back({nextId, type, x, y, radius, strength, ttl, owner});
    return nextId++;
}

void move(int id, float x, float y) {
    for (Field& f : fields)
        if (f.id == id) f.mx += x - f.x, f.my += y - f.y, f.x = x, f.y = y;
}

void set(int id, float radius, float strength) {
    for (Field& f : fields)
        if (f.id == id) f.radius = radius, f.strength = strength;
}

void remove(int id) {
    std::erase_if(fields, [&](const Field& f) { return f.id == id; });
}

bool any() { return !fields.empty(); }

bool sample(float x, float y, float& ax, float& ay) {
    ax = ay = 0;
    bool frozen = false;
    for (const Field& f : fields) {
        float ex = x - f.x, ey = y - f.y, d2 = ex * ex + ey * ey;
        if (d2 >= f.radius * f.radius) continue;
        float d = std::sqrt(d2), t = d / f.radius;
        if (f.type == Stasis) {
            frozen = true;
            continue;
        }
        float ux = d > 1e-3f ? ex / d : 0, uy = d > 1e-3f ? ey / d : 0;
        if (f.type == Core) {
            float core = f.radius * 0.4f;
            if (d > core) {
                float s = f.strength * (d - core) / (f.radius - core);
                ax -= ux * s, ay -= uy * s;
            }
        } else if (f.type == Attract) {
            float s = f.strength * std::sqrt(1 - t);
            ax += -ux * s - uy * s * 0.35f, ay += -uy * s + ux * s * 0.35f;  // in, and round
        } else {
            float s = f.strength * (1 - t) * (1 - t);
            ax += ux * s, ay += uy * s;
        }
    }
    return frozen;
}

bool carry(float x, float y, float& dx, float& dy) {
    dx = dy = 0;
    bool any = false;
    for (const Field& f : fields) {
        if (f.type != Core || (f.mx == 0 && f.my == 0)) continue;
        float ex = x - f.x + f.mx, ey = y - f.y + f.my, core = f.radius * 0.4f + 4;  // where it was, before the move
        if (ex * ex + ey * ey >= core * core) continue;
        dx += f.mx, dy += f.my, any = true;
    }
    return any;
}
void step() {
    for (Field& f : fields) {
        f.mx = f.my = 0;
        if (f.ttl > 0) f.ttl--;
    }
    std::erase_if(fields, [](const Field& f) { return f.ttl == 0; });
}

}  // namespace sim::forces
