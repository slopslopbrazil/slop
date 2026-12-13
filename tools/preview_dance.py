#!/usr/bin/env python3
"""Draws a strip of a converted dance's poses (PNG), applying each part's matrix to icons/body.dmi as BYOND would.
usage: preview_dance.py DANCE.json OUT.png [count] [scale]"""
import json, struct, sys, zlib

def read_dmi(path):
    d = open(path, "rb").read()
    pos, idat, w = 8, b"", 0
    while pos < len(d):
        n = struct.unpack(">I", d[pos:pos + 4])[0]
        t, body = d[pos + 4:pos + 8], d[pos + 8:pos + 8 + n]
        if t == b"IHDR": w = struct.unpack(">I", body[:4])[0]
        if t == b"IDAT": idat += body
        if t == b"zTXt": desc = zlib.decompress(body[body.index(b"\0") + 2:]).decode()
        pos += 12 + n
    raw, stride = zlib.decompress(idat), w * 4 + 1
    names = [l.split('"')[1] for l in desc.splitlines() if l.startswith("state")]
    parts = {}
    for i, nm in enumerate(names):  # pixel (x, y up) -> rgba
        parts[nm] = {(x, 31 - y): tuple(raw[y * stride + 1 + (i * 32 + x) * 4: y * stride + 5 + (i * 32 + x) * 4])
                     for y in range(32) for x in range(32)}
    return parts

def main():
    dance = json.load(open(sys.argv[1]))
    count = int(sys.argv[3]) if len(sys.argv) > 3 else 12
    S = int(sys.argv[4]) if len(sys.argv) > 4 else 4
    parts = read_dmi("icons/body.dmi")
    order = ["r_leg", "l_leg", "r_calf", "l_calf", "r_foot", "l_foot", "groin", "chest", "head", "r_arm", "l_arm", "r_hand", "l_hand"]
    frames = dance["frames"]
    picks = [frames[i * len(frames) // count] for i in range(count)]
    W, H = 48, 48  # each cell, sprite pixels: room for the body moving and turning
    img = [[(40, 40, 40, 255)] * (W * count) for _ in range(H)]
    for c, fr in enumerate(picks):
        for nm in order:
            a, b, cc, d, e, f = fr[nm]
            det = a * e - b * d
            for py in range(H):
                for px in range(W):
                    # output point about the icon centre -> source point by the inverse matrix
                    X, Y = px - W / 2 + 0.5, (H - 1 - py) - H / 2 + 0.5 + 8
                    sx = (e * (X - cc) - b * (Y - f)) / det
                    sy = (-d * (X - cc) + a * (Y - f)) / det
                    ix, iy = int(sx + 16), int(sy + 16)
                    p = parts[nm].get((ix, iy))
                    if p and p[3]:
                        img[py][c * W + px] = p
    rows = [b"\0" + b"".join(bytes(img[y // S][x // S]) for x in range(W * count * S)) for y in range(H * S)]
    ch = lambda t, dd: struct.pack(">I", len(dd)) + t + dd + struct.pack(">I", zlib.crc32(t + dd) & 0xffffffff)
    open(sys.argv[2], "wb").write(b"\x89PNG\r\n\x1a\n" + ch(b"IHDR", struct.pack(">IIBBBBB", W * count * S, H * S, 8, 6, 0, 0, 0)) + ch(b"IDAT", zlib.compress(b"".join(rows))) + ch(b"IEND", b""))

main()
