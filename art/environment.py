"""Floor tiles, desk, screen, core, pylon, plant and wall (Blender).

Each builder is build(kit, i, n): add the parts of frame i of n to the kit. The
origin is the centre of the footprint, on the ground.
"""
import math

import lib
from lib import TAU, circle, crescent, rounded, wave

# --- floor ----------------------------------------------------------------------

SLAB = ("obsidian", "navy", 0.50)
PLATE = ("obsidian", "navy", 0.28)
INSET = ("navy", "slate", 0.30)


def _square(half):
    return ((-half, -half), (half, -half), (half, half), (-half, half))


def _tile_base(k):
    """The slab with its eight neighbours, so that the picture bleeds past the edge.
    Everything near the border is the same on every kind of tile."""
    k.floor(lib.flat(_square(0.75)), "void", name="groove")
    slab = lib.prism(_square(0.485), 0.0, 0.012, 0.009, 1)
    stud = lib.box(0.05, 0.05, 0.02, 0.008, 1)
    for x in (-1, 0, 1):
        for y in (-1, 0, 1):
            k.floor(slab, SLAB, (x, y, 0), name="slab")
    for a in (-1.5, -0.5, 0.5, 1.5):
        for b in (-1, 0, 1):
            k.gold(stud, (a, b, 0.012), name="stud")
            k.gold(stud, (b, a, 0.012), name="stud")
    k.floor(lib.flat(_square(0.42)), INSET, (0, 0, 0.0125), name="line")
    k.floor(lib.prism(_square(0.405), 0.0, 0.007, 0.005, 1), PLATE, (0, 0, 0.0125),
            name="plate")


def tile_floor_a(k, i, n):
    _tile_base(k)


def tile_floor_b(k, i, n):
    _tile_base(k)
    big = lib.prism(crescent(0.25, 0.115, 74), 0, 0.006, 0.004, 1)
    small = lib.prism(crescent(0.13, 0.05, 66), 0, 0.006, 0.003, 1)
    for a in (45, 225):
        k.floor(big, ("navy", "slate", 0.26), (0, 0, 0.0195), (0, 0, a), name="crescent")
        k.floor(small, ("navy", "slate", 0.12), (0, 0, 0.0195), (0, 0, a), name="crescent")


def tile_floor_glow(k, i, n):
    _tile_base(k)
    b = 0.85 + 0.15 * wave(i, n, -2)
    k.card(lib.halo_card(circle(0.23), 0.13), "cyan", 0.16 * b, (0, 0, 0.0205),
           name="spill")
    for a in range(0, 360, 90):
        end = 0.48
        with k.at(rot=(0, 0, a)):
            k.card(lib.halo_card(((0.26, 0), (0.37, 0)), 0.07), "cyan", 0.16 * b,
                   (0, 0, 0.0206), name="spill")
            k.floor(lib.flat(((0.27, -0.026), (0.475, -0.026), (0.475, 0.026),
                              (0.27, 0.026))), "void", (0, 0, 0.021), name="channel_bed")
            k.glow(lib.stroke(((0.25, 0), (end, 0)), 0.026), "cyan", (0, 0, 0.0215),
                   bright=b, name="channel")
            # a hotter spot runs out along each channel and dies at the stud
            x = 0.245 + 0.235 * i / n
            k.holo(lib.stroke(((x - 0.045, 0), (x, 0), (min(x + 0.045, end), 0)), 0.034, True),
                   "cyan_core", math.sin(math.pi * (i + 1) / (n + 1)), (0, 0, 0.0225),
                   name="pulse")
    k.floor(lib.arc_band(0.205, 0.275, 0, 360, n=48), "void", (0, 0, 0.0212),
            name="ring_bed")
    k.glow(lib.arc_band(0.225, 0.255, 0, 360, n=48), "cyan", (0, 0, 0.022), bright=b,
           name="ring")
    k.card(lib.halo_card(circle(0.05), 0.09), "violet", 0.35 * b, (0, 0, 0.022),
           name="lozenge_halo")
    for r, colour, z in ((0.088, "violet", 0.0225), (0.045, "violet_light", 0.0230)):
        k.glow(lib.flat(_square(r * 0.7071)), colour, (0, 0, z), bright=b, name="lozenge")


