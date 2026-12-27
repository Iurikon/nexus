"""Review images from the shipped strips, drawn by the rules the app follows.

python art/preview.py [--theme ID] [--manifest MANIFEST] [--out DIR]
"""
import argparse
import json
import os
import sys

from PIL import Image, ImageDraw, ImageFont

import spec

COLS, ROWS = 14, 12
MOCK_SIZE = (1792, 1088)
MARKS = {"designer": "#F08A5D", "artist": "#E8E8E8", "implementer": "#4D7CFE",
         "reviewer": "#F08A5D", "tester": "#E8E8E8", "lead": "#4D7CFE"}
DESKS = [("designer", 1, 3, "work"), ("artist", 1, 7, "talk"), ("implementer", 4, 9, "work"),
         ("reviewer", 9, 1, "idle"), ("tester", 10, 4, "error"), ("lead", 9, 8, "done")]
PYLONS = [(4, 5), (2, 9), (13, 3), (12, 9)]
PLANTS = [(0, 0), (13, 0), (0, 11), (13, 11), (7, 1), (7, 11)]
AGENT_OFFSET = (28, -2)


class Art:
    def __init__(self, manifest):
        with open(manifest, encoding="utf-8") as f:
            self.sprites = json.load(f)["sprites"]
        folder = os.path.dirname(os.path.abspath(manifest))
        self.strips = {n: Image.open(os.path.join(folder, s["file"])).convert("RGBA")
                       for n, s in self.sprites.items()}

    def frame(self, name, i=0):
        s = self.sprites[name]
        w, h = s["frame_w"], s["frame_h"]
        i %= s["frames"]
        return self.strips[name].crop((i * w, 0, (i + 1) * w, h))

    def draw(self, canvas, name, at, i=0, mirror=False):
        if name not in self.sprites:
            return
        f = self.frame(name, i)
        if mirror:
            f = f.transpose(Image.Transpose.FLIP_LEFT_RIGHT)
        ax, ay = self.sprites[name]["anchor"]
        canvas.alpha_composite(f, (round(at[0] - ax), round(at[1] - ay)))


def contact(art, names, path):
    names = [n for n in names if n in art.sprites]
    font = ImageFont.load_default(13)
    label, gap = 20, 10
    bg = spec.PALETTE["obsidian"] if spec.THEME == "nexus" else spec.PALETTE["void"]
    if not names:
        sheet = Image.new("RGB", (320, 48), bg)
        ImageDraw.Draw(sheet).text((gap, gap), "(no strips in manifest)",
                                   fill=spec.PALETTE["ivory_shade"], font=font)
        sheet.save(path)
        return
    widths = [art.strips[n].width for n in names]
    heights = [art.strips[n].height + label + gap for n in names]
    # strips of one role side by side would be too wide; one strip per line
    sheet = Image.new("RGBA", (max(widths) + 2 * gap, sum(heights) + gap), bg)
    pen = ImageDraw.Draw(sheet)
    y = gap
    for n in names:
        s = art.sprites[n]
        pen.text((gap, y), f"{n}   {s['frames']} x {s['frame_w']}x{s['frame_h']}   {s['fps']} fps",
                 fill=spec.PALETTE["ivory_shade"], font=font)
        y += label
        sheet.alpha_composite(art.strips[n], (gap, y))
        ax, ay = s["anchor"]
        pen.line((gap + ax - 4, y + ay, gap + ax + 4, y + ay), fill=spec.PALETTE["error"])
        pen.line((gap + ax, y + ay - 4, gap + ax, y + ay + 4), fill=spec.PALETTE["error"])
        y += s["frame_h"] + gap
    sheet.convert("RGB").save(path)


def fringe(art, path):
    gap, width = 10, 1500
    places, x, y, line = [], gap, gap, 0
    for n, s in art.sprites.items():
        if x + s["frame_w"] + gap > width:
            x, y, line = gap, y + line + gap, 0
        places.append((n, x, y))
        x += s["frame_w"] + gap
        line = max(line, s["frame_h"])
    sheet = Image.new("RGBA", (width, max(y + line + gap, 48)), "#B8B8B8")
    for n, x, y in places:
        sheet.alpha_composite(art.frame(n), (x, y))
    sheet.convert("RGB").save(path)


