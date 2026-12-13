// Builds the procedural icons (run by the Makefile): the flamethrower's and the lighting's.
//
// icons/fire.dmi, 64x80, animated. The flames are made with the PSX Doom fire algorithm as Fabien Sanglard describes it
// in "How DOOM fire was done" (fabiensanglard.net/doom_fire_psx): a grid of palette indices 0..36 whose bottom row is
// the fire source; each step every pixel is copied to the pixel above it with a random sideways shift, losing a little
// heat on the way:  dst[y - 1][x - r + 1] = src[y][x] - (r & 1), r random in 0..3. Sanglard's version always shifts
// left (the wind); here the shift is -1 or +1 a quarter of the time, else 0, so the flame stands straight and its
// tongues hold together. The colours are Doom's 37-entry fire palette, from that article. Each flame grows from a
// tapered source (hot in the middle, cooler at the sides), which gives the tongue its shape; how much heat a row loses
// sets its height. Only the flame is drawn, nothing under it, so the particle itself is never seen.
//
//   f1_* .. f4_*  flames, small to huge, three variants each (different seeds, so neighbours do not flicker in step).
//                 The flame's base, where its fire particle is, is pixel (32, 16) from the bottom-left.
//   p1_* .. p3_*  patches: a cell of merged fire, a 26 px wide row of tongues (short, medium, tall).
//   c1_* c2_*     candle flames, small and medium: fire caught on a body burns from a point, not a line.
//   jet           a flying fire particle: a hot streak pointing east (the game turns it to the particle's direction),
//                 centred on (32, 40).
//   ember         what is left at the end: a few glowing coals round (32, 16).
//
// icons/fire_still.dmi  the same, each state's first frame only: simpler fire for players who choose it.
// icons/fire_light.png  160x160 radial glow, drawn additively: the light a fire casts round it.
// icons/spark.png       3x3, a spark for BYOND's particle system.
// icons/smoke.png       32x32 soft grey puff, for BYOND's particle system.
// icons/lighting.png    32x32 opaque: red, green and blue are the bilinear weights of the tile's south-west, south-east
//                       and north-west corners (the north-east's is what is left), for light.cpp's corner lighting.
// icons/glow.png        160x160 white radial glow: a player's own light.
// icons/white.png       32x32 white: the lighting backdrop.
// icons/vapor.png      48x48 soft white puff (tinted in game).
// icons/steam.dmi      48x64 looping steam column: vapour over boiling liquid (tinted in game).
// icons/sparks.dmi     64x96 looping sparks rising off a hot tile (in place of BYOND particles: the client only plays it).
// icons/smoke.dmi      64x112 looping dark smoke column over a hot tile (likewise).
// icons/bubble.png     16x16 a bubble: a thin white ring with a faint fill and a highlight (tinted in game).
// icons/droplet_blood.png 16x16 a blood droplet: a 7 px solid core with a short soft edge, 10 px across.
// icons/sword.png      32x32 a sword (on the floor, and smaller in a hand).
// icons/cutmask.dmi    96x96 half-plane masks at 16 angles: where a dynamic cut divides a limb.
// icons/air.png        14x3 soft white streak: a puff of the air blower's wind, for BYOND's particle system.
// icons/lamp.png        32x32 a floor lamp seen from above: a dark metal ring round a white bulb (tinted in game).
//
// usage: icons OUT_DIR
#include <zlib.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

