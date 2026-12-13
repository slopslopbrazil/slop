#!/usr/bin/env python3
"""Builds icons/body.dmi (front, 13 parts) and icons/body_no.dmi (front, 3 pieces for the NO. screen: the lower body,
the upper body (chest, arms and hands as one, so they move as shoulders) and the head) from a human sprite set
(a folder of DMI-style PNG states, human_old: male, standing; _d2 faces the viewer), and icons/glasses.png: round glasses drawn at
4x the sprite's resolution (128x128 for its 32x32), which the game scales down onto the head, so their lines are a
quarter of a sprite pixel thick; and icons/body_no_hd.dmi: the NO. pieces at 4x (each sprite pixel a 4x4 block), each
with a hard dark outline one 4x pixel wide and the head wearing the 4x glasses, so the outline and glasses stay thin
when the game scales them up.

- The front legs are split at the knee (y 7, up from the bottom) into thigh and calf.
- The source has a small red mark at the crotch; it is painted with the skin colour beside it.
- The glasses are a part of their own that the game turns with the head, so they move with it in every animation.
- The head is bald. Hair is its own part: icons/hair.dmi (every head-hair style in the sprite set's
  human_face folder, facing the viewer, at the sprite's size) and icons/hair_hd.dmi (the same at 4x with the
  white outline, for the NO. screen); the game turns it with the head.
- The NO. pieces' outline is white.

usage: build_body.py PATH/TO/human_old   (human_face is looked for beside it)
"""
import os, re, struct, sys, zlib

sys.path.insert(0, os.path.dirname(__file__))
from pngio import read_png

NONE = (0, 0, 0, 0)
FRAME = (35, 35, 40, 255)      # glasses frame
OUTLINE = (255, 255, 255, 255)  # the NO. pieces' outline
# The face states that are not hair on the head: facial hair, eyes, mouths, make-up, scars, expressions and so on.
NOT_HAIR = re.compile(r"^(facial_|eyes|lips_|mouth|2?f?bodyhair|f?burnface|blush|eyebrows|eyeshad|f?heterochromia|"
                      r"flipstick|lipstick|l_eye_dam|r_eye_dam|greatbrows|fangs|blank|none|bald$|scar\d|warpaint|"
                      r"Stubble|joyful|painful)")


def save_dmi(path, parts, size=32, columns=None):
    """A .dmi: one frame per state, left to right in rows of `columns` (BYOND reads them in that order)."""
    names = list(parts)
    cols = columns or len(names)
    nrows = (len(names) + cols - 1) // cols
    blank = [(0, 0, 0, 0)] * size
    rows = []
    for r in range(nrows):
        for y in range(size):
            line = b""
            for c in range(cols):
                i = r * cols + c
                line += b"".join(bytes(p) for p in (parts[names[i]][y] if i < len(names) else blank))
            rows.append(b"\0" + line)
    desc = "# BEGIN DMI\nversion = 4.0\n\twidth = %d\n\theight = %d\n" % (size, size)
    desc += "".join('state = "%s"\n\tdirs = 1\n\tframes = 1\n' % n for n in names) + "# END DMI\n"
    ch = lambda t, d: struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + ch(b"IHDR", struct.pack(">IIBBBBB", size * cols, size * nrows, 8, 6, 0, 0, 0))
                + ch(b"zTXt", b"Description\x00\x00" + zlib.compress(desc.encode()))
                + ch(b"IDAT", zlib.compress(b"".join(rows))) + ch(b"IEND", b""))


def glasses():
    """Round glasses at 4x resolution over the eyes (the head spans x 11-19, y 22-28 in the 32x32 sprite): two rims
    1 px thick at this scale (a quarter of a sprite pixel), clear inside, a bridge and the temples, without
    anti-aliasing."""
    from pngio import write_png
    S = 4
    img = [[NONE] * (32 * S) for _ in range(32 * S)]
    def dot(x, y):  # x, y in this image's pixels, y up
        if 0 <= x < 32 * S and 0 <= y < 32 * S:
            img[32 * S - 1 - y][x] = FRAME
    for cx in (13 * S, 18 * S):           # lens centres: x 13 and 18, y 25 in sprite pixels
        cy, r = 25 * S, 1.9 * S
        for y in range(cy - 12, cy + 12):
            for x in range(cx - 12, cx + 12):
                d = ((x + 0.5 - cx) ** 2 + (y + 0.5 - cy) ** 2) ** 0.5
                if r - 0.5 <= d < r + 0.5:
                    dot(x, y)
    for x in range(int(13 * S + 1.9 * S), int(18 * S - 1.9 * S) + 1):  # the bridge
        dot(x, 25 * S)
    for x in range(int(13 * S - 1.9 * S) - 5, int(13 * S - 1.9 * S)):  # the temples, out to the head's sides
        dot(x, 25 * S)
    for x in range(int(18 * S + 1.9 * S) + 1, int(18 * S + 1.9 * S) + 6):
        dot(x, 25 * S)
    write_png("icons/glasses.png", img)
    # And at the sprite's own size, for when the body is drawn unscaled: 4x4 rims of single pixels.
    small = [[NONE] * 32 for _ in range(32)]
    def px(x, y):
        small[31 - y][x] = FRAME
    for x0 in (11, 16):
        for dx, dy in [(1, 0), (2, 0), (0, 1), (3, 1), (0, 2), (3, 2), (1, 3), (2, 3)]:
            px(x0 + dx, 23 + dy)
    for x in (10, 15, 20):
        px(x, 25)
    write_png("icons/glasses_small.png", small)


