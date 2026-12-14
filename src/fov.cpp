// Our own field of view, replacing BYOND's (no turf is opaque). Sight is computed per player on the wall-block grid
// (8 px), so it passes through exactly the gaps the drill has made, by symmetric shadowcasting: a C++ port of Albert
// Ford's reference implementation, "Symmetric Shadowcasting" (albertford.com/shadowcasting, CC0). Slopes are exact
// fractions, as there, because its tie rounding depends on them.
//
// It is shown with one darkness image per tile per player, made on demand by the mob's fov_image(x, y) proc (which
// adds it to that client's images) and given an alpha from how much of the tile is seen: a wall tile is lit if any of
// its face is seen; any other tile by the share of its blocks seen (square-rooted, for a softer edge).
#include <algorithm>
#include <cmath>
#include <unordered_map>

#include "liquid.h"

namespace sim::fov {
namespace {

// Sight reaches a little past the view's edge: (view + 1) tiles = 4 blocks a tile, + 2. The window holds the widest
// view (12 tiles); each player's own depth and darkness area follow their view.
constexpr int kRadiusCells = 13 * 4 + 2;
constexpr int kWin = 2 * kRadiusCells + 1;

// An exact slope n/d, d > 0.
struct Frac {
    long n, d;
};
bool lessEq(long a, long b, Frac f) { return a * f.d <= b * f.n; }  // a/b <= f, b > 0
long floorDiv(long a, long b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }
long ceilDiv(long a, long b) { return -floorDiv(-a, b); }

// The visible blocks of one computation, in a window centred on the origin.
struct Sight {
    int ox, oy, depth = 34;  // blocks out sight reaches
    std::vector<uint8_t> seen = std::vector<uint8_t>(size_t(kWin) * kWin, 0);
    void mark(int x, int y) {
        int wx = x - ox + kRadiusCells, wy = y - oy + kRadiusCells;
        if (wx >= 0 && wy >= 0 && wx < kWin && wy < kWin) seen[size_t(wy) * kWin + wx] = 1;
    }
    bool at(int x, int y) const {
        int wx = x - ox + kRadiusCells, wy = y - oy + kRadiusCells;
        return wx >= 0 && wy >= 0 && wx < kWin && wy < kWin && seen[size_t(wy) * kWin + wx];
    }
};

// compute_fov from the reference, with scan_iterative. A quadrant maps (row depth, col) to map blocks.
void compute(Sight& s) {
    s.mark(s.ox, s.oy);
    struct Row {
        long depth;
        Frac start, end;
    };
    for (int quadrant = 0; quadrant < 4; quadrant++) {
        auto transform = [&](long row, long col, int& x, int& y) {
            switch (quadrant) {
                case 0: x = int(s.ox + col), y = int(s.oy + row); break;  // the reference's "north", with y up
                case 1: x = int(s.ox + row), y = int(s.oy + col); break;
                case 2: x = int(s.ox + col), y = int(s.oy - row); break;
                default: x = int(s.ox - row), y = int(s.oy + col); break;
            }
        };
        auto isWall = [&](long row, long col) {
            int x, y;
            transform(row, col, x, y);
            return solidMap.cell(x, y);
        };
        auto reveal = [&](long row, long col) {
            int x, y;
            transform(row, col, x, y);
            s.mark(x, y);
        };
        auto slope = [](long depth, long col) { return Frac{2 * col - 1, 2 * depth}; };
        std::vector<Row> rows{{1, {-1, 1}, {1, 1}}};
        while (!rows.empty()) {
            Row row = rows.back();
            rows.pop_back();
            if (row.depth > s.depth) continue;
            // tiles(): round_ties_up(depth * start) .. round_ties_down(depth * end)
            long minCol = floorDiv(2 * row.depth * row.start.n + row.start.d, 2 * row.start.d);
            long maxCol = ceilDiv(2 * row.depth * row.end.n - row.end.d, 2 * row.end.d);
            int prev = -1;  // -1 none, 0 floor, 1 wall
            for (long col = minCol; col <= maxCol; col++) {
                bool wall = isWall(row.depth, col);
                // is_symmetric: depth * start <= col <= depth * end
                bool symmetric = lessEq(row.depth * row.start.n, row.start.d * col, Frac{1, 1}) &&
                                 lessEq(col * row.end.d, row.depth * row.end.n, Frac{1, 1});
                if (wall || symmetric) reveal(row.depth, col);
                if (prev == 1 && !wall) row.start = slope(row.depth, col);
                if (prev == 0 && wall) rows.push_back({row.depth + 1, row.start, slope(row.depth, col)});
                prev = wall ? 1 : 0;
            }
            if (prev == 0) rows.push_back({row.depth + 1, row.start, row.end});
        }
    }
}

struct Viewer {
    int ox = INT32_MIN, oy = INT32_MIN, version = -1, view = -1;
    std::unordered_map<int, std::pair<CByondValue, int>> images;  // tile index -> darkness image, alpha shown
    bool seen = false;
};
std::unordered_map<u4c, Viewer> viewers;
int mapVersion = 0;

int alphaFor(const Sight& s, int tx, int ty) {
    int visible = 0;
    for (int j = 0; j < kCellsPerTile; j++)
        for (int i = 0; i < kCellsPerTile; i++) visible += s.at(tx * kCellsPerTile + i, ty * kCellsPerTile + j);
    float lit = solidMap.full(tx, ty) ? (visible ? 1.f : 0.f) : std::sqrt(visible / float(kCellsPerTile * kCellsPerTile));
    return std::clamp(int(std::lround((1 - lit) * 16)) * 16, 0, 255);
}

}  // namespace

void mapChanged() { mapVersion++; }

void step(const std::vector<Collider>& players, const std::vector<CByondValue>& mobs) {
    for (auto& [id, v] : viewers) v.seen = false;
    for (size_t k = 0; k < players.size(); k++) {
        const Collider& c = players[k];
        Viewer& v = viewers[c.id];
        v.seen = true;
        int ox = int(std::floor(c.x / kCellPx)), oy = int(std::floor(c.y / kCellPx));
        int view = int(c.view);
        if (ox == v.ox && oy == v.oy && v.version == mapVersion && v.view == view) continue;
        v.ox = ox, v.oy = oy, v.version = mapVersion, v.view = view;
        Sight s{ox, oy, (view + 1) * 4 + 2};
        compute(s);
        const int kViewTiles = view + 1;  // tiles each side whose darkness is kept up to date
        const int ptx = int(std::floor(c.x / kTilePx)), pty = int(std::floor(c.y / kTilePx));
        for (int ty = pty - kViewTiles; ty <= pty + kViewTiles; ty++)
            for (int tx = ptx - kViewTiles; tx <= ptx + kViewTiles; tx++) {
                if (tx < 0 || ty < 0 || tx >= solidMap.w || ty >= solidMap.h) continue;
                int a = alphaFor(s, tx, ty), index = ty * solidMap.w + tx;
                auto it = v.images.find(index);
                if (it == v.images.end()) {
                    if (!a) continue;  // fully seen and never dark: no image needed yet
                    CByondValue args[2] = {num(float(tx + 1)), num(float(ty + 1))}, img = nullValue();
                    if (!Byond_CallProc(&mobs[k], "fov_image", args, 2, &img) || ByondValue_IsNull(&img)) continue;
                    ByondValue_IncRef(&img);  // released when the player goes
                    it = v.images.emplace(index, std::make_pair(img, -1)).first;
                }
                if (it->second.second == a) continue;
                CByondValue alpha = num(float(a));
                Byond_WriteVarByStrId(&it->second.first, vars.alpha, &alpha);
                it->second.second = a;
            }
    }
    std::erase_if(viewers, [](auto& kv) {
        if (kv.second.seen) return false;
        for (auto& [index, img] : kv.second.images) ByondValue_DecRef(&img.first);
        return true;
    });
}

}  // namespace sim::fov