namespace {

constexpr int W = 64, H = 80;
constexpr int kBaseX = 32, kBaseY = 16, kJetY = 40;  // from the bottom-left
constexpr int kFrames = 24;
const char* kDelay = "0.5";  // deciseconds a frame: 20 frames a second (fire.dmi: kWalkDelay)
const char* const kWalkDelay = "0.7";  // a walked sequence advances 1.4 frames a step on average: the same speed
constexpr int kStepsPerFrame = 2;      // fire rises 40 px a second

struct Px {
    uint8_t r = 0, g = 0, b = 0, a = 0;
};
using Image = std::vector<Px>;  // w * h, rows from the top

// Doom's fire palette (Sanglard, "How DOOM fire was done").
constexpr uint8_t kPalette[37][3] = {
    {0x07, 0x07, 0x07}, {0x1F, 0x07, 0x07}, {0x2F, 0x0F, 0x07}, {0x47, 0x0F, 0x07}, {0x57, 0x17, 0x07},
    {0x67, 0x1F, 0x07}, {0x77, 0x1F, 0x07}, {0x8F, 0x27, 0x07}, {0x9F, 0x2F, 0x07}, {0xAF, 0x3F, 0x07},
    {0xBF, 0x47, 0x07}, {0xC7, 0x47, 0x07}, {0xDF, 0x4F, 0x07}, {0xDF, 0x57, 0x07}, {0xDF, 0x57, 0x07},
    {0xD7, 0x5F, 0x07}, {0xD7, 0x5F, 0x07}, {0xD7, 0x67, 0x0F}, {0xCF, 0x6F, 0x0F}, {0xCF, 0x77, 0x0F},
    {0xCF, 0x7F, 0x0F}, {0xCF, 0x87, 0x17}, {0xC7, 0x87, 0x17}, {0xC7, 0x8F, 0x17}, {0xC7, 0x97, 0x1F},
    {0xBF, 0x9F, 0x1F}, {0xBF, 0x9F, 0x1F}, {0xBF, 0xA7, 0x27}, {0xBF, 0xA7, 0x27}, {0xBF, 0xAF, 0x2F},
    {0xB7, 0xAF, 0x2F}, {0xB7, 0xB7, 0x2F}, {0xB7, 0xB7, 0x37}, {0xCF, 0xCF, 0x6F}, {0xDF, 0xDF, 0x9F},
    {0xEF, 0xEF, 0xC7}, {0xFF, 0xFF, 0xFF},
};
constexpr float kTop = 36;

// A palette index (fractional is floored) to a colour: index 0 is clear and the dark reds at the tips fade in, so a
// flame's edge thins out rather than ending in dark specks. Doom's yellows are olive (drawn on black they glow; on our
// grey floor they look green), so below the white-hot top the colours are warmed: more red, half the blue.
Px colorOf(float i) {
    int k = std::clamp(int(i), 0, 36);
    if (k == 0) return {};
    int r = kPalette[k][0], g = kPalette[k][1], b = kPalette[k][2];
    if (k < 33) r = std::min(255, r * 11 / 10 + 20), b /= 2;
    return {uint8_t(r), uint8_t(g), uint8_t(b), uint8_t(k >= 8 ? 255 : 25 * k - 20)};
}

Px over(Px d, Px s) {
    float sa = s.a / 255.f, da = d.a / 255.f, oa = sa + da * (1 - sa);
    if (oa <= 0) return {};
    auto mix = [&](uint8_t sc, uint8_t dc) { return uint8_t((sc * sa + dc * da * (1 - sa)) / oa); };
    return {mix(s.r, d.r), mix(s.g, d.g), mix(s.b, d.b), uint8_t(oa * 255)};
}

// Composites c at (x, y from the bottom).
void put(Image& img, int x, int yUp, Px c) {
    if (x < 0 || x >= W || yUp < 0 || yUp >= H) return;
    Px& p = img[size_t(H - 1 - yUp) * W + x];
    p = over(p, c);
}

// kFrames frames of a Doom-fire flame on a source row at kBaseY, halfWidth px each side of kBaseX. Each row up loses
// 0 or `loss` palette steps at random (the original's r & 1), so the flame is about 2 * 36 / loss rows tall.
// With tongues > 0 the source is uneven: hot spots across it, drifting slowly, so a wide source burns as that many
// tongues side by side rather than one wall of fire (the patches merged fire is drawn with).
std::vector<Image> flameFrames(float halfWidth, float loss, unsigned seed, int tongues = 0) {
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> unit(0, 1);
    std::vector<float> fire(size_t(W) * H, 0);  // [y up][x]
    auto at = [&](int x, int y) -> float& { return fire[size_t(y) * W + x]; };
    float drift = unit(rng) * 6.28f;
    auto step = [&] {
        drift += 0.07f;
        for (int x = 0; x < W; x++) {  // the source: hot in the middle, cooler toward the sides, flickering
            float d = std::abs(x + 0.5f - kBaseX) / halfWidth;
            float spots = tongues ? 0.5f + 0.5f * std::abs(std::sin(3.14159f * tongues * (x + 0.5f - kBaseX + halfWidth) /
                                                                     (2 * halfWidth) + std::sin(drift) * 0.6f))
                                  : 1;
            at(x, kBaseY) = d < 1 ? kTop * std::pow(1 - d * d, tongues ? 0.12f : 0.25f) * spots * (0.85f + 0.15f * unit(rng)) : 0;
        }
        // The top row first, so each pixel rises one row a step, as in the original, which walks its grid from the top.
        for (int y = H - 2; y >= kBaseY; y--)
            for (int x = 0; x < W; x++) {
                int r = int(rng() & 3), s = int(rng() & 7), nx = x + (s == 0 ? -1 : s == 7 ? 1 : 0);  // sideways a quarter of the time
                if (nx >= 0 && nx < W) at(nx, y + 1) = std::max(0.f, at(x, y) - float(r & 1) * loss);
            }
    };
    std::vector<Image> frames;
    for (int i = 0; i < H; i++) step();  // until the flame reaches its full height
    for (int f = 0; f < kFrames; f++) {
        for (int i = 0; i < kStepsPerFrame; i++) step();
        Image img(size_t(W) * H);
        for (int y = kBaseY; y < H; y++)
            for (int x = 0; x < W; x++)
                if (at(x, y) >= 1) put(img, x, y, colorOf(at(x, y)));
        frames.push_back(std::move(img));
    }
    return frames;
}

// A candle flame for fire caught on a body: a teardrop from a point at the base (kBaseX, kBaseY): it swells to its
// widest about a third of the way up and narrows to a tip that sways; its height flickers frame to frame. Hottest in
// its core near the base (white, yellow), cooler toward the edge and the tip (orange, red), in the Doom palette.
std::vector<Image> candleFrames(float height, float width, unsigned seed) {
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> unit(0, 1);
    std::vector<Image> frames;
    for (int f = 0; f < kFrames; f++) {
        Image img(size_t(W) * H);
        float ph = f * 2 * 3.14159f / kFrames;
        float h = height * (0.9f + 0.1f * std::sin(ph * 2) + 0.06f * (unit(rng) - 0.5f));
        float sway = width * 0.55f * std::sin(ph) + 0.4f * (unit(rng) - 0.5f);
        for (int y = kBaseY; y < kBaseY + int(h) + 2; y++)
            for (int x = kBaseX - int(width) - 3; x <= kBaseX + int(width) + 3; x++) {
                float t = (y + 0.5f - kBaseY) / h;
                if (t < 0 || t > 1) continue;
                float r = width * 1.9f * std::sqrt(t) * std::pow(1 - t, 1.1f) + 0.55f;
                float cx = kBaseX + sway * t * t;
                float d = std::abs(x + 0.5f - cx) / r;
                if (d >= 1) continue;
                float heat = kTop * (1 - d * 0.75f) * (1 - 0.65f * t) + (unit(rng) - 0.5f) * 3;
                if (heat >= 1) put(img, x, y, colorOf(heat));
            }
        frames.push_back(std::move(img));
    }
    return frames;
}

// Steam over boiling liquid, 48x64, looping: soft puffs rise from the bottom middle, swell, sway and fade out near
// the top, out of step with each other, so the column never pulses as one. White (tinted in game to the liquid's
// vapour colour).
// "Three possible next frames": a state's frames replayed in a pre-baked random walk instead of in order. From each
// frame the next is 1, 2 or 3 frames on (70%, 20%, 10%), so the flicker's timing never settles into a beat, and the
// walk runs on until it is at least kWalkLength long and lands where the first frame follows, so it loops without a
// seam. BYOND plays a state's frames in a fixed order on the client; choosing frames at random while it plays would
// cost the server a write per flame per frame, so the randomness is chosen here, once.
constexpr int kWalkLength = 72;
std::vector<Image> walk(const std::vector<Image>& frames, unsigned seed) {
    const int n = int(frames.size());
    if (n < 4) return frames;
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> unit(0, 1);
    std::vector<Image> out;
    int i = 0;
    out.push_back(frames[0]);
    while (true) {
        int gap = (n - i) % n;  // steps to frame 0
        if (int(out.size()) >= kWalkLength && gap >= 1 && gap <= 3) break;
        float r = unit(rng);
        i = (i + (r < 0.7f ? 1 : r < 0.9f ? 2 : 3)) % n;
        out.push_back(frames[i]);
    }
    return out;
}

// A pre-baked sparks loop, 64x96, in place of BYOND's particle system (which the client simulates every frame): white-hot
// specks rise from the fire, sway on the heat and cool through yellow and orange to red as they fade.
std::vector<Image> sparkFrames(unsigned seed) {
    constexpr int SW = 64, SH = 96, kSparks = 22;
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> unit(0, 1);
    struct S {
        float phase, x, sway, speed, drift, curve;  // drift: px sideways over its rise, either way; curve: bending
    };
    std::vector<S> sp;
    for (int k = 0; k < kSparks; k++)
        sp.push_back({unit(rng), 18 + unit(rng) * 28, unit(rng) * 6.28f, 0.7f + unit(rng) * 0.5f, (unit(rng) - 0.5f) * 36,
                      (unit(rng) - 0.5f) * 24});
    std::vector<Image> frames;
    for (int f = 0; f < kFrames; f++) {
        Image img(size_t(SW) * SH);
        auto plot = [&](int x, int y, Px c) {
            if (x >= 0 && x < SW && y >= 0 && y < SH) img[size_t(SH - 1 - y) * SW + x] = c;
        };
        for (const S& s : sp) {
            float t = std::fmod(s.phase + f / float(kFrames) * s.speed, 1.f);
            float x = s.x + s.drift * t + s.curve * t * t + 4 * std::sin(s.sway + t * 7) * t, y = 10 + t * 80;
            Px c = t < 0.3f ? Px{255, 250, 210, 255} : t < 0.6f ? Px{255, 190, 70, 235} : t < 0.85f ? Px{255, 90, 20, 200} : Px{140, 20, 10, 140};
            plot(int(x), int(y), c);
            if (t < 0.5f) plot(int(x), int(y) - 1, Px{c.r, c.g, c.b, uint8_t(c.a / 2)});  // a short streak while it is fast
        }
        frames.push_back(std::move(img));
    }
    return frames;
}

std::vector<Image> steamFrames(unsigned seed, Px tint = {255, 255, 255, 255}, int SW = 48, int SH = 64, int kPuffs = 7) {
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> unit(0, 1);
    struct P {
        float phase, x, sway, size;
    };
    std::vector<P> puffs;
    for (int k = 0; k < kPuffs; k++) puffs.push_back({k / float(kPuffs) + unit(rng) * 0.05f, (unit(rng) - 0.5f) * 10, unit(rng) * 6.28f, 0.8f + unit(rng) * 0.4f});
    std::vector<Image> frames;
    for (int f = 0; f < kFrames; f++) {
        std::vector<float> a(SW * SH, 0.f);
        for (const P& p : puffs) {
            float t = std::fmod(p.phase + f / float(kFrames), 1.f);  // 0 born .. 1 gone
            float cx = SW / 2.f + p.x * (0.4f + t) + 4 * std::sin(p.sway + t * 6.28f);
            float cy = 8 + t * (SH - 22);                            // up the column
            float r = (3 + 9 * t) * p.size;
            float peak = (t < 0.15f ? t / 0.15f : 1 - (t - 0.15f) / 0.85f) * 0.5f;
            for (int y = 0; y < SH; y++)
                for (int x = 0; x < SW; x++) {
                    float d = std::hypot(x + 0.5f - cx, y + 0.5f - cy) / r;
                    if (d < 1) a[size_t(y) * SW + x] += peak * (1 - d * d);
                }
        }
        Image img(size_t(SW) * SH);
        for (int y = 0; y < SH; y++)
            for (int x = 0; x < SW; x++)
                img[size_t(SH - 1 - y) * SW + x] = {tint.r, tint.g, tint.b, uint8_t(255 * std::min(0.85f, a[size_t(y) * SW + x]))};
        frames.push_back(std::move(img));
    }
    return frames;
}

// A hot streak pointing east: white at the head, yellow, orange and red toward the tail, flickering.
std::vector<Image> jetFrames(unsigned seed) {
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> jitter(-1, 1);
    std::vector<Image> frames;
    for (int f = 0; f < kFrames; f++) {
        Image img(size_t(W) * H);
        float length = 20 + 2 * jitter(rng), width = 5 + 0.6f * jitter(rng);
        for (int y = kJetY - 10; y <= kJetY + 10; y++)
            for (int x = kBaseX - 26; x < kBaseX + 10; x++) {
                float u = x + 0.5f - kBaseX, v = y + 0.5f - kJetY, d;
                if (u > 0) d = (u / 6) * (u / 6) + (v / width) * (v / width);  // a rounded head
                else {
                    float w = width * (1 - 0.4f * u / length);  // the tail widens a little and fades
                    d = (v / w) * (v / w) + std::pow(std::max(0.f, -u / length), 3.f);
                }
                if (d >= 1) continue;
                float heat = kTop * std::pow(1 - d, 0.7f) * (u > 0 ? 1 : std::max(0.f, 1 + u / (length * 1.2f)));
                heat += 3 * jitter(rng);
                if (heat >= 1) put(img, x, y, colorOf(heat));
            }
        frames.push_back(std::move(img));
    }
    return frames;
}

// The end of a fire: coals glowing and dimming out of step.
std::vector<Image> emberFrames(unsigned seed) {
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> unit(0, 1);
    struct Coal {
        float x, y, r, phase;
    };
    std::vector<Coal> coals;
    for (int i = 0; i < 7; i++) coals.push_back({unit(rng) * 12 - 6, unit(rng) * 5 - 2.5f, 1 + unit(rng), unit(rng) * 6.28f});
    std::vector<Image> frames;
    for (int f = 0; f < kFrames; f++) {
        Image img(size_t(W) * H);
        for (const Coal& c : coals) {
            float glow = 0.6f + 0.4f * std::sin(c.phase + f * 4 * 3.14159265f / kFrames);
            for (int y = int(kBaseY + c.y - c.r) - 1; y <= int(kBaseY + c.y + c.r) + 1; y++)
                for (int x = int(kBaseX + c.x - c.r) - 1; x <= int(kBaseX + c.x + c.r) + 1; x++) {
                    float d = std::hypot(x + 0.5f - kBaseX - c.x, y + 0.5f - kBaseY - c.y) / c.r;
                    if (d < 1) put(img, x, y, colorOf((10 + 14 * glow) * (1 - d * 0.6f)));
                }
        }
        frames.push_back(std::move(img));
    }
    return frames;
}

void chunk(std::string& out, const char* type, const std::string& data) {
    auto be32 = [&](uint32_t v) {
        for (int s = 24; s >= 0; s -= 8) out += char((v >> s) & 255);
    };
    be32(uint32_t(data.size()));
    std::string body = std::string(type, 4) + data;
    out += body;
    be32(uint32_t(crc32(0, reinterpret_cast<const Bytef*>(body.data()), uInt(body.size()))));
}

std::string deflate(const std::string& in) {
    uLongf len = compressBound(uLong(in.size()));
    std::string out(len, '\0');
    compress2(reinterpret_cast<Bytef*>(out.data()), &len, reinterpret_cast<const Bytef*>(in.data()), uLong(in.size()), 9);
    out.resize(len);
    return out;
}

// An RGBA PNG, with a BYOND icon description when `dmi` is not empty.
bool writePng(const std::string& path, int w, int h, const Image& img, const std::string& dmi = "") {
    std::string raw;
    for (int y = 0; y < h; y++) {
        raw += '\0';
        for (int x = 0; x < w; x++) {
            const Px& p = img[size_t(y) * w + x];
            raw += char(p.r), raw += char(p.g), raw += char(p.b), raw += char(p.a);
        }
    }
    std::string png = "\x89PNG\r\n\x1a\n", ihdr;
    for (uint32_t v : {uint32_t(w), uint32_t(h)})
        for (int s = 24; s >= 0; s -= 8) ihdr += char((v >> s) & 255);
    ihdr += std::string("\x08\x06\x00\x00\x00", 5);
    chunk(png, "IHDR", ihdr);
    if (!dmi.empty()) chunk(png, "zTXt", std::string("Description\0\0", 13) + deflate(dmi));
    chunk(png, "IDAT", deflate(raw));
    chunk(png, "IEND", "");
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    std::fwrite(png.data(), 1, png.size(), f);
    return std::fclose(f) == 0;
}

// Every state's frames, one a cell, 16 cells a row, in the order BYOND reads them.
bool writeDmi(const std::string& path, const std::vector<std::pair<std::string, std::vector<Image>>>& states, int W = ::W,
              int H = ::H) {
    std::vector<const Image*> cells;
    std::string desc = "# BEGIN DMI\nversion = 4.0\n\twidth = " + std::to_string(W) + "\n\theight = " + std::to_string(H) + "\n";
    for (const auto& [name, frames] : states) {
        desc += "state = \"" + name + "\"\n\tdirs = 1\n\tframes = " + std::to_string(frames.size()) + "\n";
        if (frames.size() > 1) {
            desc += "\tdelay = ";
            for (size_t i = 0; i < frames.size(); i++) desc += (i ? "," : "") + std::string(kDelay);
            desc += "\n";
        }
        for (const Image& f : frames) cells.push_back(&f);
    }
    desc += "# END DMI\n";
    const int cols = 16, rows = int(cells.size() + cols - 1) / cols;
    Image sheet(size_t(W) * cols * H * rows);
    for (size_t i = 0; i < cells.size(); i++) {
        int cx = int(i) % cols, cy = int(i) / cols;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) sheet[size_t(cy * H + y) * W * cols + cx * W + x] = (*cells[i])[size_t(y) * W + x];
    }
    return writePng(path, W * cols, H * rows, sheet, desc);
}

