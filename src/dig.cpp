// The drill. Walls are kept at block resolution (SolidMap::cells, 8x8 px): a click breaks the blocks whose centres lie
// within the drill's radius. Blocks do not move once broken free; the ones left are rigid and go only when drilled.
//
// An intact wall is a dense, opaque turf. The first hit on one turns it into floor (Byond_New of the floor type on the
// turf) and puts a dense /obj on each block still standing, offset into place with step_x/step_y and given an 8x8
// bounding box by its type, so BYOND's own pixel-movement collision stops the player against exactly what is left.
// Droplets collide with the same blocks through SolidMap::cell. The outer wall of the map cannot be drilled.
//
// Blocks join seamlessly: each shows an edge only on the sides where the next block over is open, picked by its
// icon_state (a 4-bit mask of exposed sides, N=1 E=2 S=4 W=8), and its neighbours are updated as blocks go.
//
// The drill reaches kRange px from the player: a click anywhere casts a ray from the player's centre toward it and
// drills the first solid block on the way, so clicking in a direction digs the wall that lies that way.
#include <cmath>
#include <cstdio>
#include <unordered_map>

#include "liquid.h"

namespace sim::dig {
namespace {

CByondValue floorType, blockType;
bool ready = false;
std::unordered_map<size_t, CByondValue> blockObjs;  // block index -> its /obj, for tiles that have been hit
std::vector<uint8_t> opened;                         // per tile: already turned into floor + blocks

size_t cellIndex(int cx, int cy) { return size_t(cy) * solidMap.w * kCellsPerTile + cx; }

// Sides of block (cx, cy) whose neighbour is open: N=1 E=2 S=4 W=8.
int exposedMask(int cx, int cy) {
    return (solidMap.cell(cx, cy + 1) ? 0 : 1) | (solidMap.cell(cx + 1, cy) ? 0 : 2) | (solidMap.cell(cx, cy - 1) ? 0 : 4) |
           (solidMap.cell(cx - 1, cy) ? 0 : 8);
}

void showEdges(int cx, int cy) {
    auto it = blockObjs.find(cellIndex(cx, cy));
    if (it == blockObjs.end()) return;
    char state[4];
    std::snprintf(state, sizeof state, "%d", exposedMask(cx, cy));
    CByondValue v = str(state);
    Byond_WriteVarByStrId(&it->second, vars.icon_state, &v);
}

// The first hit on a wall tile: floor underneath, one dense /obj per block still standing.
void openTile(int tx, int ty) {
    opened[size_t(ty) * solidMap.w + tx] = 1;
    CByondValue turf = turfAt(tx, ty), made = nullValue();
    Byond_New(&floorType, &turf, 1, &made);  // new floor_type(turf) replaces the wall
    turf = turfAt(tx, ty);
    for (int j = 0; j < kCellsPerTile; j++)
        for (int i = 0; i < kCellsPerTile; i++) {
            int cx = tx * kCellsPerTile + i, cy = ty * kCellsPerTile + j;
            if (!solidMap.cell(cx, cy)) continue;
            CByondValue obj = nullValue();
            if (!Byond_New(&blockType, &turf, 1, &obj)) continue;
            ByondValue_IncRef(&obj);  // released when the block is drilled
            CByondValue sx = num(float(i * kCellPx)), sy = num(float(j * kCellPx));
            Byond_WriteVarByStrId(&obj, vars.step_x, &sx);
            Byond_WriteVarByStrId(&obj, vars.step_y, &sy);
            blockObjs[cellIndex(cx, cy)] = obj;
            showEdges(cx, cy);
        }
}

}  // namespace

void init(const CByondValue& floor, const CByondValue& block) {
    floorType = floor, blockType = block;
    opened.assign(size_t(solidMap.w) * solidMap.h, 0);
    ready = true;
}

bool firstSolid(float x0, float y0, float x1, float y1, float range, float& hx, float& hy) {
    float dx = x1 - x0, dy = y1 - y0, len = std::sqrt(dx * dx + dy * dy);
    if (len < 1e-3f) return false;
    dx /= len, dy /= len;
    for (float t = 0; t <= range; t += 1) {  // 1 px steps: blocks are 8 px, so none is skipped
        float x = x0 + dx * t, y = y0 + dy * t;
        if (solidMap.cell(int(std::floor(x / kCellPx)), int(std::floor(y / kCellPx)))) {
            hx = x, hy = y;
            return true;
        }
    }
    return false;
}

int drill(float x, float y, float radius) {
    if (!ready) return 0;
    int broke = 0;
    // A big hole: wall tiles wholly inside it become floor at once (no blocks made and broken), and only the tiles
    // on its rim are broken block by block (below), so its edge is ragged. The open sides of what is left round the
    // cleared tiles are shown after.
    std::vector<std::pair<int, int>> cleared;
    if (radius > 2 * kTilePx) {
        int t0x = int(std::floor((x - radius) / kTilePx)), t1x = int(std::floor((x + radius) / kTilePx));
        int t0y = int(std::floor((y - radius) / kTilePx)), t1y = int(std::floor((y + radius) / kTilePx));
        for (int ty = std::max(1, t0y); ty <= std::min(solidMap.h - 2, t1y); ty++)
            for (int tx = std::max(1, t0x); tx <= std::min(solidMap.w - 2, t1x); tx++) {
                size_t t = size_t(ty) * solidMap.w + tx;
                if (opened[t] || !solidMap.blocks[t]) continue;
                bool inside = true;
                for (int k = 0; k < 4 && inside; k++) {
                    float ex = (tx + (k & 1)) * kTilePx - x, ey = (ty + (k >> 1)) * kTilePx - y;
                    inside = ex * ex + ey * ey <= radius * radius;
                }
                if (!inside) continue;
                opened[t] = 1;
                CByondValue turf = turfAt(tx, ty), made = nullValue();
                Byond_New(&floorType, &turf, 1, &made);
                for (int j = 0; j < kCellsPerTile; j++)
                    for (int i = 0; i < kCellsPerTile; i++) solidMap.cells[cellIndex(tx * kCellsPerTile + i, ty * kCellsPerTile + j)] = 0;
                broke += solidMap.blocks[t];
                solidMap.blocks[t] = 0;
                cleared.push_back({tx, ty});
            }
    }
    int c0x = int(std::floor((x - radius) / kCellPx)), c1x = int(std::floor((x + radius) / kCellPx));
    int c0y = int(std::floor((y - radius) / kCellPx)), c1y = int(std::floor((y + radius) / kCellPx));
    CByondValue none = nullValue();
    for (int cy = c0y; cy <= c1y; cy++)
        for (int cx = c0x; cx <= c1x; cx++) {
            int tx = cx / kCellsPerTile, ty = cy / kCellsPerTile;
            if (cx < 0 || cy < 0 || tx <= 0 || ty <= 0 || tx >= solidMap.w - 1 || ty >= solidMap.h - 1) continue;  // outer wall
            if (!solidMap.cell(cx, cy)) continue;
            float ex = (cx + 0.5f) * kCellPx - x, ey = (cy + 0.5f) * kCellPx - y;
            if (ex * ex + ey * ey > radius * radius) continue;
            if (!opened[size_t(ty) * solidMap.w + tx]) openTile(tx, ty);
            solidMap.cells[cellIndex(cx, cy)] = 0;
            solidMap.blocks[size_t(ty) * solidMap.w + tx]--;
            if (auto it = blockObjs.find(cellIndex(cx, cy)); it != blockObjs.end()) {
                Byond_WriteVarByStrId(&it->second, vars.loc, &none);
                ByondValue_DecRef(&it->second);  // off the map and unreferenced: BYOND collects it
                blockObjs.erase(it);
            }
            // Its neighbours now have an open side here. One in an intact wall tile has no block to show it with,
            // so that tile is opened into blocks first.
            const int around[4][2] = {{0, 1}, {1, 0}, {0, -1}, {-1, 0}};
            for (auto [dx, dy] : around) {
                int nx = cx + dx, ny = cy + dy, ntx = nx / kCellsPerTile, nty = ny / kCellsPerTile;
                if (nx < 0 || ny < 0 || !solidMap.cell(nx, ny)) continue;
                if (ntx > 0 && nty > 0 && ntx < solidMap.w - 1 && nty < solidMap.h - 1 && !opened[size_t(nty) * solidMap.w + ntx])
                    openTile(ntx, nty);
                showEdges(nx, ny);
            }
            broke++;
        }
    for (auto [tx, ty] : cleared)  // what borders a cleared tile shows its open side
        for (int j = -1; j <= kCellsPerTile; j++)
            for (int i = -1; i <= kCellsPerTile; i++) {
                if (i >= 0 && j >= 0 && i < kCellsPerTile && j < kCellsPerTile) continue;
                int nx = tx * kCellsPerTile + i, ny = ty * kCellsPerTile + j, ntx = nx / kCellsPerTile, nty = ny / kCellsPerTile;
                if (nx < 0 || ny < 0 || !solidMap.cell(nx, ny)) continue;
                if (ntx > 0 && nty > 0 && ntx < solidMap.w - 1 && nty < solidMap.h - 1 && !opened[size_t(nty) * solidMap.w + ntx])
                    openTile(ntx, nty);
                showEdges(nx, ny);
            }
    if (broke) {
        fov::mapChanged();
        light::mapChanged(x, y);
    }
    return broke;
}

}  // namespace sim::dig
