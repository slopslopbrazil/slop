// The functions DM calls: call_ext("./libsim.so", "byond:<Name>")(args). Everything runs on BYOND's main thread.
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>

#include <algorithm>
#include "liquid.h"

namespace sim {
Vars vars;
SolidMap solidMap;
std::vector<ViewRect> viewRects;
}  // namespace sim

using namespace sim;

namespace {

// Player colliders keyed by mob reference. Players use pixel movement, so each collider is simply the centre of its
// mob's bounding box (bound_pixloc(mob, 0); world pixels start at 1 in BYOND, at 0 here), and its velocity is how far
// that centre moved since the last tick.
struct Tracked {
    Collider c;
    bool seen;
    float shownDrag = 0;  // the water_drag last written to the mob
};
std::unordered_map<u4c, Tracked> tracked;

// Set by TimeStop() while anyone's Sandevistan is running: LiquidStep then holds the world still.
bool timeStopped = false;

// Fills `out` with a collider per player on the map and `onMap` with the matching mob.
void trackPlayers(const CByondValue& list, std::vector<Collider>& out, std::vector<CByondValue>& onMap) {
    u4c len = 0;
    Byond_ReadList(&list, nullptr, &len);  // asks for the length
    std::vector<CByondValue> mobs(len);
    if (len && !Byond_ReadList(&list, mobs.data(), &len)) return;
    for (auto& [ref, t] : tracked) t.seen = false;
    for (u4c i = 0; i < len; i++) {
        CByondPixLoc pl;
        if (!Byond_BoundPixLoc(&mobs[i], 0, &pl) || pl.z == 0) continue;  // off the map
        float x = pl.x - 1, y = pl.y - 1;
        u4c id = ByondValue_GetRef(&mobs[i]);
        auto [it, fresh] = tracked.try_emplace(id, Tracked{{x, y, 0, 0, id}, true});
        Collider& c = it->second.c;
        it->second.seen = true;
        float ex = x - c.x, ey = y - c.y;
        if (fresh || ex * ex + ey * ey > 4.f * kTilePx * kTilePx) {  // new, or teleported: no motion, no push
            c = {x, y, 0, 0, id};
        } else {
            c.vx = ex, c.vy = ey;
            c.x = x, c.y = y;
        }
        static const u4c varView = Byond_AddGetStrId("sight_view");
        CByondValue v;
        c.view = Byond_ReadVarByStrId(&mobs[i], varView, &v) && ByondValue_IsNum(&v) ? std::clamp(ByondValue_GetNum(&v), 3.f, 12.f) : 7.f;
        out.push_back(c);
        onMap.push_back(mobs[i]);
    }
    std::erase_if(tracked, [](const auto& kv) { return !kv.second.seen; });
}

// Writes each player's drag (0..1, how deep in sticky water) to its mob's water_drag, when it changes by 5%.
void writeDrag(const std::vector<CByondValue>& mobs, const std::vector<float>& drag) {
    for (size_t i = 0; i < mobs.size(); i++) {
        float d = std::round(drag[i] * 20) / 20;
        Tracked& t = tracked[ByondValue_GetRef(&mobs[i])];
        if (d == t.shownDrag) continue;
        CByondValue v = num(d);
        Byond_WriteVarByStrId(&mobs[i], vars.water_drag, &v);
        t.shownDrag = d;
    }
}


}  // namespace

// Sanity check: the sum of the numeric arguments.
extern "C" BYOND_EXPORT CByondValue AddNumbers(u4c n, CByondValue v[]) {
    float total = 0;
    for (u4c i = 0; i < n; i++) total += numOf(v[i]);
    return num(total);
}

// The BYOND server version this library is running inside, as text.
extern "C" BYOND_EXPORT CByondValue Version(u4c, CByondValue[]) {
    u4c version = 0, build = 0;
    Byond_GetVersion(&version, &build);
    char buf[64];
    std::snprintf(buf, sizeof buf, "BYOND %u.%u", unsigned(version), unsigned(build));
    CByondValue ret = nullValue();
    ByondValue_SetStr(&ret, buf);
    return ret;
}