// Blood stains, 16x16, centred on (8, 8), in blood's own colours: a dark red rim-darkened deposit (dried blood rings
// darker at its edge, the "coffee ring") with a wet highlight. The shape is a field: inside where f(x, y) < 1.
Px stainPx(float d) {  // d: 0 centre .. 1 edge
    float rim = std::clamp((d - 0.6f) / 0.4f, 0.f, 1.f);
    return {uint8_t(118 - 40 * rim), uint8_t(6 - 2 * rim), uint8_t(10 - 4 * rim), uint8_t(235)};
}
template <class F>
Image stainShape(F field, unsigned seed) {
    std::mt19937 r(seed);
    std::uniform_real_distribution<float> u(-0.08f, 0.08f);
    Image img(16 * 16);
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x++) {
            float fx = x + 0.5f - 8, fy = 7.5f - y;  // y up
            float f = field(fx, fy) + u(r);
            if (f < 1) img[size_t(y) * 16 + x] = stainPx(std::max(0.f, f));
        }
    return img;
}

std::vector<std::pair<std::string, std::vector<Image>>> bloodStains() {
    std::vector<std::pair<std::string, std::vector<Image>>> out;
    for (int v = 0; v < 3; v++) {
        unsigned s = 100 + v;
        float ph = v * 1.7f;
        // A spot: a small round deposit.
        out.push_back({"spot_" + std::to_string(v), {stainShape([&](float x, float y) { return std::hypot(x, y) / (1.6f + 0.3f * v); }, s)}});
        // A drop: rounder and bigger, its edge scalloped.
        out.push_back({"drop_" + std::to_string(v), {stainShape([&](float x, float y) {
                           float a = std::atan2(y, x), r = 3 + 0.45f * std::sin(7 * a + ph) + 0.25f * std::sin(11 * a + ph * 2);
                           return std::hypot(x, y) / r;
                       }, s + 10)}});
        // Spines: a drop with thin rays out of its edge.
        out.push_back({"spines_" + std::to_string(v), {stainShape([&](float x, float y) {
                           float a = std::atan2(y, x), d = std::hypot(x, y);
                           float spike = std::pow(std::max(0.f, std::cos((5 + v) * a + ph)), 18.f);
                           return d / (3 + 0.3f * std::sin(9 * a) + 3.5f * spike);
                       }, s + 20)}});
        // Glancing: an ellipse (width / length = sin of the angle, here about 0.4) with its tail downstream (+x).
        out.push_back({"glance_" + std::to_string(v), {stainShape([&](float x, float y) {
                           float tail = x > 1 ? (x - 1) * 0.12f : 0;
                           return std::hypot(x / 5.5f, y / (2.1f - tail * 1.5f)) + (x > 5 ? 1 : 0) * 0;
                       }, s + 30)}});
    }
    // Runs down a wall: the drop where it struck, and its streak running down the face, thinning to a bead.
    for (int v = 0; v < 3; v++) {
        float len = 5 + 1.5f * v;
        out.push_back({"run_" + std::to_string(v), {stainShape([&](float x, float y) {
                           float head = std::hypot(x, (y - 3) / 1.1f) / 1.9f;
                           float t = std::clamp((3 - y) / len, 0.f, 1.f);  // 0 at the drop .. 1 at the streak's end
                           float width = 1.1f - 0.5f * t;
                           float streak = y <= 3 && y >= 3 - len ? std::abs(x - 0.3f * std::sin(y * 0.9f + v)) / width : 9;
                           float bead = std::hypot(x - 0.3f * std::sin((3 - len) * 0.9f + v), (y - (3 - len)) / 1.2f) / 1.2f;
                           return std::min({head, streak, bead});
                       }, 300u + v)}});
    }
    // Shoe prints, toe up (+y): a sole and a heel with a gap, the sole's inner edge straighter.
    for (int side = 0; side < 2; side++) {
        float flip = side ? -1 : 1;
        out.push_back({side ? "print_l" : "print_r", {stainShape([&](float x, float y) {
                           x *= flip;
                           float sole = std::hypot((x - 0.2f) / 1.6f, (y - 1.3f) / 2.2f);
                           float heel = std::hypot(x / 1.3f, (y + 2.6f) / 1.1f);
                           return std::min(sole, heel) * 1.05f;
                       }, 200u + side)}});
    }
    return out;
}

