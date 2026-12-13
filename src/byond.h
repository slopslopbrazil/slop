// Small helpers over byondapi shared by the simulations: values, cached var names and the solid-tile map.
#pragma once
#include <cstdint>
#include <vector>

#include "byondapi.h"

namespace sim {

inline CByondValue num(float f) {
    CByondValue v;
    ByondValue_Clear(&v);
    ByondValue_SetNum(&v, f);
    return v;
}
inline CByondValue nullValue() {
    CByondValue v;
    ByondValue_Clear(&v);
    return v;
}
inline CByondValue str(const char* text) {
    CByondValue v = nullValue();
    ByondValue_SetStr(&v, text);
    return v;
}
inline float numOf(const CByondValue& v, float fallback = 0) { return ByondValue_IsNum(&v) ? ByondValue_GetNum(&v) : fallback; }

// The turf at 0-based tile (x, y) on z 1. Turfs are not refcounted, so the value need not be released.
inline CByondValue turfAt(int x, int y) {
    CByondXYZ xyz{s2c(x + 1), s2c(y + 1), 1, 0};
    CByondValue t = nullValue();
    Byond_LocateXYZ(&xyz, &t);
    return t;
}

// Var names looked up once: writes by string id skip a string-tree search on every call.
struct Vars {
    u4c loc, pixel_x, pixel_y, step_x, step_y, alpha, color, density, water_drag, icon_state, glide_size;
    void init() {
        loc = Byond_AddGetStrId("loc");
        pixel_x = Byond_AddGetStrId("pixel_x");
        pixel_y = Byond_AddGetStrId("pixel_y");
        alpha = Byond_AddGetStrId("alpha");
        density = Byond_AddGetStrId("density");
        step_x = Byond_AddGetStrId("step_x");
        icon_state = Byond_AddGetStrId("icon_state");
        glide_size = Byond_AddGetStrId("glide_size");
        step_y = Byond_AddGetStrId("step_y");
        color = Byond_AddGetStrId("color");
        water_drag = Byond_AddGetStrId("water_drag");
    }
};
extern Vars vars;

constexpr int kTilePx = 32;  // world.icon_size
constexpr int kCellPx = 8;   // a wall tile is a 4x4 grid of 8x8-pixel blocks, which the drill breaks one by one
constexpr int kCellsPerTile = kTilePx / kCellPx;

// Walls at block resolution, 0-based; anything off the map counts as wall.
struct SolidMap {
    int w = 0, h = 0;                // tiles
    std::vector<uint8_t> cells;      // (w * 4) x (h * 4) blocks, 1 = solid
    std::vector<uint8_t> blocks;     // per tile: how many of its 16 blocks are still solid
    // A tile with any block left is a wall to turf water and to pouring.
    bool wall(int x, int y) const { return x < 0 || y < 0 || x >= w || y >= h || blocks[size_t(y) * w + x]; }
    bool full(int x, int y) const { return x < 0 || y < 0 || x >= w || y >= h || blocks[size_t(y) * w + x] == kCellsPerTile * kCellsPerTile; }
    bool cell(int cx, int cy) const {
        return cx < 0 || cy < 0 || cx >= w * kCellsPerTile || cy >= h * kCellsPerTile || cells[size_t(cy) * w * kCellsPerTile + cx];
    }
    // Fills cells and blocks from a tile map (1 = wall).
    void fromTiles(int tw, int th, const std::vector<uint8_t>& tiles) {
        w = tw, h = th;
        const int cw = w * kCellsPerTile;
        cells.assign(size_t(cw) * h * kCellsPerTile, 0);
        blocks.assign(size_t(w) * h, 0);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                if (!tiles[size_t(y) * w + x]) continue;
                blocks[size_t(y) * w + x] = kCellsPerTile * kCellsPerTile;
                for (int j = 0; j < kCellsPerTile; j++)
                    for (int i = 0; i < kCellsPerTile; i++)
                        cells[size_t(y * kCellsPerTile + j) * cw + x * kCellsPerTile + i] = 1;
            }
    }
};
extern SolidMap solidMap;

// A value's unique key: its type with its ref (ByondValue_GetRef alone is only an index within its type, and the first
// of a type's is 0), so 0 can mean "none".
inline u4c uidOf(const CByondValue& v) { return (u4c(ByondValue_Type(&v)) << 24) | (ByondValue_GetRef(&v) & 0xffffff); }

// What players can see: each player's 15x15-tile view round them, in world px, set by LiquidStep every tick. What is
// outside all of them (and their margin) need not be drawn, and liquid there need not be simulated: nobody is watching.
struct ViewRect {
    float x0, y0, x1, y1;
};
extern std::vector<ViewRect> viewRects;
inline bool watched(float x, float y, float margin = 48) {
    for (const ViewRect& r : viewRects)
        if (x >= r.x0 - margin && x <= r.x1 + margin && y >= r.y0 - margin && y <= r.y1 + margin) return true;
    return false;
}

}  // namespace sim