// LiquidInit(water_droplet_type, blood_droplet_type, water_tile_type, bubble_type): after MazeBuild, readies the simulations on its
// solid map.
extern "C" BYOND_EXPORT CByondValue LiquidInit(u4c n, CByondValue v[]) {
    if (n < 3 || !solidMap.w) {
        Byond_CRASH("LiquidInit(water_droplet_type, blood_droplet_type, water_tile_type), after MazeBuild");
        return nullValue();
    }
    vars.init();
    particles::init(v[0], v[1], n > 3 ? v[3] : nullValue(), n > 4 ? v[4] : nullValue());
    pipes::init(v[2]);
    return num(1);
}

namespace {
// A liquid's name to its particle kind; false for "turf" and anything unknown.
bool kindOf(const CByondValue& v, particles::Kind& kind) {
    char name[16];
    u4c len = sizeof name;
    if (!ByondValue_IsStr(&v) || !Byond_ToString(&v, name, &len)) return false;
    if (!std::strcmp(name, "water")) kind = particles::Water;
    else if (!std::strcmp(name, "blood")) kind = particles::Blood;
    else return false;
    return true;
}
}  // namespace

// PourParticles(liquid, x, y, count): droplets of "water" or "blood" round world pixel (x, y). Returns how many.
extern "C" BYOND_EXPORT CByondValue PourParticles(u4c n, CByondValue v[]) {
    particles::Kind kind;
    if (n < 4 || !kindOf(v[0], kind)) return num(0);
    return num(float(particles::pour(kind, numOf(v[1]), numOf(v[2]), int(numOf(v[3])))));
}

// AddReservoir(liquid, x1, y1, x2, y2, per_tile): keeps those tiles (1-based, inclusive) full of droplets.
extern "C" BYOND_EXPORT CByondValue AddReservoir(u4c n, CByondValue v[]) {
    particles::Kind kind;
    if (n < 6 || !kindOf(v[0], kind)) return num(0);
    particles::addReservoir(kind, int(numOf(v[1])) - 1, int(numOf(v[2])) - 1, int(numOf(v[3])) - 1, int(numOf(v[4])) - 1,
                            int(numOf(v[5])));
    return num(1);
}

// SetColor(liquid, "#rrggbb"): the colour of "water" droplets, "blood" droplets or "turf" water.
extern "C" BYOND_EXPORT CByondValue SetColor(u4c n, CByondValue v[]) {
    if (n < 2) return num(0);
    char text[16], name[16];
    u4c len = sizeof text, nlen = sizeof name;
    Rgb c;
    if (!Byond_ToString(&v[1], text, &len) || !parseColor(text, c)) return num(0);
    particles::Kind kind;
    if (kindOf(v[0], kind)) particles::setColor(kind, c);
    else if (Byond_ToString(&v[0], name, &nlen) && !std::strcmp(name, "turf")) pipes::setColor(c);
    else return num(0);
    return num(1);
}

// AddSource(source_obj, volume): a turf-water source on the tile source_obj stands on, holding volume tiles^3.
extern "C" BYOND_EXPORT CByondValue AddSource(u4c n, CByondValue v[]) {
    CByondXYZ xyz;
    if (n < 2 || !Byond_XYZ(&v[0], &xyz) || xyz.z == 0) return num(0);
    pipes::addSource(xyz.x - 1, xyz.y - 1, numOf(v[1]), v[0]);
    return num(1);
}

// SetOption(name, on): "collisions" (droplets flash red on a hit) or "sticky" (droplets cling and slow players).
extern "C" BYOND_EXPORT CByondValue SetOption(u4c n, CByondValue v[]) {
    if (n < 2 || !ByondValue_IsStr(&v[0])) return num(0);
    char name[32];
    u4c len = sizeof name;
    if (!Byond_ToString(&v[0], name, &len)) return num(0);
    bool on = ByondValue_IsTrue(&v[1]);
    if (!std::strcmp(name, "collisions")) particles::setShowCollisions(on);
    else if (!std::strcmp(name, "sticky")) particles::setSticky(on);
    else return num(0);
    return num(1);
}

// LiquidStep(players): one tick of every simulation; players is a list of mobs that push water. Returns how long the
// tick took in this library, in microseconds.
// The server's cost per module, microseconds a tick, smoothed (Profile()).
namespace {
const char* const kModules[] = {"players", "powers", "liquid particles", "turf water", "wave pool", "fov", "fire", "forces", "vapor", "blood", "light"};
constexpr int kModuleCount = sizeof kModules / sizeof *kModules;
float moduleUs[kModuleCount] = {}, moduleMax[kModuleCount] = {};
}  // namespace