Image radial(int size, Px color, float falloff, float peak) {
    Image img(size_t(size) * size);
    float c = (size - 1) / 2.f;
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++) {
            float t = std::max(0.f, 1 - std::hypot(x - c, y - c) / (c + 0.5f));
            img[size_t(y) * size + x] = {color.r, color.g, color.b, uint8_t(peak * std::pow(t, falloff))};
        }
    return img;
}

}  // namespace

int main(int argc, char** argv) {
    std::string out = argc > 1 ? argv[1] : "icons";
    struct Size {
        const char* name;
        float halfWidth, loss;  // about 2 * 36 / loss rows tall
    };
    const Size sizes[] = {{"f1", 4.5f, 6.0f}, {"f2", 7.0f, 3.4f}, {"f3", 10.5f, 2.2f}, {"f4", 15.0f, 1.55f}};
    std::vector<std::pair<std::string, std::vector<Image>>> states;
    unsigned seed = 1;
    for (const Size& s : sizes)
        for (int v = 0; v < 3; v++) states.push_back({std::string(s.name) + "_" + std::to_string(v), flameFrames(s.halfWidth, s.loss, seed++)});
    // Candle flames, for fire caught on a body (see candleFrames): its base is a point, not a line of floor.
    // Patches: merged fire, a 26 px wide row of tongues, short, medium and tall.
    const Size patches[] = {{"p1", 13, 4.2f}, {"p2", 13, 2.8f}, {"p3", 13, 1.9f}};
    for (const Size& s : patches)
        for (int v = 0; v < 3; v++)
            states.push_back({std::string(s.name) + "_" + std::to_string(v), flameFrames(s.halfWidth, s.loss, seed++, 3 + v % 2)});
    for (int v = 0; v < 3; v++) states.push_back({"c1_" + std::to_string(v), candleFrames(9 + v, 2.0f, seed++)});
    for (int v = 0; v < 3; v++) states.push_back({"c2_" + std::to_string(v), candleFrames(14 + v, 2.8f, seed++)});
    states.push_back({"jet", jetFrames(seed++)});
    states.push_back({"ember", emberFrames(seed++)});
    // Every fire state plays as a random walk through its frames (see walk).
    for (size_t k = 0; k < states.size(); k++) states[k].second = walk(states[k].second, 1000u + unsigned(k));
    kDelay = kWalkDelay;
    bool ok = writeDmi(out + "/fire.dmi", states);
    kDelay = "0.5";
    // The same sprites still (each state's first frame): for players who choose simpler fire.
    std::vector<std::pair<std::string, std::vector<Image>>> still;
    for (const auto& [name, frames] : states) still.push_back({name, {frames.front()}});
    ok &= writeDmi(out + "/fire_still.dmi", still);
    ok &= writePng(out + "/fire_light.png", 160, 160, radial(160, {255, 150, 60, 0}, 1.8f, 255));
    Image spark(9);
    for (int i = 0; i < 9; i++) spark[i] = {255, 255, 255, uint8_t(i % 3 == 1 || i / 3 == 1 ? 255 : 140)};
    ok &= writePng(out + "/spark.png", 3, 3, spark);
    ok &= writePng(out + "/smoke.png", 32, 32, radial(32, {255, 255, 255, 0}, 1.6f, 200));
    // Corner weights at each pixel's centre, rows from the top; rounding error goes to the north-east weight.
    Image lighting(32 * 32);
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 32; x++) {
            float u = (x + 0.5f) / 32, v = (31 - y + 0.5f) / 32;  // v up
            lighting[size_t(y) * 32 + x] = {uint8_t(std::lround((1 - u) * (1 - v) * 255)), uint8_t(std::lround(u * (1 - v) * 255)),
                                            uint8_t(std::lround((1 - u) * v * 255)), 255};
        }
    ok &= writePng(out + "/lighting.png", 32, 32, lighting);
    ok &= writePng(out + "/glow.png", 160, 160, radial(160, {255, 255, 255, 0}, 1.6f, 255));
    ok &= writePng(out + "/white.png", 32, 32, Image(32 * 32, Px{255, 255, 255, 255}));
    Image lamp(32 * 32);
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 32; x++) {
            float d = std::hypot(x + 0.5f - 16, y + 0.5f - 16);
            Px& p = lamp[size_t(y) * 32 + x];
            if (d < 3.5f) p = {255, 255, 255, 255};                              // bulb
            else if (d < 5) p = {235, 235, 235, uint8_t(255 * (5 - d) / 1.5f)};  // its edge
            else if (d < 7.5f) p = {70, 72, 80, 255};                            // the metal ring
            else if (d < 8.5f) p = {30, 30, 34, uint8_t(255 * (8.5f - d))};
        }
    ok &= writePng(out + "/lamp.png", 32, 32, lamp);
    Image air(14 * 3);
    for (int y = 0; y < 3; y++)
        for (int x = 0; x < 14; x++) {
            float along = 1 - std::abs(x + 0.5f - 7) / 7, across = y == 1 ? 1 : 0.35f;
            air[size_t(y) * 14 + x] = {255, 255, 255, uint8_t(255 * along * across)};
        }
    ok &= writePng(out + "/air.png", 14, 3, air);
    ok &= writePng(out + "/vapor.png", 48, 48, radial(48, {255, 255, 255, 0}, 1.4f, 235));
    ok &= writeDmi(out + "/steam.dmi", {{"steam", steamFrames(77)}}, 48, 64);
    // Sparks and smoke over a hot tile, pre-baked loops in place of BYOND particles.
    // Four spark variants and three smoke ones, each with its own random sparks and puffs, so no two hot tiles match.
    std::vector<std::pair<std::string, std::vector<Image>>> sparks, smoke;
    for (int v = 0; v < 4; v++) sparks.push_back({"sparks_" + std::to_string(v), sparkFrames(91 + v * 17)});
    for (int v = 0; v < 3; v++) smoke.push_back({"smoke_" + std::to_string(v), steamFrames(93 + v * 13, Px{46, 40, 37, 255}, 64, 112, 6)});
    ok &= writeDmi(out + "/sparks.dmi", sparks, 64, 96);
    ok &= writeDmi(out + "/smoke.dmi", smoke, 64, 112);
    Image bubble(16 * 16);
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x++) {
            float d = std::hypot(x + 0.5f - 8, y + 0.5f - 8);
            float ring = std::max(0.f, 1 - std::abs(d - 5.5f) / 1.1f);
            float fill = d < 5.5f ? 0.16f : 0;
            float shine = std::max(0.f, 1 - std::hypot(x + 0.5f - 6, y + 0.5f - 5.5f) / 1.6f);  // upper left
            float a = std::min(1.f, std::max(ring * 0.9f, fill) + shine);
            bubble[size_t(y) * 16 + x] = {255, 255, 255, uint8_t(255 * a)};
        }
    ok &= writePng(out + "/bubble.png", 16, 16, bubble);
    Image dropBlood(16 * 16);
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x++) {
            float d = std::hypot(x + 0.5f - 8, y + 0.5f - 8);
            dropBlood[size_t(y) * 16 + x] = {255, 255, 255, uint8_t(255 * std::clamp((5.f - d) / 1.5f, 0.f, 1.f))};
        }
    ok &= writePng(out + "/droplet_blood.png", 16, 16, dropBlood);
    // Blood: one pixel for body blood, a soft blob for floor pools (the plane thresholds them), a 2x2 airborne drop,
    // the stains, and the bullet's tracer (32x32, a streak pointing east, white-hot head, yellow tail).
    ok &= writePng(out + "/px.png", 1, 1, Image(1, Px{255, 255, 255, 255}));
    ok &= writePng(out + "/pool_blob.png", 8, 8, radial(8, {255, 255, 255, 0}, 1.1f, 255));
    ok &= writePng(out + "/blood_drop.png", 2, 2, Image(4, Px{255, 255, 255, 255}));
    ok &= writeDmi(out + "/blood_stains.dmi", bloodStains(), 16, 16);
    Image tracer(32 * 32);
    for (int x = 4; x < 28; x++) {
        float t = (x - 4) / 23.f;  // 0 tail .. 1 head
        tracer[size_t(15) * 32 + x] = {255, uint8_t(200 + 55 * t), uint8_t(90 + 165 * t), uint8_t(40 + 215 * t)};
        if (t > 0.7f) tracer[size_t(16) * 32 + x] = {255, 230, 160, uint8_t(120 * t)};
    }
    ok &= writePng(out + "/tracer.png", 32, 32, tracer);
    // A sword lying on the floor (and held, smaller): a steel blade from the bottom-left to the top-right with a bright
    // edge, a brass cross-guard and a leather grip.
    Image sword(32 * 32);
    auto sp = [&](int x, int y, Px c) {
        if (x >= 0 && x < 32 && y >= 0 && y < 32) sword[size_t(31 - y) * 32 + x] = c;
    };
    for (int t = 0; t < 19; t++) {                    // the blade, 2 px wide along the diagonal
        sp(10 + t, 10 + t, {200, 206, 214, 255});
        sp(11 + t, 10 + t, {150, 156, 166, 255});
        if (t > 1) sp(10 + t, 11 + t, {235, 240, 248, 255});  // its edge catches the light
    }
    sp(29, 29, {235, 240, 248, 255});
    for (int k = -3; k <= 3; k++) sp(9 + k, 9 - k, {196, 160, 70, 255});  // cross-guard
    for (int t = 1; t <= 5; t++) sp(9 - t, 9 - t, {104, 64, 36, 255}), sp(10 - t, 9 - t, {84, 50, 28, 255});  // grip
    sp(3, 3, {196, 160, 70, 255});                     // pommel
    ok &= writePng(out + "/sword.png", 32, 32, sword);
    // Cut masks for a dynamic cut (BYOND's alpha filter): 96x96, mask k opaque on the side away from the direction
    // k * 22.5 degrees (anticlockwise from east, y up), through the centre. The game shifts one so its edge runs through
    // the cut: the stump keeps the opaque side, the falling piece the other (the filter inverted).
    std::vector<std::pair<std::string, std::vector<Image>>> masks;
    for (int k = 0; k < 16; k++) {
        float a = k * 3.14159265f / 8, nx = std::cos(a), ny = std::sin(a);
        Image m(96 * 96);
        for (int y = 0; y < 96; y++)
            for (int x = 0; x < 96; x++) {
                float d = (x + 0.5f - 48) * nx + (95 - y + 0.5f - 48) * ny;  // rows from the top; y up
                m[size_t(y) * 96 + x] = {255, 255, 255, uint8_t(d <= 0 ? 255 : 0)};
            }
        masks.push_back({std::to_string(k), {m}});
    }
    ok &= writeDmi(out + "/cutmask.dmi", masks, 96, 96);
    if (!ok) std::fprintf(stderr, "icons: could not write into %s\n", out.c_str());
    return ok ? 0 : 1;
}