def silhouettes(art, path):
    w, h = 240, 200
    sheet = Image.new("L", (w * len(spec.ROLES), h), 0)
    for i, role in enumerate(spec.ROLES):
        cell = Image.new("RGBA", (w, h))
        at = (105, 165)
        art.draw(cell, f"agent_{role}_work", (at[0] + AGENT_OFFSET[0], at[1] + AGENT_OFFSET[1]))
        art.draw(cell, "desk", at)
        sheet.paste(cell.getchannel("A").point(lambda a: 255 if a > 128 else 0), (i * w, 0))
    sheet.save(path)
    print("[preview] silhouettes, left to right: " + ", ".join(spec.ROLES))


def mock(art, path, path_2x):
    canvas = Image.new("RGBA", MOCK_SIZE, spec.PALETTE["void"])
    # the grid spans x from -ROWS*64 to COLS*64, y from -32 to (COLS+ROWS)*32 - 32
    ox = (MOCK_SIZE[0] - (COLS - ROWS) * 64) // 2
    oy = 200

    def cell(c, r):
        return ox + (c - r) * 64, oy + (c + r) * 32

    core = (7, 5)
    for r in range(ROWS):
        for c in range(COLS):
            name = "tile_floor_b" if (c * 7 + r * 5) % 6 == 0 else "tile_floor_a"
            if (c == core[0] or r == core[1]) and max(abs(c - core[0]), abs(r - core[1])) > 1:
                name = "tile_floor_glow"
            art.draw(canvas, name, cell(c, r), 2)
    for c in range(COLS):
        art.draw(canvas, "wall_segment", cell(c, 0))
    for r in range(ROWS):
        art.draw(canvas, "wall_segment", cell(0, r), mirror=True)

    items = [(core[0] + core[1], core[0], "nexus_core", core, None)]
    items += [(c + r, c, "pylon", (c, r), None) for c, r in PYLONS]
    items += [(c + r, c, "plant", (c, r), None) for c, r in PLANTS]
    items += [(c + 0.5 + r, c + 0.5, role, (c + 0.5, r), state) for role, c, r, state in DESKS]
    for k, (_, _, name, where, state) in enumerate(sorted(items, key=lambda t: t[:2])):
        at = cell(*where)
        if state is None:
            art.draw(canvas, name, at, k)
            continue
        mark = Image.new("RGBA", canvas.size)
        pts = [(at[0] + 64 * (x + y), at[1] + 32 * (x - y))
               for x, y in ((-0.98, -0.48), (0.98, -0.48), (0.98, 0.48), (-0.98, 0.48))]
        ImageDraw.Draw(mark).line(pts + pts[:2], fill=MARKS[name], width=2, joint="curve")
        canvas.alpha_composite(mark)
        frame = -1 if state == "done" else 0
        art.draw(canvas, f"agent_{name}_{state}", (at[0] + AGENT_OFFSET[0], at[1] + AGENT_OFFSET[1]),
                 frame)
        art.draw(canvas, "desk", at)
        if state in ("work", "talk"):
            art.draw(canvas, "desk_screen_on", at)
    canvas.convert("RGB").save(path)
    x, y = (MOCK_SIZE[0] - 896) // 2, (MOCK_SIZE[1] - 544) // 2
    canvas.crop((x, y, x + 896, y + 544)).resize((1792, 1088), Image.Resampling.NEAREST) \
        .convert("RGB").save(path_2x)