extern "C" BYOND_EXPORT CByondValue LiquidStep(u4c n, CByondValue v[]) {
    using clock = std::chrono::steady_clock;
    auto start = clock::now(), mark = start;
    int k = 0;
    auto lap = [&] {
        auto now = clock::now();
        float us = std::chrono::duration<float, std::micro>(now - mark).count();
        moduleUs[k] = moduleUs[k] * 0.97f + us * 0.03f;
        moduleMax[k] = std::max(moduleMax[k] * 0.999f, us);
        mark = now, k++;
    };
    std::vector<Collider> players;
    std::vector<CByondValue> mobs;
    if (n) trackPlayers(v[0], players, mobs);
    lap();
    // Time stopped (Sandevistan): the world holds still. Nothing that moves on its own is stepped: liquids, fire,
    // steam, blood, the powers' orbs and the fields' lives all wait where they are, and catch up nothing afterwards,
    // so time simply resumes. Sight and light still follow the players who can move.
    const bool stopped = timeStopped;
    if (!stopped) powers::step(players, mobs);
    viewRects.clear();
    for (const Collider& c : players) {  // each player's view: client.view tiles each side, and half the middle tile
        float h = (c.view + 0.5f) * kTilePx;
        viewRects.push_back({c.x - h, c.y - h, c.x + h, c.y + h});
    }
    lap();
    if (!stopped) {
        std::vector<float> drag;
        particles::step(players, drag);
        writeDrag(mobs, drag);
    }
    lap();
    if (!stopped) pipes::step(players);
    lap();
    if (!stopped) waves::step(players);
    lap();
    fov::step(players, mobs);
    lap();
    if (!stopped) fire::step(players, mobs);
    lap();
    if (!stopped) forces::step();
    lap();
    if (!stopped) vapor::step();
    lap();
    if (stopped) blood::stepFrozen();
    else blood::step(), ragdoll::step();  // ragdolls hold still in stopped time too
    lap();
    light::step();
    lap();
    return num(float(std::chrono::duration<double, std::micro>(clock::now() - start).count()));
}

// Profile(): each module's average and recent worst microseconds a tick.
extern "C" BYOND_EXPORT CByondValue Profile(u4c, CByondValue[]) {
    std::string out;
    float total = 0;
    char buf[96];
    for (int k = 0; k < kModuleCount; k++) {
        total += moduleUs[k];
        std::snprintf(buf, sizeof buf, "%s%s %.0f (max %.0f)", k ? ", " : "", kModules[k], moduleUs[k], moduleMax[k]);
        out += buf;
    }
    std::snprintf(buf, sizeof buf, " | total %.0f us", total);
    out += buf;
    CByondValue ret = nullValue();
    ByondValue_SetStr(&ret, out.c_str());
    return ret;
}

// DigInit(floor_type, block_type): after MazeBuild, readies the drill.
extern "C" BYOND_EXPORT CByondValue DigInit(u4c n, CByondValue v[]) {
    if (n < 2 || !solidMap.w) return num(0);
    dig::init(v[0], v[1]);
    return num(1);
}

// Dig(mob, x, y): the mob drills toward world pixel (x, y), 1-based like pixlocs: the first solid block on the line
// from its centre that way, within the drill's range, wherever on that line the click was.
// Returns list(beam length in px, blocks broken): the length is to the wall hit, or the full range on a miss.
extern "C" BYOND_EXPORT CByondValue Dig(u4c n, CByondValue v[]) {
    constexpr float kRange = 96, kRadius = 7;  // px: 3 tiles from the player's centre; the bite
    float length = kRange, broke = 0;
    CByondPixLoc pl;
    if (n >= 3 && Byond_BoundPixLoc(&v[0], 0, &pl) && pl.z != 0) {
        float hx, hy;
        if (dig::firstSolid(pl.x - 1, pl.y - 1, numOf(v[1]) - 1, numOf(v[2]) - 1, kRange, hx, hy)) {
            float dx = hx - (pl.x - 1), dy = hy - (pl.y - 1);
            length = std::sqrt(dx * dx + dy * dy);
            // Bite a little past the surface, so the blocks right at it are inside the radius.
            if (length > 0) hx += dx / length * 3, hy += dy / length * 3;
            broke = float(dig::drill(hx, hy, kRadius));
        }
    }
    CByondValue list = nullValue(), items[2] = {num(length), num(broke)};
    if (!Byond_CreateList(&list) || !Byond_WriteList(&list, items, 2)) return nullValue();
    return list;
}