# --- desk -----------------------------------------------------------------------

def _front(x):
    """Front edge of the desk top: y for x in -0.95..0.95."""
    return -0.38 - 0.08 * (abs(x) / 0.95) ** 1.7


def _desk_outline(grow=0.0, steps=18):
    x1 = 0.95 + grow
    front = []
    for s in range(steps + 1):
        x = -x1 + 2 * x1 * s / steps
        front.append((x, _front(min(max(x, -0.95), 0.95)) - grow))
    return tuple(front + [(x1, -0.02 + grow), (-x1, -0.02 + grow)])


SCREEN_POS = (-0.62, -0.15)
SCREEN_TURN = 20


def desk(k, i, n):
    k.ground(((-0.86, -0.42), (0.86, -0.42), (0.86, -0.06), (-0.86, -0.06)), 12, 0.36,
             tuple((x * 0.50, y * 0.015 - 0.25) for x, y in circle(1)), 0.22)
    # top and its darker belly
    k.matte(lib.prism(_desk_outline(), 0.355, 0.42, 0.012), "slate", name="top")
    k.matte(lib.prism(_desk_outline(-0.05), 0.31, 0.356, 0.02), "navy", name="belly")
    k.matte(lib.flat(_desk_outline(-0.075)), ("slate", "slate_light", 0.30), (0, 0, 0.4205),
            name="inlay_edge")
    k.matte(lib.flat(_desk_outline(-0.095)), ("slate", "navy", 0.12), (0, 0, 0.421),
            name="inlay")
    # gold rim along the front, crescent fins at the ends
    rim = tuple((x, _front(x) - 0.008, 0.412, 0.016 + 0.006 * abs(x), 0.026)
                for x in (-0.95, -0.7, -0.45, -0.2, 0, 0.2, 0.45, 0.7, 0.95))
    k.gold(lib.sweep(rim, 40, 10, up=(0, 0, 1)), name="rim")
    for s in (-1, 1):
        fin = ((s * 0.90, 0.025, 0.415, 0.004, 0.006), (s * 0.955, -0.06, 0.422, 0.022, 0.030),
               (s * 0.985, -0.22, 0.430, 0.038, 0.044), (s * 0.965, -0.38, 0.424, 0.030, 0.036),
               (s * 0.885, -0.485, 0.410, 0.004, 0.008))
        k.gold(lib.sweep(fin, 24, 10, up=(0, 0, 1)), name="fin")
    # energy line under the rim, with its light falling off below
    line = tuple((x, _front(x) - 0.012, 0.366, 0.010, 0.012)
                 for x in (-0.88, -0.6, -0.3, 0, 0.3, 0.6, 0.88))
    k.glow(lib.sweep(line, 30, 6, up=(0, 0, 1)), "cyan", name="line")
    top, low = [], []
    for s in range(25):
        x = -0.90 + 1.80 * s / 24
        edge = min(1, (0.90 - abs(x)) / 0.12)
        top.append((x, _front(x) - 0.013, 0.360, 1, 1, 1, edge))
        low.append((x, _front(x) - 0.013, 0.245, 1, 1, 1, 0))
    mid = [(a[0], a[1], 0.31, 1, 1, 1, a[6] * 0.35) for a in top]
    k.card(lib.tint_grid((tuple(top), tuple(mid), tuple(low))), "cyan", 0.40,
           name="line_halo")
    # underneath
    for x in (-0.60, 0.60):
        rib = ((x, -0.05, 0.33, 0.045, 0.02), (x, -0.22, 0.235, 0.05, 0.03),
               (x, -0.40, 0.33, 0.045, 0.02))
        k.matte(lib.sweep(rib, 14, 8, up=(0, 0, 1)), "navy", name="rib")
    k.gold(lib.lathe(((0.17, 0.325), (0.15, 0.285), (0.10, 0.27)), 8, None), (0, -0.26, 0),
           name="keel_seat")
    k.crystal(lib.gem(((0.12, 0.29, 0), (0.135, 0.255, 1), (0, 0.10, 0)), 6), "cyan",
              (0, -0.26, 0), name="keel")
    k.halo((0, -0.26, 0.21), circle(0.06), 10, "cyan", 0.35, name="keel_halo")
    # on top: emitter bar, key slab, mug
    with k.at((*SCREEN_POS, 0.42), (0, 0, SCREEN_TURN)):
        k.matte(lib.box(0.52, 0.10, 0.03, 0.010), "obsidian", (0, 0, 0.015), name="emitter")
        k.gold(lib.box(0.05, 0.12, 0.04, 0.010), (-0.26, 0, 0.018), name="emitter_cap")
        k.gold(lib.box(0.05, 0.12, 0.04, 0.010), (0.26, 0, 0.018), name="emitter_cap")
        k.glow(lib.box(0.42, 0.026, 0.008, 0), "cyan_deep", (0, 0, 0.032), name="emitter_slit")
    with k.at((0.20, -0.27, 0.42)):
        k.matte(lib.prism(rounded(0.46, 0.15, 0.03), 0, 0.022, 0.007), "obsidian", name="keys")
        for row in range(2):
            for c in range(6):
                k.matte(lib.box(0.050, 0.044, 0.012, 0.004, 1),
                        "slate_light" if (row, c) != (0, 5) else "violet_light",
                        (-0.175 + 0.07 * c, 0.032 - 0.064 * row, 0.025), name="key")
    with k.at((0.70, -0.27, 0.42)):
        k.matte(lib.lathe(((0, 0), (0.044, 0), (0.054, 0.015), (0.054, 0.09), (0.042, 0.09),
                           (0.042, 0.072), (0, 0.072)), 24), "ivory", name="mug")
        k.glow(lib.flat(circle(0.043)), "cyan", (0, 0, 0.078), name="drink")
        k.matte(lib.torus(0.026, 0.010, 16, 6), "ivory", (0.056, 0.02, 0.046), (90, 0, 20),
                name="mug_handle")


