# Gauge artwork (from the EK1 Pro / DiaGauge FX image pack)

Artwork ripped from the vendor image pack `img_ek1pro_V1_11_20210816.bin` (firmware pack V1.45)
by [`tools/extract_img.py`](../../tools/extract_img.py). See `contact_sheet.png` for the lot at a glance.

**Format.** The pack is a 16-byte header (`DGFXIMAG`, version, build date) followed by images
stored as **raw uncompressed RGB888** (3 bytes/pixel, R,G,B, top-down) — no compression, no JPEG/PNG
inside, and no directory. A small glyph/sprite table sits in a trailer at the end. Full-screen gauge
backgrounds are **518 px wide**; menu-label and icon sprites use assorted widths (268, 588, 800, …).

**What's here (`frames/`, 101 PNGs).** The clean full-screen round dials are `frame_000/001/002/006`
(amber and green faces, 518×444). The rest are UI sprites the firmware composites: menu labels
("Setting Gauge", "Delete DTC", "Eco Gauge", "G.Sensor Gauge", "Backup Log Data", "OBD", …),
maker logos (CHEVROLET, HYUNDAI, KIA), a USB icon, and so on.

**Caveats.** Image boundaries are found from the dark separator rows between screens, and each
frame's width is then auto-detected from its own bytes (SAD between adjacent rows). A few odd-width
sprites still shear where detection misses, and `frame_100` is a tail region with no separators that
didn't split. There is no per-image dimension table in the pack (those constants live in the
encrypted firmware app), so exact widths for the trickier sprites can't be read out — they're inferred.

Re-generate with:

```
python tools/extract_img.py <img_ek1pro.bin> -o data/artwork/frames --contact
```

The vendor `.bin` is not committed; only the decoded PNGs are kept here.