// NoConfigure(params list, silhouette text): the NO. logos' physics settings (see nophys.cpp's Params, in order) and
// the character's silhouette (1024 '0'/'1', rows from the bottom).
extern "C" BYOND_EXPORT CByondValue NoConfigure(u4c n, CByondValue v[]) {
    if (n < 2) return num(0);
    u4c len = 0;
    Byond_ReadList(&v[0], nullptr, &len);
    std::vector<CByondValue> items(len);
    if (len) Byond_ReadList(&v[0], items.data(), &len);
    std::vector<float> params;
    for (const CByondValue& x : items) params.push_back(numOf(x));
    if (params.size() < 16) return num(0);
    std::string text(2048, '\0');
    u4c tlen = u4c(text.size());
    if (!Byond_ToString(&v[1], text.data(), &tlen)) return num(0);
    nophys::configure(params, text.c_str());
    return num(1);
}

// NoStart(scene, time, logos, positions): a player's NO. screen starts; `scene` identifies it (its character object),
// time is world.time when its animation started, positions a flat list x1, y1, x2, y2, ... for the logos.
extern "C" BYOND_EXPORT CByondValue NoStart(u4c n, CByondValue v[]) {
    if (n < 4) return num(0);
    auto readList = [](const CByondValue& l) {
        u4c len = 0;
        Byond_ReadList(&l, nullptr, &len);
        std::vector<CByondValue> items(len);
        if (len) Byond_ReadList(&l, items.data(), &len);
        items.resize(len);
        return items;
    };
    std::vector<CByondValue> logos = readList(v[2]), flat = readList(v[3]);
    std::vector<std::pair<float, float>> at;
    for (size_t i = 0; i + 1 < flat.size(); i += 2) at.push_back({numOf(flat[i]), numOf(flat[i + 1])});
    nophys::start(ByondValue_GetRef(&v[0]), numOf(v[1]), logos, at);
    return num(1);
}

// NoStop(scene): its NO. screen closed.
extern "C" BYOND_EXPORT CByondValue NoStop(u4c n, CByondValue v[]) {
    if (n) nophys::stop(ByondValue_GetRef(&v[0]));
    return num(1);
}

// NoStep(time): one physics step of every open NO. screen, at world.time.
extern "C" BYOND_EXPORT CByondValue NoStep(u4c n, CByondValue v[]) {
    if (n && nophys::active()) nophys::stepAll(numOf(v[0]));
    return num(nophys::active() ? 1 : 0);
}

// WavePoolInit(controller, x1, y1, x2, y2): the wave pool covers those tiles (1-based, inclusive).
extern "C" BYOND_EXPORT CByondValue WavePoolInit(u4c n, CByondValue v[]) {
    if (n < 5) return num(0);
    waves::init(v[0], int(numOf(v[1])) - 1, int(numOf(v[2])) - 1, int(numOf(v[3])) - 1, int(numOf(v[4])) - 1);
    return num(1);
}

// FireInit(flame_type, light_type, vapor_type): after LiquidInit, readies the flamethrower and the vapour fire boils
// liquid into.
extern "C" BYOND_EXPORT CByondValue FireInit(u4c n, CByondValue v[]) {
    if (n < 3) return num(0);
    fire::init(v[0], v[1]);
    vapor::init(v[2]);
    return num(1);
}

// FireEmit(mob, x, y): the mob fires this tick's fire particles from its centre toward world pixel (x, y), 1-based
// like pixlocs (as Dig: wherever the mouse is on that line).
extern "C" BYOND_EXPORT CByondValue FireEmit(u4c n, CByondValue v[]) {
    CByondPixLoc pl;
    if (n < 3 || !Byond_BoundPixLoc(&v[0], 0, &pl) || pl.z == 0) return num(0);
    fire::emit(pl.x - 1, pl.y - 1, numOf(v[1]) - pl.x, numOf(v[2]) - pl.y, uidOf(v[0]));
    return num(1);
}

// LightInit(tile_type, "#ambient"): after MazeBuild, readies the lighting; tile_type is the per-tile light map /obj.
extern "C" BYOND_EXPORT CByondValue LightInit(u4c n, CByondValue v[]) {
    char text[16];
    u4c len = sizeof text;
    Rgb amb;
    if (n < 2 || !solidMap.w || !Byond_ToString(&v[1], text, &len) || !parseColor(text, amb)) return num(0);
    light::init(v[0], amb);
    return num(1);
}

