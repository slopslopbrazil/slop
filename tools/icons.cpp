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
// icons/energy.png     16x16 an energy droplet (the powers' fluid; tinted red, blue or purple in game).
// icons/holemask.dmi   96x96 masks with a hole of radius 2..40: where the erasing sphere took a body.
// icons/field_lines.dmi 96x96 looping force-field streaks, "out" and "in".
// icons/sukuna_finger.png, slash.png, cleave_mark.png, flame_bow.dmi, flame_arrow.dmi, shock_ring.png: Sukuna's.
// icons/orb_hole.dmi   96x96 Hollow Purple's black hole: horizon, photon ring, turning accretion arms.
// icons/orb_core.png   64x64 a power's solid core (tinted in game).
// icons/limitless.png  32x32 the item that gives the powers.
// icons/nextbot_face.png 64x64 the nextbot's placeholder face (icons/nextbot.png, if supplied, is used instead).
// icons/grass.dmi      32x32 four grass variants for the open field.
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
    // The powers. An energy droplet: 16x16, a white-hot middle in a soft halo (tinted and added in game).
    {
        Image e(16 * 16);
        for (int y = 0; y < 16; y++)
            for (int x = 0; x < 16; x++) {
                float d = std::hypot(x + 0.5f - 8, y + 0.5f - 8) / 6.5f;
                float a = std::clamp(1 - d, 0.f, 1.f);
                e[size_t(y) * 16 + x] = {255, 255, 255, uint8_t(255 * std::pow(a, 1.3f))};
            }
        ok &= writePng(out + "/energy.png", 16, 16, e);
    }
    // Hole masks for the erasing sphere (alpha filter): 96x96, opaque but for a disc of radius r (state "r", 2..40)
    // in the middle: the limb keeps all but the disc.
    {
        std::vector<std::pair<std::string, std::vector<Image>>> holes;
        for (int r = 2; r <= 40; r += 2) {
            Image m(96 * 96);
            for (int y = 0; y < 96; y++)
                for (int x = 0; x < 96; x++) {
                    float d = std::hypot(x + 0.5f - 48, y + 0.5f - 48);
                    m[size_t(y) * 96 + x] = {255, 255, 255, uint8_t(d < r ? 0 : 255)};
                }
            holes.push_back({std::to_string(r), {m}});
        }
        ok &= writeDmi(out + "/holemask.dmi", holes, 96, 96);
    }
    // Force-field lines: faint streaks round a field, looping. "out": streaming out from the middle (Infinity); "in":
    // streaming in, curving (Blue's vortex). 96x96, 12 frames.
    {
        std::vector<std::pair<std::string, std::vector<Image>>> lines;
        for (int dir = 0; dir < 2; dir++) {
            std::mt19937 r(700 + dir);
            std::uniform_real_distribution<float> u(0, 1);
            struct L { float a, phase, len; };
            std::vector<L> ls;
            // Crisp 1 px lines (no fading blur along them, only at their two ends), 24 of them, shooting out from the
            // middle (or, "in", curving into it), each at its own point of the loop.
            for (int k = 0; k < 24; k++) ls.push_back({k * 6.2832f / 24 + u(r) * 0.2f, u(r), 9 + u(r) * 9});
            std::vector<Image> frames;
            for (int f = 0; f < 12; f++) {
                Image img(96 * 96);
                for (const L& l : ls) {
                    float t = std::fmod(l.phase + f / 12.f, 1.f);
                    float rad = dir == 0 ? 14 + t * 32 : 46 - t * 32;  // out: 14 -> 46; in: 46 -> 14
                    float life = std::min(1.f, std::min(t, 1 - t) * 6);  // in and out over the first and last sixth
                    for (float s = 0; s < l.len; s += 0.35f) {
                        float rr = rad + (dir == 0 ? -s : s), a = l.a + (dir == 1 ? (46 - rr) * 0.03f : 0);
                        if (rr < 12 || rr > 47) continue;
                        int x = int(std::lround(48 + std::cos(a) * rr)), y = int(std::lround(48 + std::sin(a) * rr));
                        float end = std::min(1.f, std::min(s, l.len - s) / 2);  // the ends taper over 2 px
                        Px& p = img[size_t(95 - y) * 96 + x];
                        p = {255, 255, 255, uint8_t(std::max<int>(p.a, int(235 * life * (0.4f + 0.6f * end))))};
                    }
                }
                frames.push_back(std::move(img));
            }
            lines.push_back({dir == 0 ? "out" : "in", frames});
        }
        const char* saved = kDelay;
        kDelay = "0.6";
        ok &= writeDmi(out + "/field_lines.dmi", lines, 96, 96);
        kDelay = saved;
    }
    // An orb's core: a solid disc with a soft rim (tinted in game), so a power's middle is a solid colour and only its
    // outside is loose energy. 64x64, opaque to radius 18, fading out by 30.
    {
        Image c(64 * 64);
        for (int y = 0; y < 64; y++)
            for (int x = 0; x < 64; x++) {
                float d = std::hypot(x + 0.5f - 32, y + 0.5f - 32);
                float a = std::clamp((30 - d) / 12, 0.f, 1.f);
                float lift = std::clamp(1 - d / 14, 0.f, 1.f) * 0.5f;  // a brighter heart
                c[size_t(y) * 64 + x] = {uint8_t(200 + 55 * lift), uint8_t(200 + 55 * lift), uint8_t(200 + 55 * lift), uint8_t(255 * a)};
            }
        ok &= writePng(out + "/orb_core.png", 64, 64, c);
    }
    // Hollow Purple's middle: a black hole. A black event horizon (radius 18), a thin bright photon ring round it, and
    // purple accretion arms spiralling round that out to 44 px, turning over the 16 frames. 96x96, baked colours.
    {
        std::vector<Image> frames;
        for (int f = 0; f < 16; f++) {
            Image img(96 * 96);
            float phase = f * 6.28318f / 16;
            for (int y = 0; y < 96; y++)
                for (int x = 0; x < 96; x++) {
                    float dx = x + 0.5f - 48, dy = y + 0.5f - 48, r = std::hypot(dx, dy), th = std::atan2(dy, dx);
                    float R = 0, G = 0, B = 0, A = 0;
                    // the accretion disc: two spiral arms, brighter near the ring
                    if (r > 19 && r < 46) {
                        float arm = 0.5f + 0.5f * std::cos(2 * th - 0.22f * r + phase);
                        float fall = std::pow(std::clamp((46 - r) / 24, 0.f, 1.f), 1.5f);
                        float a = fall * (0.35f + 0.65f * arm * arm);
                        float hot = std::clamp((30 - r) / 10, 0.f, 1.f);  // inner disc hotter: toward pink-white
                        R = 150 + 90 * hot, G = 40 + 120 * hot * arm, B = 255;
                        A = a;
                    }
                    // the photon ring: a thin bright ring hugging the horizon
                    float ring = std::exp(-((r - 20.5f) * (r - 20.5f)) / 1.6f);
                    if (ring > 0.02f) {
                        float w = std::clamp(ring, 0.f, 1.f);
                        R = R * (1 - w) + 250 * w, G = G * (1 - w) + 225 * w, B = B * (1 - w) + 255 * w;
                        A = std::max(A, w);
                    }
                    // the horizon: black, over everything inside it, with a soft 1.5 px edge
                    float hole = std::clamp((19.5f - r) / 1.5f, 0.f, 1.f);
                    if (hole > 0) {
                        R *= 1 - hole, G *= 1 - hole, B *= 1 - hole;
                        A = std::max(A, hole);
                    }
                    img[size_t(95 - y) * 96 + x] = {uint8_t(std::clamp(R, 0.f, 255.f)), uint8_t(std::clamp(G, 0.f, 255.f)),
                                                    uint8_t(std::clamp(B, 0.f, 255.f)), uint8_t(255 * std::clamp(A, 0.f, 1.f))};
                }
            frames.push_back(std::move(img));
        }
        const char* saved = kDelay;
        kDelay = "0.5";
        ok &= writeDmi(out + "/orb_hole.dmi", {{"hole", frames}}, 96, 96);
        kDelay = saved;
    }
    // ---- Sukuna ----
    // Sukuna's Finger: a withered, grey-brown finger lying on its side (knuckle creases, a black nail), 32x32.
    {
        Image f(32 * 32);
        auto put = [&](int x, int y, Px c) { if (x >= 0 && y >= 0 && x < 32 && y < 32) f[size_t(y) * 32 + x] = c; };
        for (int x = 6; x <= 26; x++) {
            float t = (x - 6) / 20.f;
            float mid = 17 + std::sin(t * 3.1f) * 2.2f;           // a slight curl
            float half = 3.2f - 0.9f * t + (std::abs(x - 13) < 1 || std::abs(x - 20) < 1 ? 0.5f : 0);  // knuckles swell
            for (int y = int(mid - half - 1); y <= int(mid + half + 1); y++) {
                float d = std::abs(y + 0.5f - mid) / half;
                if (d > 1.05f) continue;
                float shade = 0.75f + 0.25f * (1 - d) - (y + 0.5f > mid ? 0.15f * d : 0);
                Px c{uint8_t(150 * shade), uint8_t(118 * shade), uint8_t(98 * shade), 255};
                if (d > 0.85f) c = {70, 45, 40, 255};                                  // outline
                if ((x == 13 || x == 20) && d < 0.8f && y % 2) c = {95, 65, 55, 255};  // creases
                if (x >= 24 && y + 0.5f < mid) c = {25, 18, 20, 255};                 // the black nail
                put(x, y, c);
            }
        }
        for (int y = 14; y <= 20; y++) put(5, y, {120, 40, 40, 255});  // the torn end, raw
        ok &= writePng(out + "/sukuna_finger.png", 32, 32, f);
    }
    // A slash: a lens of white-hot light with a red glow round it, 256x24 (stretched and turned in game).
    {
        Image sl(256 * 24);
        for (int y = 0; y < 24; y++)
            for (int x = 0; x < 256; x++) {
                float t = (x + 0.5f) / 256, w = std::sqrt(std::max(0.f, 1 - (2 * t - 1) * (2 * t - 1)));  // lens
                float d = std::abs(y + 0.5f - 12) / 12;
                float core = std::clamp((w * 0.22f - d) / 0.06f, 0.f, 1.f);
                float glow = std::exp(-(d * d) / (0.08f * w * w + 0.002f)) * w;
                float a = std::max(core, glow * 0.8f);
                float wr = 255, wg = 40 + 215 * core, wb = 50 + 205 * core;
                sl[size_t(y) * 256 + x] = {uint8_t(wr), uint8_t(wg), uint8_t(wb), uint8_t(255 * std::clamp(a, 0.f, 1.f))};
            }
        ok &= writePng(out + "/slash.png", 256, 24, sl);
    }
    // Cleave's mark: a net of thin red lines over a body, 64x64, brightest in the middle.
    {
        Image m(64 * 64);
        for (int y = 0; y < 64; y++)
            for (int x = 0; x < 64; x++) {
                float cx = x + 0.5f - 32, cy = y + 0.5f - 32, r = std::hypot(cx, cy);
                float fade = std::clamp(1 - r / 31, 0.f, 1.f);
                float a = 0;
                for (float ang : {0.3f, 1.35f, 2.4f}) {  // three sets of parallel lines, crossing
                    float u = cx * std::cos(ang) + cy * std::sin(ang);
                    float k = std::abs(std::fmod(std::abs(u) + 5, 10.f) - 5);
                    a = std::max(a, std::clamp(1 - k / 0.8f, 0.f, 1.f));
                }
                m[size_t(y) * 64 + x] = {255, 50, 60, uint8_t(255 * a * fade)};
            }
        ok &= writePng(out + "/cleave_mark.png", 64, 64, m);
    }
    // Divine Flame: a bow of fire (an arc, its string, a nocked arrow), 64x64, facing east; and the loosed arrow, 64x16.
    // 4 frames each of flicker.
    {
        std::vector<Image> bow, arrow, arcs, nocked;
        for (int f = 0; f < 4; f++) {
            std::mt19937 r(900 + f);
            std::uniform_real_distribution<float> u(0, 1);
            Image b(64 * 64), a(64 * 16), arc(64 * 64), nock(64 * 64);
            auto flame = [&](Image& img, int W, int H, float x, float y, float rad, float heat) {
                for (int yy = int(y - rad - 1); yy <= int(y + rad + 1); yy++)
                    for (int xx = int(x - rad - 1); xx <= int(x + rad + 1); xx++) {
                        if (xx < 0 || yy < 0 || xx >= W || yy >= H) continue;
                        float d = std::hypot(xx + 0.5f - x, yy + 0.5f - y) / rad;
                        if (d > 1) continue;
                        float h = heat * (1 - d);
                        Px c{255, uint8_t(std::clamp(60 + 200 * h, 0.f, 255.f)), uint8_t(std::clamp(255 * (h - 0.6f) * 2, 0.f, 255.f)),
                             uint8_t(std::clamp(255 * (1.3f - d), 0.f, 255.f))};
                        Px& p = img[size_t(yy) * W + xx];
                        if (c.a > p.a || c.g > p.g) p = c;
                    }
            };
            for (float t = -1; t <= 1; t += 0.04f) {  // the bow: an arc bulging forward (east), from top to bottom
                float x = 30 + 14 * std::cos(t * 1.25f) - 2, y = 32 + 26 * std::sin(t * 1.25f);
                float jx = u(r) - 0.5f, rad = 2.2f + u(r) * 1.4f, heat = 0.8f + 0.2f * u(r);
                flame(b, 64, 64, x + jx, y, rad, heat);
                flame(arc, 64, 64, x + jx, y, rad, heat);  // the arc alone: the string and the arrow are drawn apart
            }
            for (float x = 0; x <= 40; x += 1.0f)  // the nocked arrow alone: its tail at x 0, its head at 34..40
                flame(nock, 64, 64, x, 32 + (u(r) - 0.5f) * 0.8f, x > 33 ? 3.2f : 1.5f, x > 33 ? 1.15f : 0.85f);
            for (float t = 0; t <= 1; t += 0.05f) {  // the string, drawn back to the nock
                float yTop = 32 + 26 * std::sin(1.25f), x0 = 30 + 14 * std::cos(1.25f) - 2;
                flame(b, 64, 64, x0 + (16 - x0) * (1 - std::abs(2 * t - 1)), yTop + (32 - 26 * std::sin(1.25f) - yTop) * t, 1.1f, 0.6f);
            }
            for (float x = 14; x <= 60; x += 1.2f)  // the arrow, nocked, hottest at its head
                flame(b, 64, 64, x, 32 + (u(r) - 0.5f) * 0.8f, x > 52 ? 3.2f : 1.6f, x > 52 ? 1.1f : 0.85f);
            for (float x = 2; x <= 62; x += 1.0f) {  // the loose arrow: a streak, a hot head, a ragged tail
                float tail = (62 - x) / 60;
                flame(a, 64, 16, x, 8 + (u(r) - 0.5f) * 2 * tail, x > 52 ? 4.f : 1.4f + 2.2f * tail * u(r), x > 52 ? 1.2f : 0.9f - 0.4f * tail);
            }
            bow.push_back(std::move(b)), arrow.push_back(std::move(a)), arcs.push_back(std::move(arc)), nocked.push_back(std::move(nock));
        }
        const char* saved = kDelay;
        kDelay = "0.6";
        ok &= writeDmi(out + "/flame_bow.dmi", {{"bow", bow}, {"arc", arcs}, {"nocked", nocked}}, 64, 64);
        ok &= writeDmi(out + "/flame_arrow.dmi", {{"arrow", arrow}}, 64, 16);
        kDelay = saved;
    }
    // A shock ring: a thin bright ring, 128x128 (scaled up and faded in game).
    {
        Image ring(128 * 128);
        for (int y = 0; y < 128; y++)
            for (int x = 0; x < 128; x++) {
                float r = std::hypot(x + 0.5f - 64, y + 0.5f - 64);
                float a = std::exp(-((r - 58) * (r - 58)) / 10) + 0.25f * std::exp(-((r - 52) * (r - 52)) / 40);
                ring[size_t(y) * 128 + x] = {255, 230, 200, uint8_t(255 * std::clamp(a, 0.f, 1.f))};
            }
        ok &= writePng(out + "/shock_ring.png", 128, 128, ring);
    }
    // The Limitless item: a purple orb with a bright core and a faint ring, on the ground.
    {
        Image it(32 * 32);
        for (int y = 0; y < 32; y++)
            for (int x = 0; x < 32; x++) {
                float d = std::hypot(x + 0.5f - 16, y + 0.5f - 16);
                float core = std::clamp(1 - d / 9, 0.f, 1.f), ring = std::max(0.f, 1 - std::abs(d - 12) / 1.2f);
                float a = std::max(core, ring * 0.7f);
                if (a <= 0) continue;
                float w = core * core;  // white in the middle
                it[size_t(y) * 32 + x] = {uint8_t(170 + 85 * w), uint8_t(70 + 185 * w), uint8_t(255), uint8_t(255 * a)};
            }
        ok &= writePng(out + "/limitless.png", 32, 32, it);
    }
    // The nextbot's placeholder picture (icons/nextbot.png replaces it): a flat cut-out face, 64x64. A pale disc with a
    // white cut-out border, two big black eyes with pinprick pupils, and a wide dark grin full of teeth.
    {
        constexpr int S = 64;
        Image nb(S * S);
        for (int y = 0; y < S; y++)
            for (int x = 0; x < S; x++) {
                float fx = x + 0.5f - 32, fy = 32 - (y + 0.5f);  // y up
                float r = std::hypot(fx, fy * 0.92f);
                if (r > 31) continue;
                Px c = r > 28.5f ? Px{250, 250, 250, 255} : r > 27 ? Px{40, 30, 30, 255} : Px{232, 214, 196, 255};
                if (r <= 27) {
                    float shade = 1 - 0.18f * std::clamp((r - 14) / 13, 0.f, 1.f);  // darker toward the rim
                    c = {uint8_t(c.r * shade), uint8_t(c.g * shade), uint8_t(c.b * shade), 255};
                    for (int s = -1; s <= 1; s += 2) {  // the eyes: tall black ovals, a white pinprick high in each
                        float ex = (fx - s * 10) / 6.5f, ey = (fy - 7) / 9.f;
                        if (ex * ex + ey * ey <= 1) c = {8, 6, 8, 255};
                        float px = fx - s * 10 - s * 1.5f, py = fy - 10;
                        if (px * px + py * py <= 2.2f) c = {255, 255, 255, 255};
                    }
                    // The grin: between two arcs below the eyes, teeth as white columns with dark gaps.
                    float top = -6 - 0.012f * fx * fx * 1.6f, bottom = -10 - 0.028f * (400 - fx * fx);
                    if (std::abs(fx) < 20 && fy < top && fy > bottom) {
                        bool gap = int(std::floor(fx + 40)) % 4 == 0;
                        bool mid = std::abs(fy - (top + bottom) / 2) < 0.9f;  // where the rows of teeth meet
                        c = gap || mid ? Px{60, 10, 14, 255} : Px{246, 242, 228, 255};
                    }
                }
                nb[size_t(y) * S + x] = c;
            }
        ok &= writePng(out + "/nextbot_face.png", S, S, nb);
    }
    // Grass for the open field: four variants of a mottled green ground with blades and the odd flower, so a field of
    // them does not tile visibly.
    {
        std::vector<std::pair<std::string, std::vector<Image>>> grass;
        for (int v = 0; v < 4; v++) {
            std::mt19937 r(500 + v);
            std::uniform_real_distribution<float> u(0, 1);
            Image g(32 * 32);
            for (int y = 0; y < 32; y++)
                for (int x = 0; x < 32; x++) {
                    // Low-frequency mottling (wrapping so tiles join) plus per-pixel noise.
                    float m = 0.5f + 0.25f * std::sin((x + v * 7) * 6.2832f / 32) * std::cos((y + v * 3) * 6.2832f / 16) +
                              0.15f * u(r);
                    g[size_t(y) * 32 + x] = {uint8_t(46 + 26 * m), uint8_t(92 + 46 * m), uint8_t(38 + 16 * m), 255};
                }
            for (int b = 0; b < 26; b++) {  // blades: 2-3 px strokes, lighter
                int x = int(u(r) * 32), y = int(u(r) * 30), len = 2 + int(u(r) * 2);
                for (int k = 0; k < len; k++) g[size_t((y + k) % 32) * 32 + (x + (k == len - 1 && u(r) < 0.5f ? 1 : 0)) % 32] = {96, 168, 70, 255};
            }
            if (u(r) < 0.6f) {  // a flower
                int x = 2 + int(u(r) * 28), y = 2 + int(u(r) * 28);
                Px petal = u(r) < 0.5f ? Px{238, 226, 120, 255} : Px{220, 160, 230, 255};
                g[size_t(y) * 32 + x] = {250, 240, 200, 255};
                g[size_t(y) * 32 + x - 1] = petal, g[size_t(y) * 32 + x + 1] = petal;
                g[size_t(y - 1) * 32 + x] = petal, g[size_t(y + 1) * 32 + x] = petal;
            }
            grass.push_back({std::to_string(v), {g}});
        }
        ok &= writeDmi(out + "/grass.dmi", grass, 32, 32);
    }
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