BAR_ROWS = ((0.00, 0.34, "cyan_core"), (0.06, 0.22, "violet_light"), (0.06, 0.40, "cyan_core"))


def desk_screen_on(k, i, n):
    w, h = 0.62, 0.46
    pitch = 0.066
    with k.at((*SCREEN_POS, 0.84), (90, 0, SCREEN_TURN)):
        k.card(lib.halo_card(rounded(w, h, 0.04), 11 * lib.PX), "cyan", 0.22, (0, 0, -0.03),
               name="halo")
        k.holo(lib.flat(rounded(w, h, 0.045)), "cyan_deep", 0.38, name="panel")
        for a, b in ((-1, 1), (1, -1)):
            edge = [(x * w / 2 * 0.985, y * h / 2 * 0.985) for x, y in
                    ((a, b * 0.45), (a, b), (-a * 0.35, b))]
            k.glow(lib.stroke(tuple(edge), 0.024), "cyan_core", (0, 0, 0.004), name="corner")
        k.holo(lib.stroke(tuple(rounded(w - 0.02, h - 0.02, 0.04)) + (rounded(w - 0.02, h - 0.02,
               0.04)[0],), 0.014), "cyan", 0.8, (0, 0, 0.002), name="frame")
        k.glow(lib.flat(rounded(0.13, 0.026, 0.012)), "violet_light", (-0.20, 0.180, 0.006),
               name="tab")
        k.glow(lib.flat(circle(0.015, 12)), "cyan", (0.25, 0.180, 0.006), name="dot")
        # code scrolls up by one three-row pattern over the loop
        lo, hi = -0.200, 0.150
        for row in range(-3, 9):
            indent, length, colour = BAR_ROWS[row % 3]
            y = hi - 0.03 - row * pitch + 3 * pitch * i / n
            y0, y1 = max(y - 0.016, lo), min(y + 0.016, hi)
            if y1 - y0 < 0.004:
                continue
            fade = max(0.0, min(1.0, (y - lo) / 0.05, (hi - y) / 0.03))
            k.holo(lib.flat(((0, 0), (length, 0), (length, y1 - y0), (0, y1 - y0))), colour,
                   0.25 + 0.75 * fade, (-0.255 + indent, y0, 0.008), name="code")
    # small side panel with a turning gauge
    with k.at((-1.045, -0.235, 0.735), (90, 0, SCREEN_TURN + 14)):
        k.card(lib.halo_card(rounded(0.22, 0.26, 0.03), 8 * lib.PX), "violet", 0.25,
               (0, 0, -0.02), name="side_halo")
        k.holo(lib.flat(rounded(0.22, 0.26, 0.03)), ("violet", "navy", 0.25), 0.45,
               name="side_panel")
        out = rounded(0.21, 0.25, 0.028)
        k.glow(lib.stroke(out + (out[0],), 0.013), "violet_light", (0, 0, 0.003),
               name="side_frame")
        k.holo(lib.arc_band(0.042, 0.066, 0, 360, n=24), "cyan_deep", 0.9, (0, 0.035, 0.004),
               name="gauge_bed")
        k.glow(lib.arc_band(0.040, 0.068, 0, 110, n=10), "cyan_core", (0, 0.035, 0.006),
               (0, 0, -360 * i / n), name="gauge")
        for c in range(3):
            v = 0.045 + 0.025 * wave(i, n, c * 8 / 3)
            k.glow(lib.flat(((0, 0), (0.034, 0), (0.034, 1), (0, 1))), "cyan",
                   (-0.072 + 0.055 * c, -0.105, 0.006), scale=(1, v, 1), name="gauge_bar")
    # light cone from the emitter up to the panel
    with k.at((*SCREEN_POS, 0), (0, 0, SCREEN_TURN)):
        rows = []
        for z, half, a in ((0.455, 0.21, 0.75), (0.52, 0.245, 0.34), (0.61, 0.295, 0.10)):
            rows.append(tuple((x * half, 0, z, 1, 1, 1, a * (1 - abs(x) ** 3))
                              for x in (-1, -0.8, -0.5, 0, 0.5, 0.8, 1)))
        k.card(lib.tint_grid(tuple(rows)), "cyan", 0.60, name="cone")
        k.glow(lib.box(0.42, 0.030, 0.010, 0), "cyan_core", (0, 0, 0.453), name="slit_on")


