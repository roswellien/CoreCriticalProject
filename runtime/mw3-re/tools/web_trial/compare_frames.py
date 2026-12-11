#!/usr/bin/env python3
"""Two renderers' frames of one recording compared (docs/web-trial.md, The
renderers compared): the SDL GPU renderer's BMPs (mw3r3dreplay) against the
browser's WebGL2 ones.

  compare_frames.py <dir a> <dir b>   exit 0 when every frame is within the tolerance

Per frame: the mean difference over all channels, the share of pixels off by
more than a few levels, and the worst. Filtering differs a little between GPU
APIs (texel centers, the mip level picked at a slant), so a frame passes when
its mean is under kMean and few pixels are far off; a wrong blend, fog or
depth shows in whole surfaces and fails both.
"""
import argparse
import os
import struct
import sys

kMean = 1.5        # mean absolute difference, in levels of 255
kFarLevels = 48    # a pixel this far off in any channel counts as far
kFarShare = 0.005  # at most this share of pixels far off


def read_bmp(path):
    with open(path, "rb") as f:
        d = f.read()
    if d[:2] != b"BM":
        raise ValueError(f"{path}: not a BMP")
    offset = struct.unpack_from("<I", d, 10)[0]
    w, h = struct.unpack_from("<ii", d, 18)
    bpp = struct.unpack_from("<H", d, 28)[0]
    if bpp not in (24, 32):
        raise ValueError(f"{path}: {bpp} bits a pixel")
    step = bpp // 8
    pitch = (w * step + 3) & ~3
    rows = []
    for y in range(abs(h)):
        src = y if h < 0 else abs(h) - 1 - y  # positive height: bottom row first
        start = offset + src * pitch
        rows.append(d[start:start + w * step])
    return w, abs(h), step, rows


def compare(a, b):
    wa, ha, sa, ra = read_bmp(a)
    wb, hb, sb, rb = read_bmp(b)
    if (wa, ha) != (wb, hb):
        return {"size": f"{wa}x{ha} against {wb}x{hb}", "ok": False}
    total = far = worst = 0
    n = wa * ha
    for row_a, row_b in zip(ra, rb):
        for x in range(wa):
            pa, pb = row_a[x * sa:x * sa + 3], row_b[x * sb:x * sb + 3]  # B, G, R
            d = max(abs(pa[0] - pb[0]), abs(pa[1] - pb[1]), abs(pa[2] - pb[2]))
            total += abs(pa[0] - pb[0]) + abs(pa[1] - pb[1]) + abs(pa[2] - pb[2])
            far += d > kFarLevels
            worst = max(worst, d)
    mean = total / (3 * n)
    share = far / n
    return {"mean": round(mean, 3), "far_share": round(share, 5), "worst": worst,
            "ok": mean < kMean and share <= kFarShare}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("a")
    ap.add_argument("b")
    a = ap.parse_args()
    names = sorted(n for n in os.listdir(a.a) if n.endswith(".bmp"))
    if not names:
        print("compare_frames: no frames")
        return 1
    bad = 0
    for n in names:
        other = os.path.join(a.b, n)
        if not os.path.exists(other):
            print(f"{n}: missing in {a.b}")
            bad += 1
            continue
        r = compare(os.path.join(a.a, n), other)
        bad += not r["ok"]
        print(f"{'ok  ' if r['ok'] else 'FAIL'} {n} {r}")
    print(f"compare_frames: {len(names) - bad} of {len(names)} frames within the tolerance")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