def main():
    src = sys.argv[1]
    load = lambda n, d: [list(r) for r in read_png(os.path.join(src, f"{n}_m_s_f01_{d}.png"))[2]]

    def no_red(px):
        skin = next(p for row in px for p in row if p[3] and p[0] > 200 and p[1] > 120)
        return [[skin if (p[3] and p[0] > 2 * p[1] and p[1] < 80) else p for p in row] for row in px]  # red, not skin

    def only(px, keep):  # keep(x, y-up)
        return [[px[y][x] if px[y][x][3] and keep(x, 31 - y) else NONE for x in range(32)] for y in range(32)]

    def merge(names, d):
        out = [[NONE] * 32 for _ in range(32)]
        for n in names:
            px = load(n, d)
            for y in range(32):
                for x in range(32):
                    if px[y][x][3]:
                        out[y][x] = px[y][x]
        return out

    head = no_red(load("head", "d2"))
    front = {"head": head}
    glasses()
    for n in ["chest", "groin", "r_arm", "l_arm", "r_hand", "l_hand", "r_foot", "l_foot"]:
        front[n] = no_red(load(n, "d2"))
    for s in "rl":
        leg = load(s + "_leg", "d2")
        front[s + "_leg"] = only(leg, lambda x, y: y >= 7)
        front[s + "_calf"] = only(leg, lambda x, y: y < 7)
    order = ["head", "chest", "groin", "r_arm", "l_arm", "r_hand", "l_hand", "r_leg", "l_leg", "r_calf", "l_calf",
             "r_foot", "l_foot"]
    save_dmi("icons/body.dmi", {n: front[n] for n in order})

    save_dmi("icons/body_no.dmi", {
        "lower": no_red(merge(["r_leg", "l_leg", "r_foot", "l_foot", "groin"], "d2")),
        "upper": no_red(merge(["chest", "r_arm", "l_arm", "r_hand", "l_hand"], "d2")),
        "head": head,
    })
    # The NO. pieces at 4x, outlined.
    glasses_px = read_png("icons/glasses.png")[2]
    def hd(px, outline=True, overlay=None):
        out = [[px[y // 4][x // 4] for x in range(128)] for y in range(128)]
        if outline:
            solid = [[p[3] > 0 for p in row] for row in out]
            for y in range(128):
                for x in range(128):
                    if solid[y][x]:
                        continue
                    if any(0 <= y + dy < 128 and 0 <= x + dx < 128 and solid[y + dy][x + dx]
                           for dy in (-1, 0, 1) for dx in (-1, 0, 1)):
                        out[y][x] = OUTLINE
        if overlay:
            for y in range(128):
                for x in range(128):
                    if overlay[y][x][3]:
                        out[y][x] = overlay[y][x]
        return out
    no = {
        "lower": no_red(merge(["r_leg", "l_leg", "r_foot", "l_foot", "groin"], "d2")),
        "upper": no_red(merge(["chest", "r_arm", "l_arm", "r_hand", "l_hand"], "d2")),
        "head": head,
    }
    names = list(no)
    big = {n: hd(no[n], overlay=glasses_px if n == "head" else None) for n in names}
    rows = [b"\0" + b"".join(bytes(big[n][y][x]) for n in names for x in range(128)) for y in range(128)]
    desc = "# BEGIN DMI\nversion = 4.0\n\twidth = 128\n\theight = 128\n"
    desc += "".join('state = "%s"\n\tdirs = 1\n\tframes = 1\n' % n for n in names) + "# END DMI\n"
    ch = lambda t, d: struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
    with open("icons/body_no_hd.dmi", "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + ch(b"IHDR", struct.pack(">IIBBBBB", 128 * len(names), 128, 8, 6, 0, 0, 0))
                + ch(b"zTXt", b"Description\x00\x00" + zlib.compress(desc.encode()))
                + ch(b"IDAT", zlib.compress(b"".join(rows))) + ch(b"IEND", b""))
    # Hair: every head-hair style, at the sprite's size and at 4x outlined.
    face = os.path.join(src, "..", "human_face")
    styles = sorted(f[:-len("_s_f01_d2.png")] for f in os.listdir(face) if f.endswith("_s_f01_d2.png"))
    styles = [n for n in styles if not NOT_HAIR.match(n)]
    hair = {n: [list(r) for r in read_png(os.path.join(face, n + "_s_f01_d2.png"))[2]] for n in styles}
    save_dmi("icons/hair.dmi", hair, 32, 16)
    save_dmi("icons/hair_hd.dmi", {n: hd(hair[n]) for n in styles}, 128, 12)
    with open("icons/hair_styles.txt", "w") as f:
        f.write("\n".join(styles) + "\n")
    print(f"built icons/body.dmi, icons/body_no.dmi, icons/body_no_hd.dmi, icons/glasses.png, icons/glasses_small.png, "
          f"and {len(styles)} hairstyles in icons/hair.dmi and icons/hair_hd.dmi (listed in icons/hair_styles.txt)")


main()