# --- core -----------------------------------------------------------------------

def nexus_core(k, i, n):
    k.ground(circle(1.33, 48), 5, 0.45)
    step_low = ((0, 0), (1.31, 0), (1.35, 0.03), (1.35, 0.115), (1.325, 0.14), (0, 0.14))
    step_top = ((0, 0.13), (0.92, 0.13), (0.92, 0.255), (0.895, 0.28), (0, 0.28))
    k.matte(lib.lathe(step_low, 72), "navy", name="dais_low")
    k.matte(lib.lathe(step_top, 64), "slate", name="dais_top")
    for a in range(8):          # paving joints on the lower step, a rayed inlay on the upper
        k.matte(lib.flat(((0.95, -0.010), (1.20, -0.010), (1.20, 0.010), (0.95, 0.010))),
                "obsidian", (0, 0, 0.1405), (0, 0, 45 * a), name="joint")
    k.matte(lib.flat(circle(0.66, 48)), "navy", (0, 0, 0.2805), name="inlay_disc")
    k.matte(lib.flat(circle(0.60, 48)), ("navy", "slate", 0.45), (0, 0, 0.281), name="inlay_disc")
    k.gold(lib.torus(1.245, 0.026, 96, 8, 0.6), (0, 0, 0.142), name="inlay_ring")
    k.gold(lib.torus(0.80, 0.026, 72, 8, 0.6), (0, 0, 0.282), name="inlay_ring")

    for a in range(8):          # slots in the lower riser; a pulse goes round them
        turn = 22.5 + 45 * a
        gap = min((a - i) % 8, (i - a) % 8)
        b = (1.0, 0.72, 0.5, 0.42, 0.42)[gap]
        with k.at(rot=(0, 0, turn)):
            k.matte(lib.box(0.03, 0.34, 0.095, 0.01), "obsidian", (1.343, 0, 0.072),
                    name="slot_bed")
            k.glow(lib.box(0.03, 0.26, 0.045, 0.01, 1), "cyan" if gap else "cyan_core",
                   (1.352, 0, 0.074), bright=b, name="slot")
            k.card(lib.halo_card(((1.42, -0.12), (1.42, 0.12)), 0.09), "cyan",
                   0.30 * b, (0, 0, 0.006), name="slot_light")

    # four arms towards the diagonals of the screen
    arm = ((0.80, 0, 0.24, 0.13, 0.055), (0.95, 0, 0.55, 0.165, 0.060),
           (1.05, 0, 1.05, 0.150, 0.052), (0.93, 0, 1.55, 0.095, 0.040),
           (0.55, 0, 2.00, 0.004, 0.006))
    inlay = ((0.955, 0, 0.42, 0.012, 0.02), (1.045, 0, 0.72, 0.030, 0.02),
             (1.097, 0, 1.05, 0.026, 0.02), (1.055, 0, 1.36, 0.006, 0.02))
    for a in range(0, 360, 90):
        with k.at(rot=(0, 0, a)):
            k.gold(lib.sweep(arm, 30, 14, up=(1, 0, 0), curl=0.42), name="arm")
            k.gold(lib.sweep(inlay, 18, 8, up=(1, 0, 0)), colour="gold_deep", name="arm_inlay")
            k.matte(lib.box(0.30, 0.42, 0.10, 0.03), "navy", (0.79, 0, 0.30), name="arm_foot")
            k.gold(lib.box(0.22, 0.34, 0.06, 0.02), (0.80, 0, 0.36), name="arm_foot")
            k.crystal(lib.gem(((0.045, 0, 0), (0.03, 0.03, 1)), 6), "cyan", (0.955, 0, 0.32),
                      (0, 90, 0), name="arm_stud")

    drift = 0.015 * (1 - wave(i, n, 2))
    glow = 0.5 + 0.5 * wave(i, n, -2)
    k.card(lib.halo_card(circle(0.04), 0.58), "cyan", 0.42, (0, 0, 0.300), name="floor_light")

    upper = ((0, 1.62, 0), (0.24, 1.78, 1), (0.42, 2.02, 0), (0.27, 2.36, 1), (0, 2.75, 0))
    lower = ((0, 0.70, 0), (0.22, 0.90, 1), (0.34, 1.08, 0), (0.22, 1.24, 1), (0, 1.36, 0))
    outline = ((0.0, 1.27), (0.28, 0.72), (0.42, 0.28), (0.40, -0.24), (0.0, -0.86),
               (-0.40, -0.24), (-0.42, 0.28), (-0.28, 0.72))
    up = lib.UP.z
    k.halo((0, 0, 1.50), tuple((x * 0.92, y * up * 0.92) for x, y in outline), 23, "cyan",
           0.36 + 0.08 * glow, behind=0.55, name="crystal_halo")
    with k.at(rot=(0, 0, 11)):
        k.crystal(lib.gem(upper, 8), "cyan", (0, 0, drift), name="spire_up")
        k.crystal(lib.gem(lower, 8), "cyan", (0, 0, -drift), name="spire_down")
    k.halo((0, 0, 1.50), circle(0.10), 14 + 4 * glow, "violet", 0.45, behind=-0.5,
           name="heart_halo")
    k.crystal(lib.gem(((0, -0.17, 0), (0.15, -0.05, 0), (0.15, 0.05, 1), (0, 0.17, 0)), 6),
              "violet", (0, 0, 1.50), scale=0.92 + 0.12 * glow, name="heart")

    for s, colour in ((1, "cyan"), (-1, "violet_light")):
        with k.at((0, 0, 1.50), (12 * s, 8 * s, 0)):
            with k.at(rot=(0, 0, s * 45 * i / n)):
                for a in range(8):
                    k.glow(lib.arc_band(0.735, 0.775, 5, 40, 0.022, 8), colour, (0, 0, 0),
                           (0, 0, 45 * a), name="orbit")
                if s > 0:           # violet, so that they show in front of the crystal
                    for a in range(8):
                        t = TAU * (a + 0.5) / 8
                        k.crystal(lib.gem(((0, -0.080, 0), (0.036, 0, 0), (0, 0.080, 0)), 6),
                                  "violet", (0.87 * math.cos(t), 0.87 * math.sin(t), 0),
                                  (0, 0, 45 * a), name="shard")