// AddLight(x, y, radius, "#color", intensity): a lamp in the middle of tile (x, y) (1-based), reaching radius tiles.
extern "C" BYOND_EXPORT CByondValue AddLight(u4c n, CByondValue v[]) {
    char text[16];
    u4c len = sizeof text;
    Rgb c;
    if (n < 5 || !Byond_ToString(&v[3], text, &len) || !parseColor(text, c)) return num(0);
    light::addLamp((numOf(v[0]) - 1) * kTilePx + kTilePx / 2.f, (numOf(v[1]) - 1) * kTilePx + kTilePx / 2.f,
                   numOf(v[2]) * kTilePx, c, numOf(v[4]));
    return num(1);
}

// LightStats(): what the lighting has cost so far, as text.
extern "C" BYOND_EXPORT CByondValue LightStats(u4c, CByondValue[]) {
    CByondValue ret = nullValue();
    ByondValue_SetStr(&ret, light::stats().c_str());
    return ret;
}

// FireBlow(mob, x, y): the mob blows air this tick from its centre toward world pixel (x, y), 1-based like pixlocs.
extern "C" BYOND_EXPORT CByondValue FireBlow(u4c n, CByondValue v[]) {
    CByondPixLoc pl;
    if (n < 3 || !Byond_BoundPixLoc(&v[0], 0, &pl) || pl.z == 0) return num(0);
    fire::blow(pl.x - 1, pl.y - 1, numOf(v[1]) - pl.x, numOf(v[2]) - pl.y);
    return num(1);
}

namespace {
std::vector<CByondValue> readList(const CByondValue& l) {
    u4c len = 0;
    Byond_ReadList(&l, nullptr, &len);
    std::vector<CByondValue> items(len);
    if (len) Byond_ReadList(&l, items.data(), &len);
    items.resize(len);
    return items;
}
std::string text(const CByondValue& v) {
    std::string s(4096, '\0');
    u4c len = u4c(s.size());
    if (!Byond_ToString(&v, s.data(), &len)) return "";
    s.resize(std::strlen(s.c_str()));
    return s;
}
}  // namespace

// BloodInit(pool_type, stain_type, drop_type, bullet_type, owner_map, part_names): after MazeBuild. owner_map is the
// body sprite's 1024 pixels (rows from the bottom), each 'a' + the index in part_names of the part drawn there, or '.'.
extern "C" BYOND_EXPORT CByondValue BloodInit(u4c n, CByondValue v[]) {
    if (n < 6 || !solidMap.w) return num(0);
    std::vector<std::string> parts;
    for (const CByondValue& p : readList(v[5])) parts.push_back(text(p));
    blood::init(v[0], v[1], v[2], v[3], text(v[4]), parts);
    return num(1);
}

// BloodAddBody(mob) / BloodRemoveBody(mob): a character that can bleed and carry blood.
// BloodAddBody(mob, burnable)
extern "C" BYOND_EXPORT CByondValue BloodAddBody(u4c n, CByondValue v[]) {
    if (n) blood::addBody(v[0], n > 1 && ByondValue_IsTrue(&v[1]));
    return num(1);
}
extern "C" BYOND_EXPORT CByondValue BloodRemoveBody(u4c n, CByondValue v[]) {
    if (n) blood::removeBody(v[0]);
    return num(1);
}

// BloodCut(attacker, target, x, y, reach): attacker slashes target at world pixel (x, y) if within reach px and the
// point is on the body. Returns the body part cut, or null if it missed.
extern "C" BYOND_EXPORT CByondValue BloodCut(u4c n, CByondValue v[]) {
    if (n < 5) return nullValue();
    std::string part = blood::cut(v[0], v[1], numOf(v[2]), numOf(v[3]), numOf(v[4]));
    return part.empty() ? nullValue() : str(part.c_str());
}

// BloodBlunt(attacker, target, x, y, reach): a blunt blow at world pixel (x, y). Returns list(part, sprite x, sprite y,
// angle) for DM to dent the limb, or null if it missed.
extern "C" BYOND_EXPORT CByondValue BloodBlunt(u4c n, CByondValue v[]) {
    std::string part;
    float hx, hy, angle;
    if (n < 5 || !blood::blunt(v[0], v[1], numOf(v[2]), numOf(v[3]), numOf(v[4]), part, hx, hy, angle)) return nullValue();
    CByondValue list = nullValue(), items[4] = {str(part.c_str()), num(hx), num(hy), num(angle)};
    if (!Byond_CreateList(&list) || !Byond_WriteList(&list, items, 4)) return nullValue();
    return list;
}

