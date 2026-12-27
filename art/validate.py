"""Check the shipped floor art against spec.py.

python art/validate.py [--theme ID] [MANIFEST]
Exit 0: no problem. 1: problems, one line each. 2: no manifest, not JSON, or bad theme.
"""
import argparse
import json
import os
import sys

import numpy as np
from PIL import Image

import spec
from assemble import tile_mask

FIELDS = ("file", "frame_w", "frame_h", "frames", "fps", "loop", "anchor")
GLOW = "tile_floor_glow"
RECOLOUR_ENV = ("desk", "nexus_core", "pylon", "plant")


def same(a, b):
    """Equal in value and in JSON type: 1, 1.0 and true are three things."""
    if isinstance(a, list) and isinstance(b, list):
        return len(a) == len(b) and all(same(x, y) for x, y in zip(a, b))
    return type(a) is type(b) and a == b


class Report:
    def __init__(self):
        self.problems = []

    def __call__(self, name, what, expected, found):
        self.problems.append(f"{name}: {what}, expected {expected}, found {found}")


def check_manifest(data, report):
    """The usable sprite entries, by name."""
    if not isinstance(data, dict):
        report("manifest", "top level", "an object", type(data).__name__)
        return {}
    if set(data) != {"schema", "tile", "sprites"}:
        report("manifest", "fields", "schema, tile, sprites", ", ".join(sorted(data)))
    if not same(data.get("schema"), spec.SCHEMA):
        report("manifest", "schema", spec.SCHEMA, data.get("schema"))
    tile = {"w": spec.TILE_W, "h": spec.TILE_H}
    found = data.get("tile")
    if not (isinstance(found, dict) and set(found) == set(tile)
            and all(same(found[k], tile[k]) for k in tile)):
        report("manifest", "tile", tile, found)
    sprites = data.get("sprites")
    if not isinstance(sprites, dict):
        report("manifest", "sprites", "an object", type(sprites).__name__)
        return {}
    for name in spec.SPRITES:
        if name not in sprites:
            report(name, "manifest entry", "present", "missing")
    usable = {}
    for name, entry in sprites.items():
        if name not in spec.SPRITES:
            report(name, "manifest entry", "not in spec.py", "present")
            continue
        if not isinstance(entry, dict):
            report(name, "manifest entry", "an object", type(entry).__name__)
            continue
        if set(entry) != set(FIELDS):
            report(name, "fields", ", ".join(FIELDS), ", ".join(sorted(entry)))
        right_file = same(entry.get("file"), f"{name}.png")
        if not right_file:
            report(name, "file", f"{name}.png", entry.get("file"))
        for key, value in spec.SPRITES[name].items():
            if key in entry and not same(entry[key], value):
                report(name, key, value, entry[key])
        if right_file:
            usable[name] = entry
    if list(sprites) != [n for n in spec.SPRITES if n in sprites] and set(sprites) <= set(spec.SPRITES):
        report("manifest", "sprite order", "as in spec.py", "different")
    return usable


def load(name, entry, folder, report):
    """Frames as an array (n, h, w, 4), or None."""
    s = spec.SPRITES[name]
    path = os.path.realpath(os.path.join(folder, entry["file"]))
    root = os.path.realpath(folder)
    if not path.startswith(root + os.sep):
        report(name, "file", f"inside {folder}", entry["file"])
        return None
    if not os.path.isfile(path):
        report(name, "file", entry["file"], "missing")
        return None
    try:
        with open(path, "rb") as f:
            head = f.read(26)
        with Image.open(path) as im:
            px = np.array(im)
            size = im.size
    except (OSError, SyntaxError, ValueError) as e:
        report(name, "file", "a readable PNG", e)
        return None
    if head[:8] != b"\x89PNG\r\n\x1a\n" or head[24] != 8 or head[25] != 6:
        report(name, "format", "RGBA PNG, 8 bit", "another format")
        return None
    want = (s["frame_w"] * s["frames"], s["frame_h"])
    if size != want:
        report(name, "strip size", want, size)
        return None
    return px.reshape(s["frame_h"], s["frames"], s["frame_w"], 4).swapaxes(0, 1)