# --- pylon ----------------------------------------------------------------------

def pylon(k, i, n):
    k.ground(circle(0.25), 5, 0.45)
    k.matte(lib.lathe(((0, 0), (0.25, 0), (0.26, 0.02), (0.26, 0.055), (0.235, 0.08),
                       (0.17, 0.08), (0.15, 0.11), (0, 0.11)), 40), ("obsidian", "navy", 0.5),
            name="foot")
    k.gold(lib.torus(0.215, 0.014, 40, 8), (0, 0, 0.082), name="foot_ring")
    k.card(lib.halo_card(circle(0.05), 0.12), "cyan", 0.42, (0, 0, 0.114), name="foot_light")
    k.halo((0, 0, 0.92), ((0, 0.42), (0.12, 0.1), (0.1, -0.35), (-0.05, -0.35), (-0.1, 0.1)),
           13, "cyan", 0.36 + 0.06 * wave(i, n), behind=0.4, name="light")
    k.gold(lib.lathe(((0, 0.09), (0.085, 0.09), (0.095, 0.115), (0.07, 0.145), (0, 0.15)), 24),
           name="socket")
    with k.at(rot=(0, 0, 45)):      # local x is now screen right
        bow = ((0.05, 0, 0.09, 0.055, 0.030), (-0.13, 0, 0.22, 0.075, 0.036),
               (-0.265, 0, 0.55, 0.088, 0.040), (-0.27, 0, 0.90, 0.070, 0.034),
               (-0.17, 0, 1.18, 0.038, 0.024), (-0.03, 0, 1.31, 0.003, 0.004))
        k.gold(lib.sweep(bow, 34, 12, up=(-1, 0, 0.2), curl=0.35), name="crescent")
        k.gold(lib.sweep(((0.10, 0, 0.10, 0.045, 0.02), (0.19, 0, 0.19, 0.035, 0.018),
                          (0.235, 0, 0.33, 0.003, 0.004)), 14, 10, up=(1, 0, -0.5), curl=0.3),
               name="spur")
        for s, (x, y, z0, z1, r, kind, turn) in enumerate((
                (-0.02, 0.0, 0.45, 1.45, 0.105, "cyan", 10),
                (0.145, -0.04, 0.52, 1.08, 0.075, "cyan", 35),
                (0.055, -0.16, 0.31, 0.72, 0.068, "violet", 0))):
            h = z1 - z0
            shard = lib.gem(((0, 0, 0), (r * 0.9, h * 0.24, 0), (r, h * 0.42, 1),
                             (r * 0.72, h * 0.72, 0), (0, h, 0)), 6)
            k.crystal(shard, kind, (x, y, z0 + 0.015 * wave(i, n, s * n / 3)), (0, 0, turn),
                      bright=0.875 + 0.125 * wave(i, n, s * n / 3 + 2), name="shard")