// BloodSetTransform(mob, a, b, c, d, e, f, dead): the mob's transform (BYOND's matrix a..f) and whether it is dead.
extern "C" BYOND_EXPORT CByondValue BloodSetTransform(u4c n, CByondValue v[]) {
    if (n < 8) return num(0);
    float m[6];
    for (int i = 0; i < 6; i++) m[i] = numOf(v[1 + i]);
    blood::setTransform(v[0], m, ByondValue_IsTrue(&v[7]));
    return num(1);
}

namespace {
std::vector<std::string> texts(const CByondValue& list) {
    std::vector<std::string> out;
    for (const CByondValue& v : readList(list)) out.push_back(text(v));
    return out;
}
}  // namespace

// BloodSever(mob, parts, piece_obj, force): cuts those parts off as a piece (see blood::sever). 1 if anything was cut.
extern "C" BYOND_EXPORT CByondValue BloodSever(u4c n, CByondValue v[]) {
    if (n < 4) return num(0);
    return num(blood::sever(v[0], texts(v[1]), v[2], numOf(v[3])) ? 1.f : 0.f);
}

// BloodCutLimb(mob, x0, y0, x1, y1, piece_obj): a slash along that line (world px, 1-based) cuts the limb it crosses.
// Returns list(part, sprite x, sprite y, angle) for DM to mask the limb, or null if nothing was cut.
extern "C" BYOND_EXPORT CByondValue BloodCutLimb(u4c n, CByondValue v[]) {
    if (n < 6) return nullValue();
    float hx, hy, angle;
    std::string part = blood::cutLimb(v[0], numOf(v[1]), numOf(v[2]), numOf(v[3]), numOf(v[4]), v[5], hx, hy, angle);
    if (part.empty()) return nullValue();
    CByondValue list = nullValue(), items[4] = {str(part.c_str()), num(hx), num(hy), num(angle)};
    if (!Byond_CreateList(&list) || !Byond_WriteList(&list, items, 4)) return nullValue();
    return list;
}

// BloodSlice(mob, x0, y0, x1, y1, piece_obj, force, pierce): a slice clean through the body (or a piece) along that
// line. Returns list(sprite x, sprite y, angle, split parts, whole parts) for DM to mask the split limbs and move the
// whole ones into the piece, or null if it missed (or Infinity stopped it, unless pierce).
extern "C" BYOND_EXPORT CByondValue BloodSlice(u4c n, CByondValue v[]) {
    if (n < 6) return nullValue();
    float hx, hy, angle;
    std::vector<std::string> split, whole;
    if (!blood::slice(v[0], numOf(v[1]), numOf(v[2]), numOf(v[3]), numOf(v[4]), v[5], n > 6 ? numOf(v[6]) : 0.4f,
                      n > 7 && ByondValue_IsTrue(&v[7]), hx, hy, angle, split, whole))
        return nullValue();
    auto toList = [](const std::vector<std::string>& names) {
        CByondValue l = nullValue();
        Byond_CreateList(&l);
        std::vector<CByondValue> items;
        for (const std::string& s : names) items.push_back(str(s.c_str()));
        if (!items.empty()) Byond_WriteList(&l, items.data(), u4c(items.size()));
        return l;
    };
    CByondValue list = nullValue(), items[5] = {num(hx), num(hy), num(angle), toList(split), toList(whole)};
    if (!Byond_CreateList(&list) || !Byond_WriteList(&list, items, 5)) return nullValue();
    return list;
}

// BloodDestroy(mob, parts): blows those parts apart (see blood::destroy).
extern "C" BYOND_EXPORT CByondValue BloodDestroy(u4c n, CByondValue v[]) {
    if (n < 2) return num(0);
    return num(blood::destroy(v[0], texts(v[1])) ? 1.f : 0.f);
}

// BloodBurst(mob, count): count parcels of blood sprayed all round from the torso.
extern "C" BYOND_EXPORT CByondValue BloodBurst(u4c n, CByondValue v[]) {
    if (n >= 2) blood::burst(v[0], int(numOf(v[1])));
    return num(1);
}