def check_tiles(strips, report):
    mask = np.where(tile_mask(), 255, 0)
    y, x = np.mgrid[0:spec.TILE_H, 0:spec.TILE_W] + 0.5
    rim = tile_mask() & (np.abs(x - 64) + 2 * np.abs(y - 32) >= 60)
    # u and v in half tiles; every border's middle lies on one of the lines u = v, u = -v
    u, v = (x - 64) / 64, (y - 32) / 32
    aside = np.minimum(np.abs(u + v), np.abs(u - v)) / 2
    along = np.maximum(np.abs(u + v), np.abs(u - v)) / 2
    mouth = aside <= 0.06           # where a glow tile's channel runs in under the stud
    tiles = [n for n in spec.TILES if n in strips]
    for name in tiles:
        for i, f in enumerate(strips[name]):
            wrong = int((f[..., 3] != mask).sum())
            if wrong:
                report(name, f"alpha of frame {i}", "the tile mask", f"{wrong} pixels differ")
    for i, name in enumerate(tiles):
        for other in tiles[:i + 1]:
            band = rim & ~mouth if GLOW in (name, other) else rim
            mine, its = (strips[n][:, band, :3].astype(int) for n in (name, other))
            worst = int(np.abs(mine[:, None] - its[None]).max())
            if worst > 8:
                report(name, f"edge band against {other}", "at most 8 apart", worst)
    if GLOW in strips and "tile_floor_a" in strips:
        plain = strips["tile_floor_a"][0, ..., :3].astype(int)
        end = (aside <= 0.03) & (along >= 0.44) & (along <= 0.47)
        studs = {"upper right": (x > 64) & (y < 32), "lower right": (x > 64) & (y > 32),
                 "lower left": (x < 64) & (y > 32), "upper left": (x < 64) & (y < 32)}
        for i, f in enumerate(strips[GLOW]):
            change = np.abs(f[..., :3].astype(int) - plain).max(-1)
            for where, side in studs.items():
                most = int(change[end & side].max())
                if most <= 100:
                    report(GLOW, f"channel at the {where} stud in frame {i}",
                           "more than 100 from tile_floor_a", most)
    lo, hi = spec.FLOOR_LUMA
    for name in ("tile_floor_a", "tile_floor_b"):
        if name in strips:
            f = strips[name]
            luma = float((f[..., :3] @ [0.2126, 0.7152, 0.0722])[f[..., 3] == 255].mean())
            if not lo <= luma <= hi:
                report(name, "mean luma", f"{lo} to {hi}", f"{luma:.1f}")


def check_sprite(name, frames, report):
    edge = np.ones(frames.shape[1:3], bool)
    edge[1:-1, 1:-1] = False
    if name == "fx_ambient":
        level = 24
    elif name == "desk_screen_on":
        level = 64
    else:
        level = 128
    for i, f in enumerate(frames):
        a = f[..., 3]
        if a[edge].any():
            report(name, f"outer pixel ring of frame {i}", "alpha 0", f"up to {a[edge].max()}")
        share = float((a > level).mean())
        if share < 0.03:
            report(name, f"covered area of frame {i}", "at least 3 %", f"{share:.1%}")
        near = np.pad(a > 0, 1)
        touch = np.zeros(a.shape, bool)
        for dy in (0, 1, 2):
            for dx in (0, 1, 2):
                touch |= near[dy:dy + a.shape[0], dx:dx + a.shape[1]]
        black = int((touch & (a == 0) & (f[..., :3].max(-1) == 0)).sum())
        if black:
            report(name, f"colour bleed of frame {i}", "no black next to the picture",
                   f"{black} pixels")


def check_motion(name, frames, report):
    n = len(frames)
    if n == 1:
        return
    if name.endswith("_done"):
        if spec.THEME == "nexus":
            pairs = [(i, i + 1) for i in range(5)]
        else:
            pairs = [(i, i + 1) for i in range(n - 1) if (i + 1) / n < 0.7]
    else:
        pairs = [(i, (i + 1) % n) for i in range(n)]
    for a, b in pairs:
        # weigh colour by alpha, so that invisible pixels do not count as motion
        fa, fb = (np.dstack([f[..., :3].astype(float) * f[..., 3:] / 255, f[..., 3]])
                  for f in (frames[a], frames[b]))
        moved = int((np.abs(fa - fb).max(-1) > 16).sum())
        if moved < 20:
            report(name, f"frames {a} and {b}", "at least 20 pixels changed", moved)


def _iou(mask_a, mask_b):
    union = int((mask_a | mask_b).sum())
    return int((mask_a & mask_b).sum()) / union if union else 0.0


