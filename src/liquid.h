// The two water simulations and what they share: the player colliders that push water.
#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "byond.h"

namespace sim {

// A player as the water sees it: a circle in world pixels at the centre of the mob's bounding box.
struct Collider {
    float x = 0, y = 0;    // centre, world pixels (0,0 = bottom-left corner of tile 1,1)
    float vx = 0, vy = 0;  // pixels per tick this step
    u4c id = 0;            // the mob's reference id, stable while it exists
    float view = 7;        // tiles the player sees each side of their own (client.view: Divine Flame widens it)
};
constexpr float kPlayerRadiusPx = 12;  // the placeholder sprite's circle

// Colours as 0-255 channels, parsed from "#rrggbb".
struct Rgb {
    int r, g, b;
};
bool parseColor(const char* text, Rgb& out);

// Particle liquids: many /obj droplets, moved by double density relaxation. Two kinds share one simulation, so they
// push on each other and mix.
namespace particles {
// Water and blood are liquids; the energy kinds are the Limitless powers' glowing fluid (red, blue, purple): bright,
// additive, short-lived (each droplet fades out after its life), never boiled.
enum Kind : uint8_t { Water = 0, Blood = 1, EnergyRed = 2, EnergyBlue = 3, EnergyPurple = 4, KindCount };
inline bool isEnergy(int k) { return k >= EnergyRed; }
// The /obj type of each kind's droplets, and of bubbles.
void init(const CByondValue& waterType, const CByondValue& bloodType, const CByondValue& bubbleType, const CByondValue& energyType);
void bubbleAt(float x, float y, Rgb color);  // a bubble rises and pops at world px (x, y), from a reused ring of objects
int pour(Kind kind, float x, float y, int count);  // returns how many were added (the cap may refuse some)
// A rectangle of tiles (0-based, inclusive) kept full of `kind`: each tick it is topped up to perTile droplets a tile.
void addReservoir(Kind kind, int x1, int y1, int x2, int y2, int perTile);
// Steps the droplets. drag receives each player's drag, 0..1: from sticky water clinging to them, and from blood
// they wade through.
void step(const std::vector<Collider>& players, std::vector<float>& drag);
void clear();  // removes every droplet; reservoirs refill
void clearKind(Kind kind);  // removes every droplet of one kind
int count(Kind kind);
void setColor(Kind kind, Rgb color);
void setShowCollisions(bool on);  // droplets flash for a moment when they hit a wall or a player
void setSticky(bool on);          // water clings to players (Clavet's stickiness) and slows them down
int bloodNear(float x, float y, float r);  // blood droplets within r px of world pixel (x, y), as of the last step
// An energy droplet at world px (x, y) moving (vx, vy) px a tick, living `life` ticks. False if it could not be made.
bool spawnEnergy(Kind kind, float x, float y, float vx, float vy, int life);
// Removes every droplet (any kind) within r px of (x, y): what the erasing sphere passes through. Returns how many.
int erase(float x, float y, float r);
}  // namespace particles

// Force fields (forces.cpp): attract (a vortex), repel and stasis circles that every particle simulation obeys.
namespace forces {
enum Type : uint8_t { Attract, Repel, Stasis, Core };
// A field at world px (x, y): radius px, strength px a tick^2 at its middle, for ttl ticks (-1: until removed).
int add(Type type, float x, float y, float radius, float strength, int ttl, u4c owner);
void move(int id, float x, float y);
void set(int id, float radius, float strength);
void remove(int id);
bool any();
// The fields' pull at (x, y), px a tick^2, into (ax, ay); true if a stasis field holds that point still.
bool sample(float x, float y, float& ax, float& ay);
// A Core field (an orb's ball) moving carries what is inside its core along: the px it moved this tick, into (dx, dy).
bool carry(float x, float y, float& dx, float& dy);
void step();  // counts down the fields' lives
}  // namespace forces

// Turf water: a depth per tile, moved by the virtual-pipes shallow-water model.
namespace pipes {
void init(const CByondValue& overlayType);
// A source on tile (x, y) holding `volume` tiles^3 of water, which it lets out at a fixed rate and then dries up.
// sourceObj is the /obj that shows it; it is told set_fill(fraction left) and, when empty, dry_up().
void addSource(int x, int y, float volume, const CByondValue& sourceObj);
void step(const std::vector<Collider>& players);
void clear();
void setColor(Rgb color);
float volume();     // water on the floor
float reserve();    // water still in the sources
int sourceCount();
}  // namespace pipes

// The drill: breaks wall blocks. The first hit on a wall tile turns it into floor plus one dense /obj per block left,
// which stays put until drilled; a tile with no blocks left is open to turf water too.
namespace dig {
void init(const CByondValue& floorType, const CByondValue& blockType);
// Breaks the blocks within radius px of world pixel (x, y). Returns how many broke.
int drill(float x, float y, float radius);
// The first solid point on the ray from (x0, y0) toward (x1, y1), within range px.
bool firstSolid(float x0, float y0, float x1, float y1, float range, float& hx, float& hy);
}  // namespace dig

// Field of view, computed per player on the wall-block grid and shown with per-player darkness images.
namespace fov {
void step(const std::vector<Collider>& players, const std::vector<CByondValue>& mobs);
void mapChanged();  // the walls changed: everyone's sight is recomputed next step
}  // namespace fov

// The NO. screen's BYOND logos: bouncing circles, and the character a solid shape they bounce off.
namespace nophys {
void configure(const std::vector<float>& params, const std::string& silhouette);
void start(u4c id, float time, const std::vector<CByondValue>& logos, const std::vector<std::pair<float, float>>& at);
void stop(u4c id);
void stepAll(float time);
bool active();
}  // namespace nophys

// The flamethrower's fire particles (fire.cpp): fired from a player, they fly, stop, burn and go out after 10 s.
namespace fire {
void init(const CByondValue& flameType, const CByondValue& lightType);
// Fires this tick's particles from world pixel (cx, cy), the player's centre, toward direction (dx, dy).
void emit(float cx, float cy, float dx, float dy, u4c owner);  // owner: uidOf the mob firing (its own fire spares it)
void ignite(float x, float y, u4c owner = 0);  // a flame burning on the floor at world px (x, y); its owner is spared
void burst(float x, float y, int n, float speed, u4c owner);  // n flames flung out all round from (x, y)
void fling(float x, float y, float vx, float vy, u4c owner);  // one flame, flying at (vx, vy) px a tick
int eraseAt(float x, float y, float r);  // puts out the flames within r px of (x, y)
void setCap(int cap);           // most flames at once (900)
// Blows air this tick from world pixel (cx, cy) toward direction (dx, dy): fire in the cone drifts, leans and dims.
void blow(float cx, float cy, float dx, float dy);
// How much burning fire touches world pixel (x, y): the summed heat (0..1 each) of landed flames within 14 px, as of
// the last step. Liquids use it to boil.
float heatAt(float x, float y);
// Also tells each player's mob when it steps into burning fire or out of it: fire_contact(1, flames) / (0, 0).
void step(const std::vector<Collider>& players, const std::vector<CByondValue>& mobs);
int count();
int stuckCount();  // flames caught on bodies
int drawnCount();
int settledCount();  // landed and still: skipping motion  // objects drawing fire last step (lone flames and blazes)
void setMerge(bool on);  // draw crowded cells as one patch (default on)
std::string profile();   // writes and proc calls a tick, and time in the step
void clear();
}  // namespace fire

// Vapour (vapor.cpp): steam over boiling liquid. Each boil event adds to its tile's steam, which fades; a steaming
// tile shows a pre-generated steam animation whose alpha, size and colour follow it. The blower thins it.
namespace vapor {
void init(const CByondValue& steamType);
void spawn(float x, float y, Rgb color, float strength);  // boiling here gave off this much (0..1 a droplet)
void blow(float cx, float cy, float dx, float dy);         // this tick's wind, as fire::blow
void step();
int count();  // tiles showing steam
}  // namespace vapor

// Blood (blood.cpp): wounds on bodies, blood running down them, drops through the air, stains, pools and footprints
// on the floor; plus the bullets and cuts that make the wounds.
namespace blood {
// pool/stain/drop/bullet: the /obj types; ownerMap: 1024 chars, rows from the bottom, 'a' + part index or '.'.
void init(const CByondValue& pool, const CByondValue& stain, const CByondValue& drop, const CByondValue& bullet,
          const std::string& ownerMap, const std::vector<std::string>& parts);
void addBody(const CByondValue& mob, bool burnable);  // burnable: fire chars its skin
void removeBody(const CByondValue& mob);
// attacker cuts target at world pixel (mx, my), 1-based, if within reach px and the mouse is on the body.
// Returns the body part cut, or "" if it missed.
std::string cut(const CByondValue& attacker, const CByondValue& target, float mx, float my, float reach);
void fire(const CByondValue& shooter, float tx, float ty);  // a bullet toward world pixel (tx, ty), 1-based
// A blunt blow at world pixel (mx, my): a bruise and maybe a laceration. Gives the part hit, the sprite pixel and the
// blow's angle (degrees anticlockwise), for DM to dent the limb.
bool blunt(const CByondValue& attacker, const CByondValue& target, float mx, float my, float reach, std::string& part,
           float& hx, float& hy, float& angle);
void setTransform(const CByondValue& mob, const float m[6], bool dead);
// Dismemberment, in three independent parts:
// sever: the cells of `parts` leave the body as a piece of their own (pieceObj, which DM gives their limbs to): it is
// thrown (force 0: drops; 1: a blast), falls, bounces and spins, and bleeds; the stump and the cut end open as
// arterial wounds.
bool sever(const CByondValue& mob, const std::vector<std::string>& parts, const CByondValue& pieceObj, float force);
// destroy: the cells of `parts` are blown apart: a dense spray all round and gore on the floor; the stump bleeds.
bool destroy(const CByondValue& mob, const std::vector<std::string>& parts);
// cutLimb: a slash from world px (x0, y0) to (x1, y1) cuts the first arm or leg it crosses (at most twice a limb) along
// the slash: what is past the line, away from the body, and what hangs below it fall as a piece (pieceObj). Returns the
// part cut ("" if none) and where (sprite px hx, hy) and which way the cut-off side lies (angle, degrees, y up).
std::string cutLimb(const CByondValue& mob, float x0, float y0, float x1, float y1, const CByondValue& pieceObj,
                    float& hx, float& hy, float& angle);
// burst: n parcels of blood sprayed all round from the torso.
void burst(const CByondValue& mob, int n);
// The bodies (living, dead and severed pieces) whose middle is within r px of world px (x, y).
struct Near {
    CByondValue mob;
    float dist, cx, cy;  // distance to the middle, and the middle (world px)
    bool piece, dead;
    u4c id;
};
std::vector<Near> bodiesNear(float x, float y, float r);
// The erasing sphere: removes every body pixel within r px of world px (x, y) from each body there (except `exclude`),
// opening its edges as wounds, and tells each body (DM: erased) where to mask, what is left hanging (to drop off) and
// how much of its head and chest is left.
void eraseDisc(float x, float y, float r, u4c exclude);  // the mob's transform a..f; dead: no heartbeat
float volume(const CByondValue& mob);  // ml of blood left in the body
void setShield(const CByondValue& mob, bool on);
// A clean slice through a body or piece along a line, world px (see blood.cpp).
bool slice(const CByondValue& mob, float x0, float y0, float x1, float y1, const CByondValue& pieceObj, float force,
           bool pierce, float& hx, float& hy, float& angle, std::vector<std::string>& split, std::vector<std::string>& whole);  // Infinity: no cuts, blows, bullet wounds or erasing reach it
// Removes all blood: drops, stains, pools and what is on bodies (wounds, bruises and burns stay; wounds keep bleeding).
void clearAll();
// Fire on bodies (fire.cpp): the burnable body (not a player) whose sprite has a pixel at world px (x, y), if any;
// where that pixel is now (it moves, swings and falls with the body); and charring the part it belongs to.
bool catchFire(float x, float y, u4c exclude, u4c& body, int& cell);  // any body but `exclude` (the flame's owner)
bool cellWorld(u4c body, int cell, float& x, float& y);
void scorch(u4c body, int cell, float amount);
void step();
void stepFrozen();  // a tick of stopped time: only bullets fired during the stop fly, briefly, then hang
std::string stats();
// A ragdoll (ragdoll.cpp) poses each body part on its own: `pose` maps the part's sprite px at rest to where it is
// drawn now (x' = p0 x + p1 y + p2, y' = p3 x + p4 y + p5), before the mob's own transform. Blood then runs downhill
// on each part and hit tests find each part where it is drawn. clearPose: back to the one transform.
void setPose(u4c id, int part, const float p[6]);
void clearPose(u4c id);
}  // namespace blood

// Ragdolls (ragdoll.cpp): bodies that fall over, are thrown about, writhe, crawl and get up, in their sprite's plane.
namespace ragdoll {
void init(const std::vector<std::string>& bloodParts);  // the blood grid's part names, in its order
// mob's limbs: its assoc list of part name -> /obj/limb. vx, vy: a push (px/s); tip: which way it starts to fall
// (-1 east .. 1 west); walk: the right leg's swing at the moment (degrees clockwise), 0 standing.
void start(const CByondValue& mob, const CByondValue& limbs, float vx, float vy, float tip, float walk);
void stop(const CByondValue& mob);
bool active(const CByondValue& mob);
// mode: 0 limp, 1 downed (its muscles act, at strength 0..1), 2 dying (writhes for `ticks`, then limp), 3 getting up.
void setMode(const CByondValue& mob, int mode, float strength, int ticks);
void push(const CByondValue& mob, float vx, float vy);  // a shove to the whole body, px/s (vy: up off the floor)
// A blow at a body pixel (sx, sy, sprite px at rest) along (dx, dy) of `force`; wound: a hand goes to hold it.
void hit(u4c id, float sx, float sy, float dx, float dy, float force, bool wound);
void setCrawl(const CByondValue& mob, int dir);           // -1 west, 1 east, 0 still
void sync(const CByondValue& mob, const CByondValue& limbs);  // after parts are lost
bool state(const CByondValue& mob, float& leanDeg, float& height, bool& asleep);
void step();
int count();
}  // namespace ragdoll

// The Limitless powers (powers.cpp): orbs built from the other systems (force fields, energy fluid, fire, the drill,
// blood). Kinds: 1 Red, 2 Blue, 3 Hollow Purple, 5 Purple Explosion; Infinity is a stasis field on the caster.
namespace powers {
void init(const CByondValue& lightType, const CByondValue& coreType);
// aim: world px, 1-based; from (fromX, fromY) if given (Dismantle: the line the caster drew, from there to the aim)
bool cast(const CByondValue& caster, int kind, float aimX, float aimY, float fromX = -1, float fromY = -1);
void infinityOn(const CByondValue& caster, bool on);
void release(const CByondValue& caster);  // Divine Flame's key let go: it looses once drawn
void step(const std::vector<Collider>& players, const std::vector<CByondValue>& mobs);
int count();
}  // namespace powers

// Lighting (light.cpp): lamps whose light walls block, drawn as a smooth per-corner light map that is multiplied
// onto the scene. Written to BYOND only where it changes.
namespace light {
void init(const CByondValue& tileType, Rgb ambient);
void addLamp(float x, float y, float radius, Rgb color, float intensity);  // world px
void mapChanged(float x, float y);  // a wall block broke at world px (x, y): lamps that reach it are recomputed
void step();
std::string stats();
}  // namespace light

// The wave pool: a rectangle of tiles drawn as one water image with BYOND's ripple and wave filters. This side decides
// where, when, how strong and how fast each ripple is from the players' motion; DM applies the filters.
namespace waves {
// controller: the /obj whose ripple(slot, x, y, size, radius, time) proc restarts ripple filter `slot` (1..20) at x, y
// (pixels from the pool's centre), spreading to radius over time deciseconds. Its filters use repeat = 8 px.
// The rectangle is 0-based tiles, inclusive.
void init(const CByondValue& controller, int x1, int y1, int x2, int y2);
void step(const std::vector<Collider>& players);
}  // namespace waves

}  // namespace sim
