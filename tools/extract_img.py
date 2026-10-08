#!/usr/bin/env python3
"""Rip the gauge artwork out of an EK1 Pro / DiaGauge FX image pack (img_ek1pro_*.bin).

The pack is: 16-byte header ("DGFXIMAG", version, build date) then a run of full-screen
gauge backgrounds stored as raw uncompressed RGB888 (3 bytes/pixel, R,G,B, top-down),
all 518 px wide, concatenated with no per-image directory. A small glyph/sprite table
sits in a trailer at the very end. Image boundaries are found by the dark separator rows
the vendor leaves between screens.

Full-screen backgrounds are all 518 px wide; smaller sprites/icons/fonts use other widths.
Boundaries are found on a 518-wide reshape, then each frame's own width is re-detected from
its bytes (SAD between vertically-adjacent rows) so odd-width sprites don't shear.

Usage:  python extract_img.py <img_ek1pro.bin> -o <out_dir> [--width 518] [--contact]
Writes frame_000.png, frame_001.png, ... and (with --contact) contact_sheet.png.
"""
import sys, struct, os, argparse
import numpy as np
from PIL import Image

HDR = 16


def find_trailer(d):
    """Return the offset where the pixel data ends and the glyph table begins.

    Glyph records are 16 bytes beginning with a u32 offset that points low into the file
    (into the sprite region, well under 2 MB), whereas real pixel bytes almost never form
    such a run. Walk back from the end while 16-byte records keep that shape."""
    n = len(d)
    p = n - (n % 16)
    last = p
    while p - 16 >= 0:
        off = struct.unpack_from("<I", d, p - 16)[0]
        if 0x4000 <= off < 0x200000:
            last = p - 16
            p -= 16
        else:
            break
    return last if last < n - 16 else n


def best_width(buf, lo=120, hi=900, canonical=518):
    """Pick the pixel width that makes vertically-adjacent rows match best (lowest SAD).
    The canonical full-screen width wins ties, so true 518-wide screens aren't mis-split."""
    a = np.frombuffer(buf, dtype=np.uint8).astype(np.int16)
    best, bestsc = canonical, None
    hi = min(hi, len(buf) // 3 // 4)
    for w in range(lo, hi + 1):
        s = w * 3
        m = (len(a) // s) * s
        if m < s * 8:
            continue
        col = a[: m - s]
        sc = np.abs(col - a[s : s + len(col)]).mean()
        if w == canonical:
            sc *= 0.85                       # tie-break toward the real screen width
        if bestsc is None or sc < bestsc:
            best, bestsc = w, sc
    return best


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("img")
    ap.add_argument("-o", "--out", default="artwork")
    ap.add_argument("--width", type=int, default=518)
    ap.add_argument("--dark", type=float, default=10.0, help="row mean below this = separator")
    ap.add_argument("--minrows", type=int, default=40, help="ignore frames shorter than this")
    ap.add_argument("--contact", action="store_true")
    ap.add_argument("--autowidth", action="store_true", default=True, help="re-detect each frame's own width")
    ap.add_argument("--no-autowidth", dest="autowidth", action="store_false")
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)

    d = open(a.img, "rb").read()
    assert d[:8] == b"DGFXIMAG", "not a DGFXIMAG pack"
    ver = struct.unpack_from("<H", d, 8)[0]
    trailer = find_trailer(d)
    W = a.width
    stride = W * 3
    px = d[HDR:trailer]
    rows = len(px) // stride
    arr = np.frombuffer(px[: rows * stride], dtype=np.uint8).reshape(rows, W, 3)
    print("DGFXIMAG ver 0x%04x  pixels %#x..%#x  %d rows x %d px" % (ver, HDR, trailer, rows, W))

    rowmean = arr.reshape(rows, -1).mean(axis=1)
    dark = rowmean < a.dark

    # frames = maximal runs of non-dark rows, split on separator bands of >=2 dark rows
    frames, y = [], 0
    while y < rows:
        if dark[y]:
            y += 1
            continue
        s = y
        while y < rows and not dark[y]:
            y += 1
        if y - s >= a.minrows:
            frames.append((s, y))

    print("found %d frames" % len(frames))
    saved = []
    for i, (s, e) in enumerate(frames):
        buf = px[s * stride : e * stride]            # this frame's own bytes
        fw = best_width(buf) if a.autowidth else W
        fstride = fw * 3
        fh = len(buf) // fstride
        if fh < 4:
            continue
        fa = np.frombuffer(buf[: fh * fstride], dtype=np.uint8).reshape(fh, fw, 3)
        im = Image.fromarray(fa, "RGB")
        fn = os.path.join(a.out, "frame_%03d.png" % i)
        im.save(fn)
        saved.append((fn, fw, fh))
        print("  frame_%03d  %dx%d%s" % (i, fw, fh, "  (full screen)" if fw == W else ""))

    if a.contact and saved:
        cols = 6
        tw = 180
        thumbs = []
        for fn, w, h in saved:
            im = Image.open(fn)
            th = max(1, int(h * tw / w))
            thumbs.append(im.resize((tw, min(th, 260))))
        rows_n = (len(thumbs) + cols - 1) // cols
        cellh = 272
        sheet = Image.new("RGB", (cols * (tw + 8) + 8, rows_n * cellh + 8), (20, 20, 24))
        for idx, th in enumerate(thumbs):
            r, c = divmod(idx, cols)
            sheet.paste(th, (8 + c * (tw + 8), 8 + r * cellh))
        cs = os.path.join(a.out, "contact_sheet.png")
        sheet.save(cs)
        print("contact sheet -> %s" % cs)


if __name__ == "__main__":
    main()
