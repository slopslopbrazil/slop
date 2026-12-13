# Minimal PNG reader/writer (stdlib only): 8-bit palette (with tRNS), RGB and RGBA, all five row filters.
import struct, zlib

def read_png(path):
    d = open(path, "rb").read()
    assert d[:8] == b"\x89PNG\r\n\x1a\n", path
    pos, idat, plte, trns = 8, b"", None, None
    while pos < len(d):
        n = struct.unpack(">I", d[pos:pos + 4])[0]
        t, body = d[pos + 4:pos + 8], d[pos + 8:pos + 8 + n]
        if t == b"IHDR":
            w, h, depth, ctype = struct.unpack(">IIBB", body[:10])
        elif t == b"PLTE": plte = body
        elif t == b"tRNS": trns = body
        elif t == b"IDAT": idat += body
        pos += 12 + n
    assert depth == 8, f"{path}: bit depth {depth}"
    bpp = {3: 1, 2: 3, 6: 4, 0: 1, 4: 2}[ctype]
    raw, stride = zlib.decompress(idat), w * bpp
    rows, prev, i = [], bytearray(stride), 0
    for _ in range(h):
        ft, line = raw[i], bytearray(raw[i + 1:i + 1 + stride]); i += 1 + stride
        for x in range(stride):
            a = line[x - bpp] if x >= bpp else 0
            b = prev[x]; c = prev[x - bpp] if x >= bpp else 0
            if ft == 1: line[x] = (line[x] + a) & 255
            elif ft == 2: line[x] = (line[x] + b) & 255
            elif ft == 3: line[x] = (line[x] + (a + b) // 2) & 255
            elif ft == 4:
                p = a + b - c; pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[x] = (line[x] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append(line); prev = line
    px = []
    for line in rows:
        r = []
        for x in range(w):
            if ctype == 3:
                k = line[x]; rgb = plte[k * 3:k * 3 + 3]
                r.append((rgb[0], rgb[1], rgb[2], trns[k] if trns and k < len(trns) else 255))
            elif ctype == 6: r.append(tuple(line[x * 4:x * 4 + 4]))
            elif ctype == 2: r.append(tuple(line[x * 3:x * 3 + 3]) + (255,))
            elif ctype == 0: r.append((line[x],) * 3 + (255,))
            else: r.append((line[x * 2],) * 3 + (line[x * 2 + 1],))
        px.append(r)
    return w, h, px  # px[y][x], y from the top

def write_png(path, px):
    h, w = len(px), len(px[0])
    raw = b"".join(b"\0" + b"".join(bytes(p) for p in row) for row in px)
    ch = lambda t, dd: struct.pack(">I", len(dd)) + t + dd + struct.pack(">I", zlib.crc32(t + dd) & 0xffffffff)
    open(path, "wb").write(b"\x89PNG\r\n\x1a\n" + ch(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) + ch(b"IDAT", zlib.compress(raw)) + ch(b"IEND", b""))