def check_theme_rules(strips, report):
    """Extra rules for non-default themes (docs/design/themes.md section 4.4)."""
    for name, s in spec.SPRITES.items():
        frames = s["frames"]
        lo = spec.DEFAULT_SPRITES[name]["frames"] if name in spec.DEFAULT_SPRITES else 1
        if not lo <= frames <= 24:
            report(name, "frames", f"{lo} to 24", frames)
        width = s["frame_w"] * frames
        if width > 8192:
            report(name, "strip width", "at most 8192", width)
        if frames > 1 and not 4 <= s["fps"] <= 24:
            report(name, "fps", "4 to 24", s["fps"])
        if name.endswith("_done") and s["fps"] > 0:
            ms = 1000.0 * frames / s["fps"]
            if ms > 800.0 + 1e-6:
                report(name, "done duration", "at most 800 ms", f"{ms:.1f} ms")

    idle_masks = {}
    for role in spec.ROLES:
        name = f"agent_{role}_idle"
        if name in strips:
            idle_masks[role] = strips[name][0, ..., 3] > 128
    roles = list(idle_masks)
    for i, r1 in enumerate(roles):
        for r2 in roles[i + 1:]:
            iou = _iou(idle_masks[r1], idle_masks[r2])
            if iou > 0.80:
                report(f"agent_{r1}_idle", f"silhouette IoU against agent_{r2}_idle",
                       "at most 0.80", f"{iou:.2f}")

    recolour_targets = [f"agent_{r}_idle" for r in spec.ROLES] + list(RECOLOUR_ENV)
    for name in recolour_targets:
        if name not in strips:
            continue
        ref_path = os.path.join(spec.DEFAULT_OUT_DIR, f"{name}.png")
        if not os.path.isfile(ref_path):
            report(name, "default reference", ref_path, "missing")
            continue
        with Image.open(ref_path) as im:
            ref_w = spec.DEFAULT_SPRITES[name]["frame_w"]
            ref_h = spec.DEFAULT_SPRITES[name]["frame_h"]
            ref_frame = np.array(im.crop((0, 0, ref_w, ref_h)).convert("RGBA"))
        iou = _iou(strips[name][0, ..., 3] > 128, ref_frame[..., 3] > 128)
        if iou > 0.85:
            report(name, "silhouette IoU against default", "at most 0.85", f"{iou:.2f}")

    for role in spec.ROLES:
        for state in ("idle", "work"):
            name = f"agent_{role}_{state}"
            if name not in strips:
                continue
            for i, f in enumerate(strips[name]):
                hits = int((f[20:45, 98:123, 3] > 128).sum())
                if hits:
                    report(name, f"glyph box of frame {i}", "no pixel with alpha > 128",
                           f"{hits} pixels")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--theme", default="nexus")
    ap.add_argument("manifest", nargs="?")
    args = ap.parse_args()
    try:
        spec.use(args.theme)
    except ValueError as e:
        print(e, file=sys.stderr)
        return 2
    path = args.manifest or spec.MANIFEST
    try:
        with open(path, encoding="utf-8") as f:
            data = json.load(f)
    except (OSError, ValueError) as e:
        print(f"validate: cannot read {path}: {e}", file=sys.stderr)
        return 2
    folder = os.path.dirname(os.path.abspath(path))
    report = Report()
    entries = check_manifest(data, report)
    strips = {}
    for name in spec.SPRITES:
        if name in entries:
            frames = load(name, entries[name], folder, report)
            if frames is not None:
                strips[name] = frames
    check_tiles(strips, report)
    for name, frames in strips.items():
        if name not in spec.TILES:
            check_sprite(name, frames, report)
        check_motion(name, frames, report)
    if spec.THEME != "nexus":
        check_theme_rules(strips, report)
    # equal in size and anchor by the table; this holds even if the table is edited
    a, b = entries.get("desk"), entries.get("desk_screen_on")
    if a and b:
        for key in ("frame_w", "frame_h", "anchor"):
            if a.get(key) != b.get(key):
                report("desk_screen_on", f"{key} against desk", a.get(key), b.get(key))
    total = sum(e.stat().st_size for e in os.scandir(folder) if e.is_file())
    if total >= spec.MAX_BYTES:
        limit_mb = spec.MAX_BYTES / 1048576
        report("manifest", "folder size", f"below {limit_mb:g} MB", f"{total / 1048576:.2f} MB")

    for line in report.problems:
        print(line)
    print(f"[validate] {len(strips)} strips read, {len(report.problems)} problems, "
          f"{total / 1048576:.2f} MB")
    return 1 if report.problems else 0


if __name__ == "__main__":
    sys.exit(main())