# --- plant ----------------------------------------------------------------------

LEAVES = (  # direction, reach, crown height, droop, half width
    (15, 0.36, 0.68, 0.22, 0.068), (70, 0.30, 0.82, 0.14, 0.062), (125, 0.34, 0.76, 0.18, 0.066),
    (185, 0.36, 0.66, 0.22, 0.068), (238, 0.36, 0.56, 0.18, 0.070), (292, 0.34, 0.52, 0.16, 0.070),
    (335, 0.35, 0.62, 0.18, 0.068))
STALKS = ((100, 0.09, 0.86), (215, 0.15, 0.76), (330, 0.13, 0.80))


def plant(k, i, n):
    k.ground(circle(0.19), 5, 0.45, circle(0.03), 0.24)
    bowl = ((0, 0.10), (0.09, 0.10), (0.16, 0.135), (0.205, 0.20), (0.22, 0.275), (0.215, 0.32),
            (0.185, 0.32), (0.18, 0.29), (0, 0.29))
    k.matte(lib.lathe(bowl, 40), ("navy", "slate", 0.55), name="pot")
    k.matte(lib.flat(circle(0.185)), "obsidian", (0, 0, 0.292), name="soil")
    k.gold(lib.torus(0.208, 0.017, 44, 8), (0, 0, 0.32), name="rim")
    k.gold(lib.torus(0.150, 0.012, 36, 8), (0, 0, 0.128), name="foot_ring")
    k.crystal(lib.gem(((0.030, 0, 0), (0.018, 0.022, 1)), 6), "cyan",
              (0.147, -0.147, 0.225), (68, 0, 45), name="pot_stud")
    for s, (turn, reach, top, droop, w) in enumerate(LEAVES):
        sway = 0.024 * wave(i, n, s * n / 7)
        lift = 0.012 * wave(i, n, s * n / 7 + 1)
        with k.at(rot=(0, 0, turn)):
            def at(u, z, half, thick, dz=0.0):
                return (0.03 + (reach - 0.03) * u, sway * u ** 1.6, z + lift * u + dz, half, thick)
            z0, z1 = 0.28, top
            body = (at(0, z0, 0.014, 0.012), at(0.22, z0 + (z1 - z0) * 0.62, w * 0.75, 0.012),
                    at(0.55, z1, w, 0.012), at(0.83, z1 - droop * 0.35, w * 0.7, 0.010),
                    at(1.0, z1 - droop, 0.002, 0.003))
            rib = (at(0.05, z0 + 0.06, 0.008, 0.008, 0.010),
                   at(0.22, z0 + (z1 - z0) * 0.62, 0.010, 0.008, 0.012),
                   at(0.55, z1, 0.011, 0.008, 0.013), at(0.83, z1 - droop * 0.35, 0.008, 0.007, 0.012),
                   at(0.97, z1 - droop * 0.88, 0.002, 0.003, 0.008))
            up = (-0.35, 0, 1)
            tone = ("leaf", "ivory", 0.10) if s % 2 else ("leaf", "obsidian", 0.12)
            k.matte(lib.sweep(body, 16, 10, up=up, curl=0.35), tone, name="leaf")
            k.matte(lib.sweep(rib, 14, 6, up=up), ("leaf", "ivory", 0.45), name="midrib")
    for s, (turn, r, z) in enumerate(STALKS):
        a = math.radians(turn)
        dx = 0.014 * wave(i, n, s * 2 + 1)
        x, y = r * math.cos(a) + dx, r * math.sin(a) - dx * 0.4
        k.matte(lib.sweep(((0, 0, 0.28, 0.009, 0.009), (x * 0.4, y * 0.4, 0.55, 0.009, 0.009),
                           (x, y, z, 0.008, 0.008)), 10, 6, up=(1, 0, 0)),
                ("leaf", "ivory", 0.25), name="stalk")
        pulse = 0.5 + 0.5 * wave(i, n, s * 2)
        k.crystal(lib.gem(((0, -0.035, 0), (0.036, 0.0, 0), (0.030, 0.03, 1), (0, 0.075, 0)), 6),
                  "violet", (x, y, z + 0.02), scale=1.15, bright=0.8 + 0.2 * pulse, name="bud")
        k.halo((x, y, z + 0.035), circle(0.03), 7, "violet", 0.28 + 0.15 * pulse, behind=0.05,
               name="bud_halo")


