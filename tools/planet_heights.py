#!/usr/bin/env python3
"""Measured heights for the textured planets.

    python3 tools/planet_heights.py earth mars moon mercury venus
    python3 tools/planet_heights.py all --normals

For each body: the elevation model is downloaded into assets/source/<body>/
(not committed), turned to match the layout of the body's picture
(assets/<body>.jpg), and written as assets/<body>_height.r16, which the ground
reads when it stands beside the picture.

  .r16: 16 bytes "PH16", width, height, flags (uint32 little-endian; flag 1 =
        the body has a sea, at height 0), then
        width * height uint16 little-endian, value - 32768 = metres above the
        body's datum (sea level on the Earth), north at the top.

--normals also writes assets/<body>_normal.png (4096 wide) from the same
heights, as steep on average as the map it replaces, so the globe is lit by
the relief the ground has.

--picture also fetches a finer picture for the bodies that have one here (the
Earth: Blue Marble, August) and writes assets/<body>_hi.tex, 16384 wide and
compressed (DXT1, with its smaller copies), which the program loads in place of
assets/<body>.jpg when it is there. Delete the file to have the .jpg back.

  .tex: "PTX1", width, height, levels (uint32), mean colour (3 float32), then
        each level's DXT1 blocks, largest first.

Needs numpy and Pillow, nothing else.
"""
import os
import struct
import subprocess
import sys
import zlib

import numpy as np
from PIL import Image

Image.MAX_IMAGE_PIXELS = None
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# lon0: the longitude at the file's left edge. scale: metres per unit.
# pic_lon0: the longitude at the left edge of the body's picture, when not
# 180 W. turned: the picture is the map turned half way round (south up).
# Both were found by matching each picture against its heights; with them
# every picture agrees with its heights to within one of its own texels.
BODIES = {
    "earth": dict(
        url="https://www.ngdc.noaa.gov/mgg/global/relief/ETOPO2022/data/60s/60s_surface_elev_gtif/ETOPO_2022_v1_60s_N90W180_surface.tif",
        kind="tif", lon0=-180.0, scale=1.0, sea=True,
        picture="https://assets.science.nasa.gov/content/dam/science/esd/eo/images/bmng/bmng-base/august/world.200408.3x21600x10800.jpg"),
    "mars": dict(
        url="https://pds-geosciences.wustl.edu/mgs/mgs-m-mola-5-megdr-l3-v1/mgsl_300x/meg032/megt90n000fb.img",
        kind="raw", dtype=">i2", size=(11520, 5760), lon0=0.0, scale=1.0),
    "moon": dict(
        url="https://pds-geosciences.wustl.edu/lro/lro-l-lola-3-rdr-v1/lrolol_1xxx/data/lola_gdr/cylindrical/img/ldem_16.img",
        kind="raw", dtype="<i2", size=(5760, 2880), lon0=0.0, scale=0.5),
    "mercury": dict(
        url="https://planetarymaps.usgs.gov/mosaic/Mercury_Messenger_USGS_DEM_Global_665m_v2.tif",
        kind="tif", lon0=-180.0, scale=1.0, nodata=-32768, pic_lon0=0.0),
    "venus": dict(
        url="https://planetarymaps.usgs.gov/mosaic/Venus_Magellan_Topography_Global_4641m_v02.tif",
        kind="tif", lon0=-180.0, scale=1.0, nodata=-32768, turned=True),
}


def fetch(body, url):
    d = os.path.join(ROOT, "assets", "source", body)
    os.makedirs(d, exist_ok=True)
    path = os.path.join(d, url.rsplit("/", 1)[1])
    done = path + ".done"
    if not os.path.exists(done):
        print(f"[{body}] downloading {url}")
        subprocess.run(["curl", "-L", "-C", "-", "--retry", "5", "--retry-delay", "5", "-A", "Mozilla/5.0",
                        "-o", path, url], check=True)
        open(done, "w").close()
    return path


