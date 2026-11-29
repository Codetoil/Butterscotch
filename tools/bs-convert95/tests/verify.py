#!/usr/bin/env python3
"""Independent reader for bs-convert95 output (written from FORMAT.md, not from the C code).

Reconstructs every texture-page item from SPRITES.BIN + CLUTS.BIN and compares it with the
source pixels from the test pages (manifest.json): the transparency mask must match exactly
(alpha >= 128 is opaque) and colours must match exactly unless the item is flagged quantized.
Then checks every room's remap tables against its palette.
"""
import json, os, struct, sys
from PIL import Image

def rd(path):
    with open(path, "rb") as f:
        return f.read()

def header(b, magic):
    m, ver, _res, size, fp, count = struct.unpack_from("<4sHHIII", b, 0)
    assert m == magic, (m, magic)
    assert ver == 2, ver
    return size, fp, count, 20

def main(outdir, testdir):
    man = json.load(open(os.path.join(testdir, "manifest.json")))
    pages = [Image.open(os.path.join(testdir, p["file"])).convert("RGBA") for p in man["pages"]]

    s = rd(os.path.join(outdir, "SPRITES.BIN"))
    c = rd(os.path.join(outdir, "CLUTS.BIN"))
    r = rd(os.path.join(outdir, "ROOMS.BIN"))
    size_s, fp_s, nitems, pos = header(s, b"C95S")
    size_c, fp_c, ncluts, cpos = header(c, b"C95C")
    size_r, fp_r, nrooms, rpos = header(r, b"C95R")
    assert size_s == size_c == size_r and fp_s == fp_c == fp_r, "headers disagree"

    cluts = []
    for _ in range(ncluts):
        (n,) = struct.unpack_from("<H", c, cpos); cpos += 2
        cluts.append([tuple(c[cpos + 3 * i: cpos + 3 * i + 3]) for i in range(n)]); cpos += 3 * n
    assert cpos == len(c), "trailing bytes in CLUTS.BIN"

    fails = 0
    worst_q = 0
    assert nitems == len(man["tpags"]), (nitems, len(man["tpags"]))
    for i in range(nitems):
        off, sz, w, h, clut, flags = struct.unpack_from("<IIHHiI", s, pos + i * 20)
        t = man["tpags"][i]
        src = pages[t["page"]].crop((t["sx"], t["sy"], t["sx"] + t["sw"], t["sy"] + t["sh"]))
        sp = src.load()
        assert (w, h) == (t["sw"], t["sh"]), (i, w, h, t)
        has_data, quantized, partial = flags & 1, flags & 2, flags & 4
        if not has_data:
            # must be fully transparent
            if any(sp[x, y][3] >= 128 for y in range(h) for x in range(w)):
                print(f"FAIL item {i}: no data but source has opaque pixels"); fails += 1
            continue
        pal = cluts[clut]
        out = {}
        for y in range(h):
            (ro,) = struct.unpack_from("<I", s, off + 4 * y)
            p = off + ro
            x = 0
            while True:
                skip, ln = s[p], s[p + 1]; p += 2
                if skip == 0 and ln == 0:
                    break
                x += skip
                for k in range(ln):
                    out[(x + k, y)] = s[p + k]
                p += ln
                x += ln
                assert x <= w, f"item {i} row {y} overruns ({x} > {w})"
        for y in range(h):
            for x in range(w):
                a = sp[x, y][3]
                got = out.get((x, y))
                if (a >= 128) != (got is not None):
                    print(f"FAIL item {i}: mask mismatch at {x},{y} (alpha {a}, got {got})"); fails += 1; break
                if got is None:
                    continue
                want = sp[x, y][:3]
                have = pal[got]
                if not quantized and have != want:
                    print(f"FAIL item {i}: colour {have} != {want} at {x},{y}"); fails += 1; break
                if quantized:
                    worst_q = max(worst_q, max(abs(have[j] - want[j]) for j in range(3)))
            else:
                continue
            break
    print(f"items: {nitems} checked, worst channel error in quantized items: {worst_q}")

    # rooms (v2): complete colour list, so every remap must be exact
    for ri in range(nrooms):
        (ncol,) = struct.unpack_from("<I", r, rpos); rpos += 4
        cols = [tuple(r[rpos + 3 * j: rpos + 3 * j + 3]) for j in range(ncol)]; rpos += 3 * ncol
        weights = struct.unpack_from(f"<{ncol}I", r, rpos); rpos += 4 * ncol
        assert all((cols[j][0] << 16 | cols[j][1] << 8 | cols[j][2]) < (cols[j + 1][0] << 16 | cols[j + 1][1] << 8 | cols[j + 1][2])
                   for j in range(ncol - 1)), "colour list not sorted/unique"
        assert all(w > 0 for w in weights), "zero weight"
        (nitems_r,) = struct.unpack_from("<I", r, rpos); rpos += 4 + 4 * nitems_r
        (nc,) = struct.unpack_from("<I", r, rpos); rpos += 4
        for _ in range(nc):
            cid, n = struct.unpack_from("<IH", r, rpos); rpos += 6
            remap = struct.unpack_from(f"<{n}H", r, rpos); rpos += 2 * n
            assert n == len(cluts[cid]), (cid, n)
            for j, idx in enumerate(remap):
                assert idx < ncol, (ri, idx, ncol)
                if cols[idx] != cluts[cid][j]:
                    print(f"FAIL room {ri}: CLUT {cid}[{j}] {cluts[cid][j]} remapped to {cols[idx]}"); fails += 1
        print(f"room {ri}: {ncol} colours, {nc} CLUTs, {nitems_r} items, remaps exact")
    assert rpos == len(r), "trailing bytes in ROOMS.BIN"
    print(f"{fails} failure(s)")
    return fails

if __name__ == "__main__":
    sys.exit(1 if main(sys.argv[1], sys.argv[2]) else 0)