// BloodClear(): removes all blood, the gore and the blood room's droplets (which refill).
extern "C" BYOND_EXPORT CByondValue BloodClear(u4c, CByondValue[]) {
    blood::clearAll();
    particles::clearKind(particles::Blood);
    return num(1);
}

// BloodVolume(mob): ml of blood left in the body.
extern "C" BYOND_EXPORT CByondValue BloodVolume(u4c n, CByondValue v[]) { return num(n ? blood::volume(v[0]) : 0); }

// BulletFire(shooter, x, y): a bullet from the shooter's centre toward world pixel (x, y).
extern "C" BYOND_EXPORT CByondValue BulletFire(u4c n, CByondValue v[]) {
    if (n >= 3) blood::fire(v[0], numOf(v[1]), numOf(v[2]));
    return num(1);
}

// BloodStats(): the blood ledger and the time per section.
extern "C" BYOND_EXPORT CByondValue BloodStats(u4c, CByondValue[]) {
    CByondValue ret = nullValue();
    ByondValue_SetStr(&ret, blood::stats().c_str());
    return ret;
}

// FireStats(): flames, and how many are caught on bodies.
extern "C" BYOND_EXPORT CByondValue FireStats(u4c, CByondValue[]) {
    char buf[400];
    std::snprintf(buf, sizeof buf, "%d flames (%d settled) drawn as %d objects, %d caught on bodies; %s", fire::count(), fire::settledCount(), fire::drawnCount(),
                  fire::stuckCount(), fire::profile().c_str());
    CByondValue ret = nullValue();
    ByondValue_SetStr(&ret, buf);
    return ret;
}

// VaporStats(): tiles showing steam.
extern "C" BYOND_EXPORT CByondValue VaporStats(u4c, CByondValue[]) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%d tiles steaming", vapor::count());
    CByondValue ret = nullValue();
    ByondValue_SetStr(&ret, buf);
    return ret;
}

// FireIgnite(x, y): a flame burning at world px (x, y), 1-based. FireCap(n): most flames at once.
extern "C" BYOND_EXPORT CByondValue FireIgnite(u4c n, CByondValue v[]) {
    if (n >= 2) fire::ignite(numOf(v[0]) - 1, numOf(v[1]) - 1);
    return num(1);
}
extern "C" BYOND_EXPORT CByondValue FireCap(u4c n, CByondValue v[]) {
    if (n) fire::setCap(int(numOf(v[0])));
    return num(1);
}

// PowersInit(light_type, core_type); PowerCast(mob, kind, aim_x, aim_y); PowerInfinity(mob, on).
extern "C" BYOND_EXPORT CByondValue PowersInit(u4c n, CByondValue v[]) {
    if (n >= 2) powers::init(v[0], v[1]);
    return num(1);
}
extern "C" BYOND_EXPORT CByondValue PowerCast(u4c n, CByondValue v[]) {
    if (n < 4) return num(0);
    float fx = n >= 6 ? numOf(v[4]) : -1, fy = n >= 6 ? numOf(v[5]) : -1;
    return num(powers::cast(v[0], int(numOf(v[1])), numOf(v[2]), numOf(v[3]), fx, fy) ? 1.f : 0.f);
}
extern "C" BYOND_EXPORT CByondValue PowerInfinity(u4c n, CByondValue v[]) {
    if (n >= 2) powers::infinityOn(v[0], ByondValue_IsTrue(&v[1]));
    return num(1);
}

// FireMerge(on): whether crowded fire is drawn as patches.
extern "C" BYOND_EXPORT CByondValue FireMerge(u4c n, CByondValue v[]) {
    if (n) fire::setMerge(ByondValue_IsTrue(&v[0]));
    return num(1);
}

// FireClear(): puts every fire out.
extern "C" BYOND_EXPORT CByondValue FireClear(u4c, CByondValue[]) {
    fire::clear();
    return nullValue();
}

// LiquidClear(): removes all water of every kind (the reservoir rooms refill).
extern "C" BYOND_EXPORT CByondValue LiquidClear(u4c, CByondValue[]) {
    particles::clear();
    pipes::clear();
    return nullValue();
}

