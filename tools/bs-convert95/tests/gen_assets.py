#!/usr/bin/env python3
"""Generate synthetic, non-proprietary texture pages + a manifest for a test data.win.

Every asset exists to exercise one converter case:
  spr_soul        2 colours, opaque                       -> direct 4bpp-sized CLUT
  spr_walker      4 frames, ~6 colours, trimmed frames    -> TPAG target offsets / bounding box
  spr_gradient    64x64 RGB gradient (4096 colours)       -> forced median cut to 256
  spr_glow        soft alpha edge                         -> partial-alpha report
  spr_twin_a/b    same colours, different shapes          -> CLUT dedupe
  spr_bullet_NN   40 sprites x 10 unique colours each     -> room union > 256 (room_overflow)
  bg_ruins        320x240, ~30 purples                    -> background, tiles
  bg_water        320x240, ~120 blues                     -> background
Pages: 2048x2048, 1024x2048, 512x512 (layouts like GMS 1.4 output).
PNG writer is our own so that every row filter type (0-4) and multiple IDAT
chunks appear: the streaming decoder must handle all of them.
"""
import json, math, os, random, struct, zlib
from PIL import Image, ImageDraw

random.seed(1995)
OUT = os.path.dirname(os.path.abspath(__file__))


# ---------------------------------------------------------------- PNG writer
def _paeth(a, b, c):
    p = a + b - c
    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    return b if pb <= pc else c


def write_png(img, path, idat_size=8192):
    """RGBA8, non-interlaced; filter type cycles 0..4 per row; IDAT split in chunks."""
    img = img.convert("RGBA")
    w, h = img.size
    px = img.tobytes()
    stride = w * 4
    raw = bytearray()
    prev = bytes(stride)
    for y in range(h):
        row = px[y * stride:(y + 1) * stride]
        ft = y % 5
        out = bytearray(stride)
        for i in range(stride):
            a = row[i - 4] if i >= 4 else 0
            b = prev[i]
            c = prev[i - 4] if i >= 4 else 0
            x = row[i]
            if ft == 0: v = x
            elif ft == 1: v = x - a
            elif ft == 2: v = x - b
            elif ft == 3: v = x - ((a + b) >> 1)
            else: v = x - _paeth(a, b, c)
            out[i] = v & 0xFF
        raw.append(ft)
        raw += out
        prev = row
    data = zlib.compress(bytes(raw), 9)

    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)

    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)))
        f.write(chunk(b"tEXt", b"Software\x00bs-convert95 test generator"))  # ancillary, must be skipped
        for o in range(0, len(data), idat_size):
            f.write(chunk(b"IDAT", data[o:o + idat_size]))
        f.write(chunk(b"IEND", b""))


# ---------------------------------------------------------------- art
def blank(w, h):
    return Image.new("RGBA", (w, h), (0, 0, 0, 0))


def soul():
    im = blank(16, 16)
    d = ImageDraw.Draw(im)
    d.ellipse([1, 2, 8, 9], fill=(255, 0, 0, 255))
    d.ellipse([7, 2, 14, 9], fill=(255, 0, 0, 255))
    d.polygon([(1, 6), (14, 6), (8, 14)], fill=(255, 0, 0, 255))
    return im


WALK_COLS = [(250, 210, 160, 255), (110, 70, 40, 255), (60, 110, 200, 255),
             (240, 200, 60, 255), (20, 20, 20, 255), (255, 255, 255, 255)]


def walker(frame):
    im = blank(19, 29)
    d = ImageDraw.Draw(im)
    dx = [0, 1, 0, -1][frame]
    d.rectangle([5, 1, 13, 9], fill=WALK_COLS[0])       # head
    d.rectangle([5, 1, 13, 3], fill=WALK_COLS[1])       # hair
    d.rectangle([4, 10, 14, 19], fill=WALK_COLS[2])     # shirt
    d.line([4, 13, 14, 13], fill=WALK_COLS[3], width=2)  # stripe
    d.rectangle([6 + dx, 20, 8 + dx, 27], fill=WALK_COLS[1])
    d.rectangle([10 - dx, 20, 12 - dx, 27], fill=WALK_COLS[1])
    d.point([(7, 5), (11, 5)], fill=WALK_COLS[4])
    d.point([(9, 7)], fill=WALK_COLS[5])
    return im


def gradient():
    im = blank(64, 64)
    p = im.load()
    for y in range(64):
        for x in range(64):
            p[x, y] = (x * 4, y * 4, 255 - (x + y) * 2 if (x + y) * 2 < 255 else 0, 255)
    return im


def glow():
    im = blank(32, 32)
    p = im.load()
    for y in range(32):
        for x in range(32):
            r = math.hypot(x - 15.5, y - 15.5)
            a = max(0, min(255, int(255 * (1 - r / 15.5) * 1.6)))
            if a:
                p[x, y] = (255, 240, 120, a)
    return im


TWIN_COLS = [(30, 200, 90, 255), (10, 90, 40, 255), (230, 255, 230, 255)]


def twin(kind):
    im = blank(12, 12)
    d = ImageDraw.Draw(im)
    if kind == "a":
        d.rectangle([0, 0, 11, 11], fill=TWIN_COLS[0]); d.rectangle([3, 3, 8, 8], fill=TWIN_COLS[1]); d.point([(5, 5)], fill=TWIN_COLS[2])
    else:
        d.ellipse([0, 0, 11, 11], fill=TWIN_COLS[1]); d.ellipse([3, 3, 8, 8], fill=TWIN_COLS[0]); d.point([(6, 6)], fill=TWIN_COLS[2])
    return im


