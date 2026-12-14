// Maze generation by randomized depth-first search (recursive backtracker), as Rosetta Code's "Maze generation" task
// describes it: start at a random cell, mark it visited, and for each unvisited neighbour, taken in random order,
// remove the wall between the two cells and continue from that neighbour. Here the recursion is an explicit stack.
//
// Layout: cells are 2x2 tiles of floor separated by 1-tile walls, so corridors are 2 tiles wide (room for water to
// flow) and the map is 3 * cells + 1 tiles across. An open room is cut round the centre for the player to start in.
#include <algorithm>
#include <random>

#include "byond.h"

namespace sim {

std::vector<uint8_t> mazeTiles;  // the maze as MazeBuild made it, for FieldBuild to extend

// Fills `wall` (w*h, row-major, 0-based) with the maze. Returns false if the map is too small for one cell.
struct Rect {
    int x1, y1, x2, y2;  // 0-based tiles, inclusive
};

static bool carveMaze(int w, int h, uint32_t seed, int roomRadius, const std::vector<Rect>& rooms, std::vector<uint8_t>& wall) {
    const int cw = (w - 1) / 3, ch = (h - 1) / 3;
    if (cw < 1 || ch < 1) return false;
    wall.assign(size_t(w) * h, 1);
    auto open = [&](int x, int y) {
        if (x > 0 && y > 0 && x < w - 1 && y < h - 1) wall[size_t(y) * w + x] = 0;
    };
    // Cell (cx, cy) covers tiles 1+3cx .. 2+3cx and 1+3cy .. 2+3cy.
    auto openCell = [&](int cx, int cy) {
        for (int dy = 1; dy <= 2; dy++)
            for (int dx = 1; dx <= 2; dx++) open(3 * cx + dx, 3 * cy + dy);
    };
    std::mt19937 rng(seed);
    std::vector<uint8_t> visited(size_t(cw) * ch, 0);
    std::vector<std::pair<int, int>> stack;
    int sx = int(rng() % cw), sy = int(rng() % ch);
    visited[size_t(sy) * cw + sx] = 1;
    openCell(sx, sy);
    stack.push_back({sx, sy});
    const int dirs[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    while (!stack.empty()) {
        auto [cx, cy] = stack.back();
        int order[4] = {0, 1, 2, 3};
        std::shuffle(order, order + 4, rng);
        bool moved = false;
        for (int k : order) {
            int nx = cx + dirs[k][0], ny = cy + dirs[k][1];
            if (nx < 0 || ny < 0 || nx >= cw || ny >= ch || visited[size_t(ny) * cw + nx]) continue;
            visited[size_t(ny) * cw + nx] = 1;
            openCell(nx, ny);
            // The wall between two cells is the 2-tile strip on their shared side.
            if (dirs[k][0]) {
                int wx = 3 * std::max(cx, nx);
                open(wx, 3 * cy + 1), open(wx, 3 * cy + 2);
            } else {
                int wy = 3 * std::max(cy, ny);
                open(3 * cx + 1, wy), open(3 * cx + 2, wy);
            }
            stack.push_back({nx, ny});
            moved = true;
            break;
        }
        if (!moved) stack.pop_back();  // dead end: backtrack
    }
    const int mx = w / 2, my = h / 2;
    for (int y = my - roomRadius; y <= my + roomRadius; y++)
        for (int x = mx - roomRadius; x <= mx + roomRadius; x++) open(x, y);
    for (const Rect& r : rooms)
        for (int y = r.y1; y <= r.y2; y++)
            for (int x = r.x1; x <= r.x2; x++) open(x, y);
    return true;
}

}  // namespace sim

using namespace sim;

// call_ext(LIB, "byond:MazeBuild")(wall_type, maxx, maxy, seed, room_radius, [x1, y1, x2, y2]...): turns every wall
// tile of a new maze into wall_type and records the solid map the water simulations use. Each trailing group of four
// numbers is an extra room to cut out (1-based tiles, inclusive). Returns the number of walls placed.
extern "C" BYOND_EXPORT CByondValue MazeBuild(u4c n, CByondValue v[]) {
    if (n < 5) {
        Byond_CRASH("MazeBuild(wall_type, maxx, maxy, seed, room_radius)");
        return nullValue();
    }
    const int w = int(numOf(v[1])), h = int(numOf(v[2]));
    std::vector<Rect> rooms;
    for (u4c i = 5; i + 3 < n; i += 4)
        rooms.push_back({int(numOf(v[i])) - 1, int(numOf(v[i + 1])) - 1, int(numOf(v[i + 2])) - 1, int(numOf(v[i + 3])) - 1});
    std::vector<uint8_t> wall;
    if (!carveMaze(w, h, uint32_t(numOf(v[3])), int(numOf(v[4])), rooms, wall)) {
        Byond_CRASH("MazeBuild: the map is too small for a maze");
        return nullValue();
    }
    int placed = 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            if (!wall[size_t(y) * w + x]) continue;
            CByondValue t = turfAt(x, y), made = nullValue();
            if (Byond_New(&v[0], &t, 1, &made)) placed++;  // new wall_type(turf) replaces the turf
        }
    solidMap.fromTiles(w, h, wall);
    mazeTiles = wall;
    return num(float(placed));
}

// call_ext(LIB, "byond:FieldBuild")(grass_type, wall_type, field_width, [y1, y2]...): after MazeBuild, an open field
// field_width tiles wide east of the maze: grass inside, a wall round its outer edges, and the maze's east wall opened
// at each [y1, y2] (1-based rows) to let players through. The solid map grows to cover it.
extern "C" BYOND_EXPORT CByondValue FieldBuild(u4c n, CByondValue v[]) {
    if (n < 3 || mazeTiles.empty()) return num(0);
    const int mw = solidMap.w, h = solidMap.h, fw = int(numOf(v[2])), w = mw + fw;
    std::vector<uint8_t> tiles(size_t(w) * h, 0);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < mw; x++) tiles[size_t(y) * w + x] = mazeTiles[size_t(y) * mw + x];
    for (u4c i = 3; i + 1 < n; i += 2)
        for (int y = int(numOf(v[i])) - 1; y <= int(numOf(v[i + 1])) - 1; y++)
            if (y > 0 && y < h - 1) {
                tiles[size_t(y) * w + mw - 1] = 0;
                CByondValue t = turfAt(mw - 1, y), made = nullValue();
                Byond_New(&v[0], &t, 1, &made);  // the opening is grass
            }
    int placed = 0;
    for (int y = 0; y < h; y++)
        for (int x = mw; x < w; x++) {
            bool edge = y == 0 || y == h - 1 || x == w - 1;
            tiles[size_t(y) * w + x] = edge;
            CByondValue t = turfAt(x, y), made = nullValue();
            if (Byond_New(edge ? &v[1] : &v[0], &t, 1, &made)) placed++;
        }
    solidMap.fromTiles(w, h, tiles);
    return num(float(placed));
}
