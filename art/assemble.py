"""Raw frames to sprite strips, and the manifest.

python art/assemble.py [--theme ID] [--only NAME[,NAME...]] [--raw DIR] [--out DIR] [--draft]
"""
import argparse
import json
import os
import sys

import numpy as np
from PIL import Image

import spec


def void_rgb():
    h = spec.PALETTE["void"]
    return tuple(int(h[i:i + 2], 16) for i in (1, 3, 5))


def tile_mask():
    y, x = np.mgrid[0:spec.TILE_H, 0:spec.TILE_W] + 0.5
    return np.abs(x - spec.TILE_W / 2) + 2 * np.abs(y - spec.TILE_H / 2) < spec.TILE_W / 2


def bleed(px, steps=3, solid=8):
    """Extend colour into the transparent surroundings; alpha is not touched.

    Below 'solid' an 8-bit straight colour is mostly rounding error, often black, so
    those pixels take their colour from their neighbours too."""
    rgb = px[..., :3].astype(np.float32)
    known = px[..., 3] >= solid
    h, w = known.shape
    for _ in range(steps):
        total = np.zeros_like(rgb)
        count = np.zeros((h, w), np.float32)
        pad_rgb = np.pad(rgb * known[..., None], ((1, 1), (1, 1), (0, 0)))
        pad_k = np.pad(known, 1).astype(np.float32)
        for dy in (0, 1, 2):
            for dx in (0, 1, 2):
                total += pad_rgb[dy:dy + h, dx:dx + w]
                count += pad_k[dy:dy + h, dx:dx + w]
        new = ~known & (count > 0)
        rgb[new] = total[new] / count[new][:, None]
        known |= new
    # nothing in the art is darker than the void; darker rims are rounding and ringing
    faint = px[..., 3] < 255
    rgb[faint] = np.maximum(rgb[faint], void_rgb())
    near = np.pad(px[..., 3] > 0, 2)
    touch = np.zeros((h, w), bool)
    for dy in range(5):
        for dx in range(5):
            touch |= near[dy:dy + h, dx:dx + w]
    rgb[~touch] = 0
    return np.dstack([np.clip(np.rint(rgb), 0, 255).astype(np.uint8), px[..., 3]])


def strip(name, raw):
    s = spec.SPRITES[name]
    size = (s["frame_w"], s["frame_h"])
    frames = []
    for i in range(s["frames"]):
        path = os.path.join(raw, name, f"{i:02d}.png")
        with Image.open(path) as im:
            big = (size[0] * spec.SUPERSAMPLE, size[1] * spec.SUPERSAMPLE)
            if im.size != big or im.mode != "RGBA":
                raise ValueError(f"{path}: expected RGBA {big}, found {im.mode} {im.size}")
            px = np.array(im.resize(size, Image.Resampling.LANCZOS))
        if name in spec.TILES:
            px[..., 3] = np.where(tile_mask(), 255, 0)
        else:
            px[px[..., 3] < 3] = 0          # resampling dust
            px = bleed(px)
        frames.append(px)
    return Image.fromarray(np.hstack(frames), "RGBA")


def write_manifest(out, draft=False):
    sprites = {}
    for name, s in spec.SPRITES.items():
        file = f"{name}.png"
        if not os.path.isfile(os.path.join(out, file)):
            if draft:
                continue
            raise FileNotFoundError(f"{name}: {file} is not in {out}")
        sprites[name] = {"file": file, **s}
    text = json.dumps({"schema": spec.SCHEMA,
                       "tile": {"w": spec.TILE_W, "h": spec.TILE_H},
                       "sprites": sprites}, indent=2)
    path = os.path.join(out, "manifest.json")
    with open(path + ".tmp", "w", encoding="utf-8", newline="\n") as f:
        f.write(text + "\n")
    os.replace(path + ".tmp", path)
    return len(sprites)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--theme", default="nexus")
    ap.add_argument("--only")
    ap.add_argument("--raw")
    ap.add_argument("--out")
    ap.add_argument("--draft", action="store_true")
    args = ap.parse_args()
    try:
        spec.use(args.theme)
        names = spec.select(args.only)
    except ValueError as e:
        print(e, file=sys.stderr)
        return 2
    if args.draft and spec.THEME == "nexus":
        print("--draft: requires a theme other than 'nexus'", file=sys.stderr)
        return 2
    raw = args.raw or spec.RAW_DIR
    out = args.out or spec.OUT_DIR
    os.makedirs(out, exist_ok=True)
    try:
        for name in names:
            path = os.path.join(out, f"{name}.png")
            strip(name, raw).save(path + ".tmp", "PNG", optimize=True)
            os.replace(path + ".tmp", path)
        count = write_manifest(out, draft=args.draft)
    except (OSError, ValueError) as e:
        print(f"assemble: {e}", file=sys.stderr)
        return 1
    print(f"[assemble] {len(names)} strips, manifest with {count} sprites")
    return 0


if __name__ == "__main__":
    sys.exit(main())