# --- wall -----------------------------------------------------------------------

def wall_segment(k, i, n):
    y = 0.5
    top = lambda x: 0.955 - 0.075 * (1 - (x / 0.45) ** 2)       # sagging rail
    k.card(lib.halo_card(((-0.48, y - 0.06), (0.48, y - 0.06), (0.48, y + 0.04),
                          (-0.48, y + 0.04)), 4 * lib.PX), "void", 0.45, (0, 0, 0.002),
           name="shadow")
    k.matte(lib.box(1.0, 0.10, 0.17, 0.014), ("navy", "slate", 0.35), (0, y, 0.085),
            name="plinth")
    k.gold(lib.box(0.92, 0.112, 0.022, 0.008), (0, y, 0.172), name="plinth_trim")
    k.glow(lib.box(0.60, 0.02, 0.022, 0), "cyan", (0, y - 0.046, 0.085), bright=0.8,
           name="plinth_line")
    xs = [-0.45 + 0.90 * s / 18 for s in range(19)]
    violet, cyan = lib.rgb("violet"), lib.rgb("cyan")
    rows = []
    for t, a in ((0, 0.42), (0.25, 0.30), (0.6, 0.26), (0.9, 0.34), (1, 0.42)):
        c = tuple(p + (q - p) * t for p, q in zip(violet, cyan))
        rows.append(tuple((x, y, 0.18 + (top(x) - 0.18) * t, *c, a) for x in xs))
    k.card(lib.tint_grid(tuple(rows)), "#FFFFFF", 1.0, name="panel")
    with k.at((0, y - 0.004, 0.50), (90, 0, 0)):
        for s in (-1, 1):
            k.holo(lib.flat(crescent(0.20, 0.050, 62)), "cyan", 0.75,
                   (0, 0, 0), (0, 0, 0 if s > 0 else 180), name="motif")
        k.holo(lib.flat(((0, -0.10), (0.036, 0), (0, 0.10), (-0.036, 0))), "violet_light", 0.9,
               name="motif")
    rail = tuple((x, y, top(x) + 0.012, 0.030, 0.022) for x in (-0.47, -0.3, -0.15, 0, 0.15, 0.3, 0.47))
    k.gold(lib.sweep(rail, 24, 8, up=(0, 0, 1)), name="rail")
    for x in (-0.5, 0.5):
        k.matte(lib.box(0.10, 0.10, 0.98, 0.016), ("navy", "slate", 0.55), (x, y, 0.49),
                name="post")
        k.gold(lib.box(0.115, 0.115, 0.05, 0.012), (x, y, 0.20), name="post_band")
        k.gold(lib.gem(((0.082, 0.96, 1), (0.082, 1.0, 1), (0.045, 1.05, 1)), 4), (x, y, 0),
               name="post_cap")
        k.glow(lib.box(0.026, 0.012, 0.46, 0), "cyan", (x, y - 0.050, 0.56), name="post_line")
        k.glow(lib.box(0.012, 0.026, 0.46, 0), "cyan_deep", (x + 0.050, y, 0.56),
               name="post_line")


BUILDERS = {f.__name__: f for f in (tile_floor_a, tile_floor_b, tile_floor_glow, desk,
                                    desk_screen_on, nexus_core, pylon, plant, wall_segment)}