def bullet(n):
    im = blank(10, 10)
    p = im.load()
    base = [(random.randrange(256), random.randrange(256), random.randrange(256)) for _ in range(10)]
    for y in range(10):
        for x in range(10):
            if (x - 4.5) ** 2 + (y - 4.5) ** 2 <= 22:
                c = base[(x + y * 3) % 10]
                p[x, y] = (c[0], c[1], c[2], 255)
    return im


def ruins_bg():
    im = Image.new("RGBA", (320, 240), (40, 0, 60, 255))
    d = ImageDraw.Draw(im)
    for i in range(30):
        c = (80 + i * 5, 30 + i * 2, 120 + i * 4, 255)
        d.rectangle([(i * 37) % 300, (i * 53) % 220, (i * 37) % 300 + 20, (i * 53) % 220 + 20], fill=c)
    return im


def water_bg():
    im = Image.new("RGBA", (320, 240), (0, 0, 0, 255))
    p = im.load()
    for y in range(240):
        for x in range(320):
            k = (x // 8 + y // 6) % 120
            p[x, y] = (10 + k // 4, 40 + k, 90 + k, 255)
    return im


# ---------------------------------------------------------------- packing
class Page:
    def __init__(self, name, w, h):
        self.name, self.w, self.h = name, w, h
        self.img = blank(w, h)
        self.x, self.y, self.rowh = 2, 2, 0

    def place(self, im):
        w, h = im.size
        if self.x + w + 2 > self.w:
            self.x, self.y, self.rowh = 2, self.y + self.rowh + 2, 0
        assert self.y + h + 2 <= self.h, f"page {self.name} full"
        x, y = self.x, self.y
        self.img.paste(im, (x, y))
        self.x += w + 2
        self.rowh = max(self.rowh, h)
        return x, y


def trimmed(im):
    """Like GMS: store only the bbox, remember target offset and full bounding size."""
    bbox = im.getbbox() or (0, 0, 1, 1)
    return im.crop(bbox), bbox[0], bbox[1], im.size[0], im.size[1]


def main():
    pages = [Page("page0", 2048, 2048), Page("page1", 1024, 2048), Page("page2", 512, 512)]
    tpags = []

    def add_tpag(page_idx, im, trim=True):
        if trim:
            crop, tx, ty, bw, bh = trimmed(im)
        else:
            crop, tx, ty, bw, bh = im, 0, 0, im.size[0], im.size[1]
        sx, sy = pages[page_idx].place(crop)
        tpags.append(dict(page=page_idx, sx=sx, sy=sy, sw=crop.size[0], sh=crop.size[1],
                          tx=tx, ty=ty, tw=crop.size[0], th=crop.size[1], bw=bw, bh=bh))
        return len(tpags) - 1

    sprites, backgrounds = [], []

    def sprite(name, frames, page=0, origin=(0, 0)):
        w, h = frames[0].size
        sprites.append(dict(name=name, w=w, h=h, ox=origin[0], oy=origin[1],
                            frames=[add_tpag(page, f) for f in frames]))

    sprite("spr_soul", [soul()], page=2, origin=(8, 8))
    sprite("spr_walker", [walker(i) for i in range(4)], page=0, origin=(9, 28))
    sprite("spr_gradient", [gradient()], page=1)
    sprite("spr_glow", [glow()], page=2, origin=(16, 16))
    sprite("spr_twin_a", [twin("a")], page=0)
    sprite("spr_twin_b", [twin("b")], page=1)
    for n in range(40):
        sprite(f"spr_bullet_{n:02d}", [bullet(n)], page=n % 2, origin=(5, 5))

    for name, im, pg in (("bg_ruins", ruins_bg(), 0), ("bg_water", water_bg(), 1)):
        backgrounds.append(dict(name=name, tpag=add_tpag(pg, im, trim=False), w=320, h=240))

    objects = [dict(name="obj_" + s["name"][4:], sprite=s["name"]) for s in sprites]

    rooms = [
        dict(name="room_ruins", w=640, h=480, bg="bg_ruins",
             tiles=[dict(bg="bg_ruins", sx=0, sy=0, w=40, h=40, x=100, y=100),
                    dict(bg="bg_ruins", sx=40, sy=40, w=20, h=20, x=300, y=200)],
             inst=[dict(obj="obj_walker", x=160, y=120), dict(obj="obj_soul", x=200, y=200),
                   dict(obj="obj_twin_a", x=10, y=10), dict(obj="obj_twin_b", x=30, y=10)]),
        dict(name="room_water", w=640, h=480, bg="bg_water", tiles=[],
             inst=[dict(obj="obj_walker", x=160, y=120), dict(obj="obj_glow", x=300, y=100),
                   dict(obj="obj_gradient", x=400, y=300)]),
        dict(name="room_overflow", w=640, h=480, bg=None, tiles=[],
             inst=[dict(obj=f"obj_bullet_{n:02d}", x=20 + (n % 10) * 30, y=20 + (n // 10) * 30) for n in range(40)]
                  + [dict(obj="obj_soul", x=320, y=240)]),
    ]

    page_files = []
    for i, pg in enumerate(pages):
        fn = f"{pg.name}.png"
        write_png(pg.img, os.path.join(OUT, fn))
        page_files.append(dict(file=fn, w=pg.w, h=pg.h))

    manifest = dict(pages=page_files, tpags=tpags, sprites=sprites, backgrounds=backgrounds,
                    objects=objects, rooms=rooms)
    with open(os.path.join(OUT, "manifest.json"), "w") as f:
        json.dump(manifest, f, indent=1)
    print(f"{len(pages)} pages, {len(tpags)} tpags, {len(sprites)} sprites, "
          f"{len(backgrounds)} backgrounds, {len(rooms)} rooms")


if __name__ == "__main__":
    main()