def read_tif(path):
    """A one-band TIFF as int16 metres, a tile or a strip at a time.

    Pillow would hold a whole float image twice over (2 GB for the Earth);
    this keeps one tile and the int16 result.
    """
    im = Image.open(path)
    t = im.tag_v2
    w, h = im.size
    bits, fmt = t.get(258, (16,))[0], t.get(339, (1,))[0]
    comp, pred = t.get(259, 1), t.get(317, 1)
    if comp not in (1, 8, 32946) or t.get(277, 1) != 1:
        return np.rint(np.asarray(im, dtype=np.float32)).astype(np.int16)
    with open(path, "rb") as f:
        order = "<" if f.read(2) == b"II" else ">"
    kind = {(16, 1): "u2", (16, 2): "i2", (32, 3): "f4", (32, 2): "i4"}[(bits, fmt)]
    nb = bits // 8
    if 322 in t:
        tw, th, offs, cnts = t[322], t[323], t[324], t[325]
    else:
        tw, th, offs, cnts = w, t.get(278, h), t[273], t[279]
    across = (w + tw - 1) // tw
    out = np.zeros((h, w), dtype=np.int16)
    with open(path, "rb") as f:
        for k, (o, c) in enumerate(zip(offs, cnts)):
            y0, x0 = (k // across) * th, (k % across) * tw
            f.seek(o)
            raw = f.read(c)
            if comp != 1:
                raw = zlib.decompress(raw)
            rows = len(raw) // (tw * nb)
            b = np.frombuffer(raw, dtype=np.uint8)[: rows * tw * nb].reshape(rows, tw * nb)
            if pred == 3:       # floating point: bytes differenced along the row, most significant bytes first
                b = np.cumsum(b, axis=1, dtype=np.uint8).reshape(rows, nb, tw).transpose(0, 2, 1)
                v = np.ascontiguousarray(b).view(">" + kind).reshape(rows, tw)
            else:
                v = np.ascontiguousarray(b).view(order + kind).reshape(rows, tw)
                if pred == 2:
                    v = np.cumsum(v, axis=1, dtype=v.dtype)
            hh, ww = min(rows, h - y0), min(tw, w - x0)
            if hh > 0 and ww > 0:
                out[y0 : y0 + hh, x0 : x0 + ww] = np.clip(np.rint(v[:hh, :ww].astype(np.float32)), -32768, 32767)
    return out


def read_heights(spec, path):
    """int16 metres, north at the top."""
    if spec["kind"] == "raw":
        w, h = spec["size"]
        a = np.fromfile(path, dtype=spec["dtype"]).reshape(h, w)
    else:
        a = read_tif(path)
    if "nodata" in spec:
        bad = a == spec["nodata"]
        if bad.any():
            print(f"  {100.0 * bad.mean():.1f}% was never measured: filled from what is round it")
            a = np.rint(fill_gaps(a.astype(np.float32), bad))
    if spec["scale"] != 1.0:
        a = np.rint(a.astype(np.float32) * spec["scale"])
    return a.astype(np.int16)


def box_small(a, w):
    """a at width w and half that high, by averaging."""
    k = max(1, a.shape[1] // w)
    while k > 1 and (a.shape[1] % k or a.shape[0] % k):
        k -= 1
    if k > 1:
        a = a.reshape(a.shape[0] // k, k, a.shape[1] // k, k).mean(axis=(1, 3))
    if a.shape[1] == w:
        return np.asarray(a, dtype=np.float32)
    return np.asarray(Image.fromarray(np.asarray(a, dtype=np.float32), "F").resize((w, w // 2), Image.BOX), dtype=np.float32)


def fill_gaps(a, bad):
    """Places never measured take the mean of what was measured round them."""
    if not bad.any():
        return a
    if not (~bad).any():
        return np.zeros_like(a)
    h, w = a.shape
    v = np.where(bad, 0.0, a).astype(np.float32)
    g = (~bad).astype(np.float32)
    if h % 2 or w % 2:
        v = np.pad(v, ((0, h % 2), (0, w % 2)))
        g = np.pad(g, ((0, h % 2), (0, w % 2)))
    vs = v.reshape(v.shape[0] // 2, 2, v.shape[1] // 2, 2).sum(axis=(1, 3))
    gs = g.reshape(g.shape[0] // 2, 2, g.shape[1] // 2, 2).sum(axis=(1, 3))
    coarse = fill_gaps(vs / np.maximum(gs, 1.0), gs == 0.0)
    up = np.repeat(np.repeat(coarse, 2, axis=0), 2, axis=1)[:h, :w]
    return np.where(bad, up, a)


def line_up(spec, heights):
    """Columns to roll the heights by so they lie as the body's picture does.

    lon0 is the longitude at the left edge of the elevation file, pic_lon0 at
    the left edge of the picture (180 W unless the body says otherwise). Looked
    up for each picture by eye against the heights: an automatic test on the
    picture's edges picked the wrong one for the Earth.
    """
    w = heights.shape[1]
    turn = (spec["lon0"] - spec.get("pic_lon0", -180.0)) / 360.0
    return int(round(turn * w)) % w


def write_r16(path, a, flags=0):
    h, w = a.shape
    with open(path, "wb") as f:
        f.write(b"PH16" + struct.pack("<III", w, h, flags))
        for y in range(0, h, 512):
            (a[y : y + 512].astype(np.int32) + 32768).astype("<u2").tofile(f)
    print(f"  wrote {path}  {w} x {h}  {a.min():.0f} .. {a.max():.0f} m")


def write_normals(body, a, sea):
    out = os.path.join(ROOT, "assets", body + "_normal.png")
    w = 4096
    target = 0.08
    if os.path.exists(out):
        old = np.asarray(Image.open(out).convert("RGB"), dtype=np.float32) / 127.5 - 1.0
        target = float(np.sqrt((old[..., 0] ** 2 + old[..., 1] ** 2).mean()))
        del old
    s = box_small(a, w).astype(np.float32)
    if sea:
        s = np.maximum(s, 0.0)
    gy, gx = np.gradient(s)
    lat = (0.5 - (np.arange(s.shape[0]) + 0.5) / s.shape[0]) * np.pi
    gx = gx / np.maximum(np.cos(lat), 0.15)[:, None]      # a texel is narrower on the ground toward the poles
    k = 1.0
    for _ in range(40):                                   # as steep on average as the map it replaces
        nx, ny = -gx * k, -gy * k
        ln = np.sqrt(nx * nx + ny * ny + 1.0)
        rms = float(np.sqrt(((nx / ln) ** 2 + (ny / ln) ** 2).mean()))
        if rms <= 0.0:
            break
        k *= min(max(target / rms, 0.5), 2.0)
    nx, ny = -gx * k, -gy * k
    ln = np.sqrt(nx * nx + ny * ny + 1.0)
    img = np.stack([nx / ln, ny / ln, 1.0 / ln], -1)
    Image.fromarray(np.clip((img * 0.5 + 0.5) * 255.0, 0, 255).astype(np.uint8), "RGB").save(out)
    print(f"  wrote {out}  {s.shape[1]} x {s.shape[0]}")


def dxt1(rgb):
    """An RGB image (height and width multiples of 4) as DXT1 blocks."""
    h, w, _ = rgb.shape
    out = []
    for y0 in range(0, h, 256):
        s = rgb[y0 : y0 + 256]
        bh = s.shape[0] // 4
        b = s.reshape(bh, 4, w // 4, 4, 3).transpose(0, 2, 1, 3, 4).reshape(-1, 16, 3).astype(np.float32)
        lo, hi = b.min(axis=1), b.max(axis=1)

        def to565(c):
            r = np.rint(c[:, 0] * 31.0 / 255.0).astype(np.uint16)
            g = np.rint(c[:, 1] * 63.0 / 255.0).astype(np.uint16)
            bl = np.rint(c[:, 2] * 31.0 / 255.0).astype(np.uint16)
            return (r << 11) | (g << 5) | bl

        c0, c1 = to565(hi), to565(lo)
        d = hi - lo
        t = ((b - lo[:, None, :]) * d[:, None, :]).sum(axis=2) / np.maximum((d * d).sum(axis=1), 1e-6)[:, None]
        # palette: 0 = c0, 1 = c1, 2 = two thirds c0, 3 = one third c0
        idx = np.where(t > 5.0 / 6.0, 0, np.where(t > 0.5, 2, np.where(t > 1.0 / 6.0, 3, 1))).astype(np.uint32)
        swap = c0 < c1                      # c0 must be the larger number, or the block means something else
        idx = np.where(swap[:, None], idx ^ 1, idx)
        c0, c1 = np.where(swap, c1, c0), np.where(swap, c0, c1)
        idx = np.where((c0 == c1)[:, None], 0, idx)
        bits = (idx << (2 * np.arange(16, dtype=np.uint32))[None, :]).sum(axis=1).astype("<u4")
        rec = np.zeros(len(bits), dtype=[("a", "<u2"), ("b", "<u2"), ("i", "<u4")])
        rec["a"], rec["b"], rec["i"] = c0, c1, bits
        out.append(rec.tobytes())
    return b"".join(out)


def write_picture(body, url):
    src = fetch(body, url)
    out = os.path.join(ROOT, "assets", body + "_hi.tex")
    im = Image.open(src).convert("RGB")
    w = 16384
    print(f"[{body}] picture {im.size[0]} x {im.size[1]} -> {w} x {w // 2}")
    im = im.resize((w, w // 2), Image.LANCZOS)
    levels = []
    while im.size[0] >= 8:
        levels.append(np.asarray(im))
        im = im.reduce(2)
    small = levels[6].astype(np.float64)
    wgt = np.sin((np.arange(small.shape[0]) + 0.5) / small.shape[0] * np.pi)[:, None, None]
    mean = (small * wgt).sum(axis=(0, 1)) / (wgt.sum() * small.shape[1]) / 255.0
    with open(out, "wb") as f:
        f.write(b"PTX1" + struct.pack("<III3f", w, w // 2, len(levels), *mean))
        for lv in levels:
            f.write(dxt1(lv))
    print(f"  wrote {out}  {os.path.getsize(out) // (1 << 20)} MB")


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    normals = "--normals" in sys.argv
    picture = "--picture" in sys.argv
    if not args:
        print(__doc__)
        return
    names = list(BODIES) if "all" in args else args
    for body in names:
        spec = BODIES[body]
        src = fetch(body, spec["url"])
        a = read_heights(spec, src)
        print(f"[{body}] {a.shape[1]} x {a.shape[0]}")
        a = np.roll(a, line_up(spec, a), axis=1)
        if spec.get("turned"):
            a = a[::-1, ::-1]
        write_r16(os.path.join(ROOT, "assets", body + "_height.r16"), a, 1 if spec.get("sea") else 0)
        if normals:
            write_normals(body, a, spec.get("sea", False))
        del a
        if picture and "picture" in spec:
            write_picture(body, spec["picture"])


if __name__ == "__main__":
    main()