// LiquidStats(): droplet count, turf water on the floor and still in sources.
extern "C" BYOND_EXPORT CByondValue LiquidStats(u4c, CByondValue[]) {
    char buf[200];
    std::snprintf(buf, sizeof buf,
                  "water droplets %d, blood droplets %d, energy %d/%d/%d (red/blue/purple); turf water %.1f on the floor, "
                  "%.1f in %d sources",
                  particles::count(particles::Water), particles::count(particles::Blood), particles::count(particles::EnergyRed),
                  particles::count(particles::EnergyBlue), particles::count(particles::EnergyPurple), pipes::volume(),
                  pipes::reserve(), pipes::sourceCount());
    CByondValue ret = nullValue();
    ByondValue_SetStr(&ret, buf);
    return ret;
}

// PowerRelease(mob): the key held for Divine Flame is let go.
extern "C" BYOND_EXPORT CByondValue PowerRelease(u4c n, CByondValue v[]) {
    if (n >= 1) powers::release(v[0]);
    return num(1);
}

// TimeStop(on): the Sandevistan's stopped time. While on, LiquidStep steps only sight, light and the bullets fired
// during the stop (which fly a moment, then hang); everything else waits. DM keeps frozen mobs from acting.
extern "C" BYOND_EXPORT CByondValue TimeStop(u4c n, CByondValue v[]) {
    if (n) timeStopped = ByondValue_IsTrue(&v[0]);
    return num(timeStopped ? 1.f : 0.f);
}

// PowerCount(): how many orbs are out (charging, flying or holding).
extern "C" BYOND_EXPORT CByondValue PowerCount(u4c, CByondValue[]) { return num(float(powers::count())); }

// --- Ragdolls (ragdoll.cpp) ---
// RagdollStart(mob, limbs, vx, vy, tip, walk): the body becomes a ragdoll (see ragdoll::start).
extern "C" BYOND_EXPORT CByondValue RagdollStart(u4c n, CByondValue v[]) {
    if (n < 2) return num(0);
    ragdoll::start(v[0], v[1], n > 2 ? numOf(v[2]) : 0, n > 3 ? numOf(v[3]) : 0, n > 4 ? numOf(v[4]) : 0, n > 5 ? numOf(v[5]) : 0);
    return num(1);
}
// RagdollStop(mob): back to its normal animation (DM resets the limbs' transforms).
extern "C" BYOND_EXPORT CByondValue RagdollStop(u4c n, CByondValue v[]) {
    if (n) ragdoll::stop(v[0]);
    return num(1);
}
// RagdollMode(mob, mode, strength, ticks): 0 limp, 1 downed, 2 dying (for ticks), 3 getting up.
extern "C" BYOND_EXPORT CByondValue RagdollMode(u4c n, CByondValue v[]) {
    if (n >= 2) ragdoll::setMode(v[0], int(numOf(v[1])), n > 2 ? numOf(v[2]) : 0, n > 3 ? int(numOf(v[3])) : 0);
    return num(1);
}
// RagdollPush(mob, vx, vy): a shove, px/s (vy: up off the floor).
extern "C" BYOND_EXPORT CByondValue RagdollPush(u4c n, CByondValue v[]) {
    if (n >= 3) ragdoll::push(v[0], numOf(v[1]), numOf(v[2]));
    return num(1);
}
// RagdollCrawl(mob, dir): -1 west, 1 east, 0 still.
extern "C" BYOND_EXPORT CByondValue RagdollCrawl(u4c n, CByondValue v[]) {
    if (n >= 2) ragdoll::setCrawl(v[0], int(numOf(v[1])));
    return num(1);
}
// RagdollSync(mob, limbs): after parts are cut off, which are left.
extern "C" BYOND_EXPORT CByondValue RagdollSync(u4c n, CByondValue v[]) {
    if (n >= 2) ragdoll::sync(v[0], v[1]);
    return num(1);
}
// RagdollState(mob): list(lean in degrees, pelvis height px, asleep), or null if it is not a ragdoll.
extern "C" BYOND_EXPORT CByondValue RagdollState(u4c n, CByondValue v[]) {
    float lean, height;
    bool asleep;
    if (!n || !ragdoll::state(v[0], lean, height, asleep)) return nullValue();
    CByondValue list = nullValue(), items[3] = {num(lean), num(height), num(asleep ? 1.f : 0.f)};
    if (!Byond_CreateList(&list) || !Byond_WriteList(&list, items, 3)) return nullValue();
    return list;
}
// RagdollCount(): how many bodies are ragdolls.
extern "C" BYOND_EXPORT CByondValue RagdollCount(u4c, CByondValue[]) { return num(float(ragdoll::count())); }