def compare(art, path):
    """Per sprite, default frame 0 and theme frame 0 side by side."""
    font = ImageFont.load_default(13)
    gap, label = 10, 20
    default_manifest = os.path.join(spec.DEFAULT_OUT_DIR, "manifest.json")
    default_art = Art(default_manifest) if os.path.isfile(default_manifest) else None
    names = list(art.sprites)
    if not names:
        sheet = Image.new("RGB", (320, 48), spec.PALETTE["void"])
        ImageDraw.Draw(sheet).text((gap, gap), "(no strips in manifest)",
                                   fill=spec.PALETTE["ivory_shade"], font=font)
        sheet.save(path)
        return
    cols = 4
    cells = []
    for n in names:
        s = art.sprites[n]
        w, h = s["frame_w"], s["frame_h"]
        cells.append((n, w * 2 + gap, h + label))
    col_w = max(c[1] for c in cells)
    rows_h = []
    for r in range(0, len(cells), cols):
        rows_h.append(max(c[2] for c in cells[r:r + cols]))
    sheet = Image.new("RGBA", (cols * (col_w + gap) + gap, sum(rows_h) + (len(rows_h) + 1) * gap),
                      spec.PALETTE["void"])
    pen = ImageDraw.Draw(sheet)
    y = gap
    for r_idx, r in enumerate(range(0, len(cells), cols)):
        for c_idx, (n, _, _) in enumerate(cells[r:r + cols]):
            x = gap + c_idx * (col_w + gap)
            s = art.sprites[n]
            w = s["frame_w"]
            pen.text((x, y), n, fill=spec.PALETTE["ivory_shade"], font=font)
            if default_art and n in default_art.sprites:
                sheet.alpha_composite(default_art.frame(n, 0), (x, y + label))
            sheet.alpha_composite(art.frame(n, 0), (x + w + gap, y + label))
        y += rows_h[r_idx] + gap
    sheet.convert("RGB").save(path)


def states(art, path):
    """Per role and state, eight evenly spaced frames at zoom 2."""
    font = ImageFont.load_default(13)
    gap, label = 10, 20
    rows = [(role, state, f"agent_{role}_{state}")
            for role in spec.ROLES for state in spec.STATES
            if f"agent_{role}_{state}" in art.sprites]
    if not rows:
        sheet = Image.new("RGB", (320, 48), spec.PALETTE["void"])
        ImageDraw.Draw(sheet).text((gap, gap), "(no agent strips in manifest)",
                                   fill=spec.PALETTE["ivory_shade"], font=font)
        sheet.save(path)
        return
    fw = max(art.sprites[n]["frame_w"] for _, _, n in rows) * 2
    fh = max(art.sprites[n]["frame_h"] for _, _, n in rows) * 2
    sheet = Image.new("RGBA", (8 * fw + 2 * gap, len(rows) * (fh + label + gap) + gap),
                      spec.PALETTE["void"])
    pen = ImageDraw.Draw(sheet)
    y = gap
    for role, state, n in rows:
        s = art.sprites[n]
        pen.text((gap, y), f"{role} / {state} ({s['frames']}f @ {s['fps']} fps)",
                 fill=spec.PALETTE["ivory_shade"], font=font)
        y += label
        for k in range(8):
            idx = int(k * s["frames"] / 8)
            f = art.frame(n, idx)
            f2 = f.resize((f.width * 2, f.height * 2), Image.Resampling.NEAREST)
            sheet.alpha_composite(f2, (gap + k * fw, y))
        y += fh + gap
    sheet.convert("RGB").save(path)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--theme", default="nexus")
    ap.add_argument("--manifest")
    ap.add_argument("--out")
    args = ap.parse_args()
    try:
        spec.use(args.theme)
    except ValueError as e:
        print(e, file=sys.stderr)
        return 2
    manifest = args.manifest or spec.MANIFEST
    out_dir = args.out or spec.PREVIEW_DIR
    os.makedirs(out_dir, exist_ok=True)
    out = lambda n: os.path.join(out_dir, n)
    try:
        art = Art(manifest)
    except (OSError, ValueError, KeyError) as e:
        print(f"preview: {e}", file=sys.stderr)
        return 1
    contact(art, spec.GROUPS["environment"], out("contact_environment.png"))
    contact(art, spec.GROUPS["agents_a"] + spec.GROUPS["agents_b"], out("contact_agents.png"))
    fringe(art, out("contact_fringe.png"))
    silhouettes(art, out("silhouettes.png"))
    mock(art, out("floor_mock.png"), out("floor_mock_2x.png"))
    count = 6
    if spec.THEME != "nexus":
        compare(art, out("compare.png"))
        states(art, out("states.png"))
        count = 8
    print(f"[preview] {count} images in {out_dir}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
