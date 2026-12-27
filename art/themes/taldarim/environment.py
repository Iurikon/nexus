"""Tal'darim environment sprites (Blender).

Spec: docs/design/themes.md section 6.1.
Iron, ritual, hard mirror symmetry, sharp bevels (<= 0.008), odd-count spikes,
molten cracks, segmented rings, and snap-and-hold crimson energy.
"""
import math

import lib
from lib import PX, TAU, circle, wave


# --- helpers --------------------------------------------------------------------

def iron(k, mesh, *a, colour="obsidian", **kw):
    return k.lit(mesh, colour, *a, metallic=0.35, roughness=0.35, specular=0.45, **kw)


def bronze(k, mesh, *a, colour="gold", **kw):
    return k.lit(mesh, colour, *a, metallic=0.25, roughness=0.38, specular=0.40, **kw)


def snap_step(p, start, dur=0.18, overshoot=0.10):
    """0 before 'start', crisp snap with 10% overshoot over 'dur', 1 after 'start + dur'."""
    if p <= start:
        return 0.0
    u = p - start
    if u >= dur:
        return 1.0
    t = u / dur
    if t < 0.7:
        s = t / 0.7
        return (1.0 + overshoot) * (s * s * (3.0 - 2.0 * s))
    s = (t - 0.7) / 0.3
    return 1.0 + overshoot * (1.0 - s * s * (3.0 - 2.0 * s))


def snap_pulse(p, start, up=0.12, hold=0.10, down=0.28, overshoot=0.10):
    """0 -> 1+overshoot -> 1 -> 0 snap pulse on a looping phase."""
    u = (p - start) % 1.0
    if u < up:
        t = u / up
        return (1.0 + overshoot) * (t * t)
    if u < up + hold:
        t = (u - up) / hold
        return 1.0 + overshoot * (1.0 - t)
    if u < up + hold + down:
        t = (u - up - hold) / down
        return 1.0 - t * t * (3.0 - 2.0 * t)
    return 0.0


def _square(half):
    return ((-half, -half), (half, -half), (half, half), (-half, half))


def _octagon(half, cut):
    h, c = half, half - cut
    return ((-c, -h), (c, -h), (h, -c), (h, c), (c, h), (-c, h), (-h, c), (-h, -c))


def _chain(k, p0, p1, links=4, size=0.022, name="chain"):
    """Taut iron chain of interlocking angled links between p0 and p1."""
    dx, dy, dz = p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]
    dist = math.sqrt(dx * dx + dy * dy + dz * dz)
    if dist < 1e-4:
        return
    pitch = math.degrees(math.atan2(dz, math.hypot(dx, dy)))
    yaw = math.degrees(math.atan2(dy, dx))
    step = dist / links
    link_mesh = lib.box(step * 0.78, size * 0.85, size * 0.50, 0.005, 1)
    for j in range(links):
        t = (j + 0.5) / links
        loc = (p0[0] + dx * t, p0[1] + dy * t, p0[2] + dz * t)
        roll = 45 if j % 2 else -45
        iron(k, link_mesh, loc, (roll, -pitch, yaw), colour="navy", name=name)


# --- floor tiles ----------------------------------------------------------------

SLAB_COL = ("obsidian", "navy", 0.35)
PLATE_COL = ("obsidian", "navy", 0.16)
GROOVE_COL = "navy"
RIVET_COL = "gold_deep"


def _tile_base(k):
    """Iron plate with octagonal inner face and 4-sided bronze rivets on the borders."""
    k.floor(lib.flat(_square(0.75)), "void", name="groove")
    slab = lib.prism(_square(0.485), 0.0, 0.012, 0.006, 1)
    rivet = lib.gem(((0.036, 0.0, 0), (0.036, 0.014, 0), (0.014, 0.024, 0)), 4)
    for x in (-1, 0, 1):
        for y in (-1, 0, 1):
            k.floor(slab, SLAB_COL, (x, y, 0), name="slab")
    for a in (-1.5, -0.5, 0.5, 1.5):
        for b in (-1, 0, 1):
            bronze(k, rivet, (a, b, 0.010), (0, 0, 45), colour=RIVET_COL, name="rivet")
            bronze(k, rivet, (b, a, 0.010), (0, 0, 45), colour=RIVET_COL, name="rivet")
    # inner octagonal iron plate (corners cut by 0.10)
    k.floor(lib.flat(_octagon(0.425, 0.10)), GROOVE_COL, (0, 0, 0.0124), name="oct_rim")
    k.floor(lib.prism(_octagon(0.410, 0.10), 0.0, 0.007, 0.004, 1), PLATE_COL,
            (0, 0, 0.0125), name="oct_plate")


def tile_floor_a(k, i, n):
    _tile_base(k)
    # cross of two hairline grooves in navy
    for a in (0, 90):
        k.floor(lib.flat(((-0.34, -0.012), (0.34, -0.012), (0.34, 0.012), (-0.34, 0.012))),
                GROOVE_COL, (0, 0, 0.0198), (0, 0, a), name="cross_groove")
        k.floor(lib.flat(((-0.33, -0.005), (0.33, -0.005), (0.33, 0.005), (-0.33, 0.005))),
                "void", (0, 0, 0.0201), (0, 0, a), name="cross_cut")


def tile_floor_b(k, i, n):
    _tile_base(k)
    # four spearheads in navy/slate pointing at the centre, 0.22 long, 0.12 wide
    spear = lib.prism(((0.10, 0.0), (0.28, -0.06), (0.32, 0.0), (0.28, 0.06)),
                      0.0, 0.005, 0.003, 1)
    for a in (0, 90, 180, 270):
        col = ("navy", "slate", 0.30) if a in (0, 180) else ("navy", "slate", 0.20)
        k.floor(spear, col, (0, 0, 0.0195), (0, 0, a), name="spearhead")
    # cold crack through one spearhead
    crack_pts = ((0.06, -0.03), (0.14, 0.01), (0.20, -0.015), (0.29, 0.025), (0.35, -0.01))
    k.floor(lib.stroke(crack_pts, 0.011), "void", (0, 0, 0.0252), name="cold_crack")
    k.floor(lib.stroke(crack_pts, 0.005), "slate", (0.004, 0.003, 0.0250), name="cold_crack_rim")


def tile_floor_glow(k, i, n):
    _tile_base(k)
    p = i / n
    # Four separate bars forming a 45-deg turned square ring (half-diagonal 0.26)
    # Bars light up one after another over p in 0..0.65, then all flash at p=0.75 and decay
    flash = snap_pulse(p, 0.72, up=0.07, hold=0.06, down=0.18, overshoot=0.08)
    d = 0.26
    corners = ((d, 0), (0, d), (-d, 0), (0, -d))
    k.card(lib.halo_card(_square(0.22), 0.12), "cyan", 0.14 + 0.12 * flash,
           (0, 0, 0.0202), (0, 0, 45), name="ring_spill")

    for idx in range(4):
        c0 = corners[idx]
        c1 = corners[(idx + 1) % 4]
        # shorten each bar slightly at both ends so the four bars are separate
        mx, my = (c0[0] + c1[0]) * 0.5, (c0[1] + c1[1]) * 0.5
        p0 = (mx + (c0[0] - mx) * 0.76, my + (c0[1] - my) * 0.76)
        p1 = (mx + (c1[0] - mx) * 0.76, my + (c1[1] - my) * 0.76)
        bar_lit = max(snap_pulse(p, idx * 0.16, up=0.06, hold=0.08, down=0.14), flash)
        b = 0.48 + 0.52 * min(1.0, bar_lit)
        k.floor(lib.stroke((p0, p1), 0.044), "void", (0, 0, 0.0208), name="bar_bed")
        k.glow(lib.stroke((p0, p1), 0.030), "cyan_deep", (0, 0, 0.0213), bright=b, name="bar_outer")
        k.glow(lib.stroke((p0, p1), 0.020), "cyan", (0, 0, 0.0217), bright=b, name="bar_mid")
        k.glow(lib.stroke((p0, p1), 0.010), "cyan_core", (0, 0, 0.0221), bright=b, name="bar_core")

    # Small dark crimson centre diamond
    k.glow(lib.flat(_square(0.045)), "cyan_deep", (0, 0, 0.0215), (0, 0, 45),
           bright=0.6 + 0.4 * flash, name="center_mark")
    k.glow(lib.flat(_square(0.022)), "cyan_core", (0, 0, 0.0220), (0, 0, 45),
           bright=0.5 + 0.5 * flash, name="center_core")

    # Four straight channels to the studs (end at 0.48), each with a barb pair at 0.36
    # Travelling pulse runs outwards along all four channels
    dart_u = (p * 2.0) % 1.0
    dart_x = 0.25 + 0.225 * dart_u
    dart_a = math.sin(math.pi * dart_u)
    ch_b = 0.78 + 0.22 * flash
    for a in (0, 90, 180, 270):
        with k.at(rot=(0, 0, a)):
            k.card(lib.halo_card(((0.27, 0), (0.40, 0)), 0.06), "cyan", 0.15 * ch_b,
                   (0, 0, 0.0205), name="ch_spill")
            k.floor(lib.flat(((0.25, -0.028), (0.48, -0.028), (0.48, 0.028), (0.25, 0.028))),
                    "void", (0, 0, 0.0209), name="ch_bed")
            k.glow(lib.stroke(((0.25, 0), (0.48, 0)), 0.026), "cyan", (0, 0, 0.0215),
                   bright=ch_b, name="ch_main")
            k.glow(lib.stroke(((0.25, 0), (0.48, 0)), 0.012), "cyan_core", (0, 0, 0.0220),
                   bright=ch_b, name="ch_core")
            # barb pair at x = 0.36
            for s in (-1, 1):
                barb = ((0.38, s * 0.012), (0.31, s * 0.062), (0.34, s * 0.012))
                k.glow(lib.flat(barb), "cyan", (0, 0, 0.0216), bright=ch_b, name="ch_barb")
            # travelling core dart
            k.holo(lib.stroke(((dart_x - 0.04, 0), (dart_x, 0), (min(dart_x + 0.04, 0.48), 0)),
                              0.028, True),
                   "cyan_core", 0.9 * dart_a, (0, 0, 0.0226), name="ch_pulse")


# --- desk -----------------------------------------------------------------------

SCREEN_POS = (-0.62, -0.15)
SCREEN_TURN = 20


def _desk_front(x):
    """Shallow V front edge: point in middle (y=-0.46), ends at y=-0.38."""
    return -0.46 + 0.08 * min(1.0, abs(x) / 0.94)


def _desk_outline(inset=0.0):
    x1 = 0.94 - inset
    y_back = -0.02 - inset
    y_end = -0.35 + inset
    y_mid = -0.49 + inset
    return ((-x1, y_end), (0.0, y_mid), (x1, y_end), (x1, y_back), (-x1, y_back))


def desk(k, i, n):
    # Ground shadow only (no hover light: desk stands on its two wedge legs meeting at z=0.06)
    k.ground(((-0.82, -0.36), (0.0, -0.44), (0.82, -0.36), (0.82, -0.06), (-0.82, -0.06)),
             8, 0.44)

    # Altar-like slab: z 0.32 to 0.42, top in slate (luma 40..90), bevel <= 0.008
    k.lit(lib.prism(_desk_outline(0.0), 0.368, 0.42, 0.006, 1), "slate",
          metallic=0.18, roughness=0.45, specular=0.35, name="top")
    iron(k, lib.prism(_desk_outline(0.025), 0.32, 0.370, 0.006, 1), colour="obsidian", name="belly")

    # Recessed dark angular top inlay with central V-groove
    k.lit(lib.flat(_desk_outline(0.065)), "navy", (0, 0, 0.4206),
          metallic=0.25, roughness=0.40, name="top_inlay")
    k.lit(lib.flat(_desk_outline(0.10)), ("slate", "navy", 0.30), (0, 0, 0.4210),
          metallic=0.15, roughness=0.48, name="top_inner")
    # Crisp bronze V-chevron inlay on the desk top pointing to the front V apex
    bronze(k, lib.stroke(((-0.26, -0.20), (0.0, -0.38), (0.26, -0.20)), 0.020),
           (0, 0, 0.4215), name="top_chevron")

    # Bold molten cracks in the front V face (not on top!)
    for s in (-1, 1):
        cx, cy = s * 0.46, -0.424
        ang = math.degrees(math.atan2(0.14 * s, 0.92))
        k.crack(lib.box(0.92, 0.024, 0.080, 0.004, 1), "obsidian", "cyan", "cyan_core", 1.0,
                (cx, cy, 0.364), (0, 0, ang), scale=9.0, width=0.075,
                metallic=0.35, roughness=0.35, name="front_crack")

    # Thin bronze edge trim (<= 0.03 wide) along front V and ends
    rim_pts = ((-0.945, -0.02, 0.416, 0.014, 0.014),
               (-0.945, -0.352, 0.416, 0.015, 0.015),
               (0.0, -0.496, 0.416, 0.017, 0.017),
               (0.945, -0.352, 0.416, 0.015, 0.015),
               (0.945, -0.02, 0.416, 0.014, 0.014))
    bronze(k, lib.sweep(rim_pts, 32, 6, up=(0, 0, 1), smooth=None), name="rim")

    # Three bold forward spikes at each end (odd count, longest 0.14 in the middle)
    for s in (-1, 1):
        for dy, length, w in ((-0.08, 0.110, 0.030), (-0.19, 0.155, 0.040), (-0.31, 0.110, 0.030)):
            bx = s * 0.92
            spike = ((bx, dy, 0.380, w, 0.024),
                     (bx + s * length * 0.50, dy - 0.045, 0.390, w * 0.68, 0.018),
                     (bx + s * length, dy - 0.095, 0.402, 0.003, 0.003))
            iron(k, lib.sweep(spike, 8, up=(0, 0, 1), shape="blade"), colour="navy", name="end_spike")
            ridge = ((bx + s * 0.01, dy, 0.402, 0.010, 0.007),
                     (bx + s * length * 0.90, dy - 0.085, 0.408, 0.003, 0.003))
            bronze(k, lib.sweep(ridge, 6, up=(0, 0, 1), shape="blade"), colour="gold_light", name="spike_trim")

    # Two bold wedge legs meeting in a point at z=0.06 (no keel crystal)
    for s in (-1, 1):
        leg = ((s * 0.62, -0.22, 0.32, 0.092, 0.056),
               (s * 0.34, -0.24, 0.19, 0.072, 0.046),
               (0.0, -0.25, 0.06, 0.016, 0.016))
        iron(k, lib.sweep(leg, 10, up=(0, 1, 0), shape="blade"), colour="navy", name="wedge_leg")
        # Crisp bronze bevel edge along the front of each wedge leg
        edge = ((s * 0.62, -0.275, 0.315, 0.016, 0.012),
                (0.0, -0.295, 0.065, 0.005, 0.005))
        bronze(k, lib.sweep(edge, 6, up=(0, 1, 0), shape="blade"), colour="gold", name="leg_trim")
        # Four clearly readable chain links from each end to the wedge legs
        _chain(k, (s * 0.88, -0.25, 0.315), (s * 0.34, -0.24, 0.165), links=4, size=0.036, name="chain")
        # Small bronze anchor shackle where each chain meets the leg
        bronze(k, lib.box(0.040, 0.040, 0.040, 0.005, 1), (s * 0.34, -0.25, 0.165), (0, 0, 45),
               name="chain_shackle")

    # Tal'darim ritual emitter: three small iron prongs around a triangular rune-slit
    with k.at((*SCREEN_POS, 0.42), (0, 0, SCREEN_TURN)):
        iron(k, lib.prism(((-0.24, -0.04), (0.0, -0.07), (0.24, -0.04),
                           (0.20, 0.05), (-0.20, 0.05)),
                          0.0, 0.022, 0.004, 1), colour="obsidian", name="emitter_plate")
        for sx in (-0.20, 0.0, 0.20):
            prong = ((sx, 0.0, 0.02, 0.022, 0.018),
                     (sx * 1.05, -0.01, 0.068, 0.004, 0.004))
            iron(k, lib.sweep(prong, 4, up=(0, 1, 0), shape="blade"), colour="navy", name="emitter_prong")
        k.glow(lib.flat(((-0.18, -0.01), (0.0, -0.035), (0.18, -0.01), (0.0, 0.022))),
               "cyan_deep", (0, 0, 0.024), name="emitter_rune")
        k.glow(lib.flat(((-0.11, -0.005), (0.0, -0.020), (0.11, -0.005), (0.0, 0.012))),
               "cyan_core", (0, 0, 0.026), name="emitter_rune_core")

    # Short stylus holder at x=0.72, up to z=0.50 (stays <= 0.52!)
    with k.at((0.72, -0.24, 0.42)):
        iron(k, lib.gem(((0.055, 0.0, 0), (0.042, 0.052, 0), (0.032, 0.055, 0)), 4),
             (0, 0, 0), (0, 0, 45), colour="navy", name="holder_base")
        bronze(k, lib.box(0.068, 0.068, 0.012, 0.004, 1), (0, 0, 0.052), (0, 0, 45), name="holder_rim")
        # Small angled stylus resting in holder, tip at z=0.50
        iron(k, lib.gem(((0.012, 0.03, 0), (0.014, 0.065, 0), (0.0, 0.085, 0)), 4),
             (0.01, -0.01, 0.0), (15, 18, 0), colour="obsidian", name="holder_stylus")
        k.glow(lib.gem(((0.009, 0.065, 0), (0.0, 0.088, 0)), 4), "cyan_core",
               (0.01, -0.01, 0.0), (15, 18, 0), name="holder_tip")


# --- desk_screen_on -------------------------------------------------------------

def _shard_outline(w, h, tip=0.055):
    hw, hh = w / 2, h / 2
    return ((0.0, hh), (hw, hh - tip), (hw, -hh + tip), (0.0, -hh), (-hw, -hh + tip), (-hw, hh - tip))


def desk_screen_on(k, i, n):
    p = i / n
    # Step index 0..3 every quarter loop (snap + hold) + continuous scanline shimmer
    step = int(p * 4) % 4
    q_u = (p * 4) % 1.0
    flash = 1.0 if q_u < 0.22 else (0.55 + 0.45 * math.exp(-5.0 * (q_u - 0.22)))
    scan_y = -0.17 + 0.34 * ((p * 2.0) % 1.0)

    # Three upright shards, together 0.62 x 0.46 at (-0.62, -0.15, 0.84), turned 20 deg,
    # middle one tallest, gaps 0.02
    shards = (
        (-0.21, 0.19, 0.37, 0.045),
        (0.0,   0.20, 0.46, 0.060),
        (0.21,  0.19, 0.37, 0.045),
    )
    with k.at((*SCREEN_POS, 0.84), (90, 0, SCREEN_TURN)):
        k.card(lib.halo_card(((-0.30, -0.20), (0.30, -0.20), (0.30, 0.20), (-0.30, 0.20)),
                             10 * PX), "cyan", 0.20 + 0.12 * flash, (0, 0, -0.03), name="halo")
        # Crisp rising crimson scan bar across the three shards so every frame differs
        k.holo(lib.flat(((-0.29, scan_y - 0.016), (0.29, scan_y - 0.016),
                         (0.29, scan_y + 0.016), (-0.29, scan_y + 0.016))),
               "cyan_core", 0.55, (0, 0, 0.006), name="scan_bar")
        for s_idx, (sx, sw, sh, tip) in enumerate(shards):
            out = _shard_outline(sw, sh, tip)
            k.holo(lib.flat(out), "cyan_deep", 0.44, (sx, 0, 0), name="shard")
            edge = out + (out[0],)
            k.glow(lib.stroke(edge, 0.014), "cyan", (sx, 0, 0.003), bright=0.72 + 0.28 * flash,
                   name="shard_edge")
            k.glow(lib.stroke(edge, 0.006), "cyan_core", (sx, 0, 0.005), bright=flash,
                   name="shard_core")
            # Slanted data strokes jumping up one row every quarter loop
            rows = 4 if s_idx == 1 else 3
            pitch = 0.072
            for r in range(rows):
                row_id = (r + step + s_idx) % 4
                y = -0.11 + r * pitch + (0.012 * (1.0 - min(1.0, q_u * 4.0)))
                length = (0.11, 0.08, 0.13, 0.09)[row_id]
                col = "cyan_core" if row_id in (0, 2) else "cyan"
                pts = ((-length * 0.5, y - 0.012), (length * 0.5, y + 0.012))
                k.glow(lib.stroke(pts, 0.020), col, (sx, 0, 0.008),
                       bright=0.75 + 0.25 * flash, name="data_stroke")

    # Small gauge of three stacked chevrons at the left (stays within x -0.98..-0.28)
    with k.at((-0.91, -0.22, 0.74), (90, 0, SCREEN_TURN + 12)):
        k.card(lib.halo_card(((-0.06, -0.10), (0.06, -0.10), (0.06, 0.10), (-0.06, 0.10)),
                             6 * PX), "cyan", 0.22, (0, 0, -0.02), name="gauge_halo")
        active_chev = int(p * 3) % 3
        for c in range(3):
            y = -0.075 + c * 0.072
            on = c <= active_chev
            chev = ((-0.055, y - 0.018), (0.0, y + 0.024), (0.055, y - 0.018))
            k.glow(lib.stroke(chev, 0.018), "cyan" if on else "cyan_deep", (0, 0, 0.005),
                   bright=1.0 if on else 0.45, name="chevron")
            if on:
                k.glow(lib.stroke(chev, 0.008), "cyan_core", (0, 0, 0.008), name="chevron_core")

    # Faceted crimson light cone from emitter bar up to shards
    with k.at((*SCREEN_POS, 0), (0, 0, SCREEN_TURN)):
        rows = []
        for z, half, a in ((0.455, 0.21, 0.72), (0.53, 0.255, 0.36), (0.62, 0.30, 0.12)):
            rows.append(tuple((x * half, 0, z, 1, 1, 1, a * (1 - abs(x) ** 2.5))
                              for x in (-1, -0.65, -0.3, 0, 0.3, 0.65, 1)))
        k.card(lib.tint_grid(tuple(rows)), "cyan", 0.55 + 0.10 * flash, name="cone")
        k.glow(lib.box(0.42, 0.026, 0.010, 0), "cyan_core", (0, 0, 0.454), name="slit_on")


# --- nexus_core -----------------------------------------------------------------

def nexus_core(k, i, n):
    p = i / n
    k.ground(_octagon(1.32, 0.54), 5, 0.45)

    # Shell opens by 0.06 and slams shut; rings turn 60 deg in two crisp steps
    shell_open = 0.06 * snap_pulse(p, 0.12, up=0.14, hold=0.18, down=0.12, overshoot=0.10)
    ring_step = 30.0 * snap_step(p, 0.08, 0.16, 0.10) + 30.0 * snap_step(p, 0.58, 0.16, 0.10)
    heat = 0.72 + 0.28 * (shell_open / 0.06)

    # Two octagonal steps, r 1.35 and 0.92, z 0.28, molten cracks in risers
    oct_low = tuple((1.35 * math.cos(TAU * q / 8 + TAU / 16),
                     1.35 * math.sin(TAU * q / 8 + TAU / 16)) for q in range(8))
    oct_top = tuple((0.92 * math.cos(TAU * q / 8 + TAU / 16),
                     0.92 * math.sin(TAU * q / 8 + TAU / 16)) for q in range(8))
    k.crack(lib.prism(oct_low, 0.0, 0.14, 0.008, 1), "obsidian", "cyan", "cyan_core", heat,
            scale=4.5, width=0.045, metallic=0.35, roughness=0.35, name="dais_low")
    k.crack(lib.prism(oct_top, 0.135, 0.28, 0.008, 1), "navy", "cyan", "cyan_core", heat * 0.85,
            scale=5.5, width=0.040, metallic=0.35, roughness=0.35, name="dais_top")
    # Solid dark top caps so cracks show on risers, not flooding the flat top
    oct_low_in = tuple((x * 0.96, y * 0.96) for x, y in oct_low)
    oct_top_in = tuple((x * 0.95, y * 0.95) for x, y in oct_top)
    iron(k, lib.flat(oct_low_in), (0, 0, 0.141), colour="obsidian", name="dais_low_cap")
    iron(k, lib.flat(oct_top_in), (0, 0, 0.281), colour="navy", name="dais_top_cap")
    # Thin octagonal bronze trim rings
    bronze(k, lib.stroke(oct_low_in + (oct_low_in[0],), 0.024), (0, 0, 0.143), name="dais_rim_low")
    bronze(k, lib.stroke(oct_top_in + (oct_top_in[0],), 0.024), (0, 0, 0.283), name="dais_rim_top")

    # Central floor glow under the burning core
    k.card(lib.halo_card(circle(0.12), 0.56), "cyan", 0.36 + 0.09 * (shell_open / 0.06),
           (0, 0, 0.288), name="core_floor_glow")

    # Six blades, alternately z 2.70 and 1.90, base r 0.95, leaning INWARDS to r 0.35
    for idx in range(6):
        ang = idx * 60.0 + 30.0
        tall = (idx % 2 == 0)
        z_top = 2.70 if tall else 1.90
        w_base = 0.14 if tall else 0.115
        with k.at(rot=(0, 0, ang)):
            blade = ((0.95, 0, 0.22, w_base, 0.055),
                     (0.84, 0, z_top * 0.36, w_base * 1.15, 0.058),
                     (0.62, 0, z_top * 0.72, w_base * 0.72, 0.042),
                     (0.35, 0, z_top, 0.004, 0.004))
            iron(k, lib.sweep(blade, 18, up=(1, 0, 0), shape="blade"),
                 colour="obsidian" if tall else "navy", name="blade")
            # Bronze outer edge ridge (<= 0.03 wide)
            ridge = ((0.99, 0, 0.28, 0.016, 0.014),
                     (0.88, 0, z_top * 0.38, 0.018, 0.015),
                     (0.65, 0, z_top * 0.72, 0.012, 0.011),
                     (0.36, 0, z_top - 0.04, 0.003, 0.003))
            bronze(k, lib.sweep(ridge, 14, up=(1, 0, 0), shape="blade"), name="blade_trim")
            # Inner crimson/core energy slit facing the burning core
            slit = ((0.76, 0, 0.45, 0.018, 0.012),
                    (0.56, 0, z_top * 0.65, 0.014, 0.010),
                    (0.38, 0, z_top * 0.90, 0.004, 0.004))
            k.glow(lib.sweep(slit, 10, up=(1, 0, 0), shape="blade"), "cyan",
                   bright=0.75 + 0.25 * (shell_open / 0.06), name="blade_slit")
            # Anchor foot on dais
            iron(k, lib.box(0.24, 0.26, 0.12, 0.008, 1), (0.94, 0, 0.26), colour="navy", name="blade_foot")

    # Four taut chains attached directly to the blades' outer surfaces (blades at 30+60k deg)
    for ang, r_hi, z_hi in ((30, 0.85, 0.96), (150, 0.85, 0.96), (210, 0.81, 0.78), (330, 0.81, 0.78)):
        rad = math.radians(ang)
        p_hi = (r_hi * math.cos(rad), r_hi * math.sin(rad), z_hi)
        p_lo = (1.24 * math.cos(rad), 1.24 * math.sin(rad), 0.15)
        _chain(k, p_hi, p_lo, links=6, size=0.030, name="core_chain")

    # Burning core: faceted 6-sided spindle, r 0.36, z 0.75 to 2.05
    # Inner blazing heart (cyan_core / cyan crystal)
    k.halo((0, 0, 1.40), ((0, 0.56), (0.30, 0.0), (0, -0.56), (-0.30, 0.0)),
           22, "cyan", 0.34 + 0.11 * (shell_open / 0.06), behind=0.50, name="core_halo")
    heart = lib.gem(((0, 0.80, 0), (0.26, 1.15, 0), (0.30, 1.40, 1),
                     (0.26, 1.65, 0), (0, 2.00, 0)), 6)
    k.crystal(heart, "cyan", (0, 0, 0), (0, 0, 15), bright=0.85 + 0.15 * (shell_open / 0.06),
              name="core_heart")
    # Hot core spine
    spine = lib.gem(((0, 0.95, 0), (0.14, 1.40, 0), (0, 1.85, 0)), 6)
    k.glow(spine, "cyan_core", name="core_spine")

    # Black iron shell cut into 6 vertical segments by cyan gaps; opens outward by shell_open
    for idx in range(6):
        ang = idx * 60.0
        rad = math.radians(ang)
        ox, oy = (0.04 + shell_open) * math.cos(rad), (0.04 + shell_open) * math.sin(rad)
        with k.at((ox, oy, 0), (0, 0, ang)):
            seg = ((0.12, 0, 0.75, 0.020, 0.015),
                   (0.32, 0, 1.12, 0.115, 0.036),
                   (0.35, 0, 1.40, 0.125, 0.040),
                   (0.32, 0, 1.68, 0.115, 0.036),
                   (0.12, 0, 2.05, 0.020, 0.015))
            iron(k, lib.sweep(seg, 12, up=(1, 0, 0), shape="blade"), colour="obsidian", name="shell_seg")
            # Hot cyan edge along each shell segment
            edge = ((0.29, 0, 1.12, 0.012, 0.010),
                    (0.32, 0, 1.40, 0.016, 0.012),
                    (0.29, 0, 1.68, 0.012, 0.010))
            k.glow(lib.sweep(edge, 8, up=(1, 0, 0), shape="blade"), "cyan",
                   bright=0.75 + 0.25 * (shell_open / 0.06), name="shell_glow")

    # Two segmented rings, r 0.72, level at z 1.10 and z 1.70, turning 60 deg in two steps
    for z_ring, direction in ((1.10, 1), (1.70, -1)):
        with k.at((0, 0, z_ring), (0, 0, direction * ring_step)):
            for seg_i in range(6):
                a0 = seg_i * 60.0 + 7.0
                a1 = (seg_i + 1) * 60.0 - 7.0
                iron(k, lib.arc_band(0.68, 0.76, a0, a1, height=0.042, n=6),
                     (0, 0, -0.021), colour="obsidian", name="ring_seg")
                k.glow(lib.arc_band(0.66, 0.695, a0 + 2, a1 - 2, height=0.020, n=6),
                       "cyan", (0, 0, -0.010), name="ring_glow")
                k.glow(lib.arc_band(0.665, 0.680, a0 + 8, a1 - 8, height=0.012, n=4),
                       "cyan_core", (0, 0, -0.006), name="ring_core")

    # Rising embers around the burning core (continuous crisp motion on every frame)
    for e in range(8):
        eu = (p + e / 8.0) % 1.0
        ea = math.radians(e * 45.0 + 20.0 * eu)
        er = 0.42 + 0.16 * math.sin(e * 1.7)
        ez = 0.55 + 1.85 * eu
        es = 0.032 * math.sin(math.pi * eu)
        if es > 0.004:
            k.glow(lib.gem(((0, -es * 1.6, 0), (es * 0.7, 0, 0), (0, es * 1.6, 0)), 4),
                   "cyan_core" if e % 2 == 0 else "cyan",
                   (er * math.cos(ea), er * math.sin(ea), ez), name="ember")


# --- pylon ----------------------------------------------------------------------

def pylon(k, i, n):
    p = i / n
    k.ground(_octagon(0.24, 0.08), 5, 0.45)

    # Fire climbs the gap from z 0.35 to 1.20; hooks snap open 6 deg when fire arrives (p ~ 0.55)
    fire_u = p
    hook_open = 6.0 * snap_pulse(p, 0.50, up=0.14, hold=0.14, down=0.22, overshoot=0.10)

    # Angular iron foot (3-sided / hexagonal stepped base)
    iron(k, lib.gem(((0.24, 0.0, 0), (0.24, 0.055, 0), (0.18, 0.10, 0), (0.14, 0.12, 0)), 6),
         colour="obsidian", name="foot")
    bronze(k, lib.arc_band(0.17, 0.20, 0, 360, height=0.014, n=6), (0, 0, 0.095), name="foot_trim")
    k.card(lib.halo_card(circle(0.06), 0.12), "cyan", 0.35, (0, 0, 0.125), name="foot_glow")

    # Three-sided iron spike, base r 0.24, to z 1.50, split lengthwise by a gap of 0.05 (z 0.35..1.20)
    with k.at(rot=(0, 0, 45)):      # local +X is screen right
        # Solid lower shaft z 0.10..0.36
        iron(k, lib.gem(((0.18, 0.10, 0), (0.15, 0.36, 0)), 3), colour="obsidian", name="shaft_low")
        # Split left & right blades flanking the 0.05 gap from z 0.35 to 1.22
        for s in (-1, 1):
            prong = ((s * 0.085, 0, 0.34, 0.052, 0.048),
                     (s * 0.090, 0, 0.78, 0.046, 0.044),
                     (s * 0.068, 0, 1.20, 0.032, 0.032),
                     (s * 0.015, 0, 1.48, 0.004, 0.004))
            iron(k, lib.sweep(prong, 14, up=(0, 1, 0), shape="blade"), colour="obsidian", name="spike_half")
            # Thin bronze outer edge
            edge = ((s * 0.132, 0, 0.36, 0.009, 0.008),
                    (s * 0.132, 0, 0.80, 0.009, 0.008),
                    (s * 0.095, 0, 1.20, 0.007, 0.007))
            bronze(k, lib.sweep(edge, 10, up=(0, 1, 0), shape="blade"), name="spike_trim")
        # Sharp crown tip joining at z 1.20..1.50
        iron(k, lib.gem(((0.085, 1.18, 0), (0.055, 1.32, 0), (0.0, 1.50, 0)), 3),
             colour="navy", name="spike_tip")

        # Two hooks at z 1.05, 0.20 wide each, snapping open by hook_open deg
        for s in (-1, 1):
            with k.at((s * 0.08, 0, 1.02), (0, s * hook_open, 0)):
                hook = ((0.0, 0, 0.0, 0.026, 0.020),
                        (s * 0.12, 0, 0.04, 0.030, 0.022),
                        (s * 0.20, 0, 0.14, 0.020, 0.016),
                        (s * 0.16, 0, 0.24, 0.003, 0.003))
                iron(k, lib.sweep(hook, 12, up=(0, 1, 0), shape="blade"), colour="navy", name="hook")
                bronze(k, lib.sweep(((s * 0.04, 0, 0.02, 0.007, 0.006),
                                     (s * 0.19, 0, 0.14, 0.006, 0.006)),
                                    6, up=(0, 1, 0), shape="blade"), name="hook_trim")

        # Fire climbing the gap (z 0.35..1.20)
        k.halo((0, 0, 0.78), ((0, 0.40), (0.07, 0), (0, -0.40), (-0.07, 0)),
               12, "cyan", 0.34 + 0.10 * (hook_open / 6.0), behind=0.35, name="fire_halo")
        # Continuous crimson fire core in the gap
        k.glow(lib.box(0.034, 0.028, 0.80, 0.004, 1), "cyan_deep", (0, 0, 0.77), name="gap_fire")
        k.glow(lib.box(0.018, 0.020, 0.76, 0.003, 1), "cyan", (0, -0.005, 0.77), name="gap_mid")
        # Climbing bright flame surge (2 staggered tongues so loop is seamless)
        for q in range(2):
            u = (fire_u + q * 0.5) % 1.0
            fz = 0.36 + 0.82 * u
            fs = 0.042 * (0.5 + 0.5 * math.sin(math.pi * u))
            k.crystal(lib.gem(((0, -fs * 2.2, 0), (fs * 0.9, 0, 0), (0, fs * 2.6, 0)), 4),
                      "cyan", (0, -0.01, fz), bright=0.85 + 0.15 * math.sin(math.pi * u), name="flame")
            k.glow(lib.gem(((0, -fs * 1.4, 0), (fs * 0.45, 0, 0), (0, fs * 1.8, 0)), 4),
                   "cyan_core", (0, -0.018, fz), name="flame_core")


# --- plant ----------------------------------------------------------------------

def plant(k, i, n):
    p = i / n
    k.ground(circle(0.20, 6), 5, 0.45, circle(0.04, 6), 0.24)

    # Leaves snap closed by 8 deg (fast snap, hold, slow open); bud glows when closed
    close = snap_pulse(p, 0.08, up=0.14, hold=0.16, down=0.55, overshoot=0.10)
    snap_deg = 8.0 * close + 1.2 * math.sin(TAU * p)
    bud_glow = 0.42 + 0.14 * (0.5 + 0.5 * math.sin(TAU * p)) + 0.44 * min(1.0, close)

    # Iron tripod, r 0.22, z 0.10 to 0.28
    for idx in range(3):
        ang = idx * 120.0 + 30.0
        with k.at(rot=(0, 0, ang)):
            leg = ((0.22, 0, 0.10, 0.022, 0.018),
                   (0.18, 0, 0.20, 0.028, 0.022),
                   (0.13, 0, 0.28, 0.026, 0.020))
            iron(k, lib.sweep(leg, 8, up=(1, 0, 0), shape="blade"), colour="obsidian", name="tripod_leg")
    # Triangular iron basin at z 0.20..0.30
    iron(k, lib.gem(((0.08, 0.18, 0), (0.19, 0.27, 0), (0.17, 0.30, 0)), 6),
         colour="navy", name="basin")
    bronze(k, lib.arc_band(0.165, 0.192, 0, 360, height=0.016, n=6), (0, 0, 0.285), name="basin_rim")
    iron(k, lib.flat(circle(0.16, 6)), (0, 0, 0.282), colour="void", name="soil")

    # Nine blade-like leaves in 'leaf' with 'cyan' edges in a symmetric fan up to z 0.85, spread 0.34
    for idx in range(9):
        ang = idx * 40.0 + 10.0
        tall = 0.84 if idx % 3 == 0 else (0.74 if idx % 3 == 1 else 0.66)
        reach = 0.34 if idx % 3 != 0 else 0.28
        with k.at(rot=(0, 0, ang)):
            with k.at((0.05, 0, 0.27), (0, -snap_deg, 0)):
                blade = ((0.0, 0, 0.0, 0.018, 0.010),
                         (reach * 0.42, 0, (tall - 0.27) * 0.55, 0.048, 0.012),
                         (reach * 0.78, 0, (tall - 0.27) * 0.86, 0.036, 0.010),
                         (reach, 0, tall - 0.27, 0.002, 0.002))
                k.lit(lib.sweep(blade, 12, up=(0, 0, 1), shape="blade"), "leaf",
                      metallic=0.10, roughness=0.50, name="leaf")
                # Crimson edge along both sides of the blade leaf
                for s in (-1, 1):
                    edge = ((reach * 0.38, s * 0.042, (tall - 0.27) * 0.52, 0.005, 0.005),
                            (reach * 0.78, s * 0.033, (tall - 0.27) * 0.86, 0.006, 0.005),
                            (reach, 0.0, tall - 0.27, 0.002, 0.002))
                    k.glow(lib.sweep(edge, 8, up=(0, 0, 1)), "cyan",
                           bright=0.70 + 0.30 * min(1.0, close), name="leaf_edge")

    # Middle: one thorny bud (glows when leaves snap closed)
    k.halo((0, 0, 0.52), circle(0.06), 9, "cyan", 0.20 + 0.24 * bud_glow, behind=0.05, name="bud_halo")
    k.crystal(lib.gem(((0, 0.34, 0), (0.075, 0.46, 0), (0.065, 0.56, 1), (0, 0.68, 0)), 6),
              "cyan", bright=bud_glow, name="bud")
    k.glow(lib.gem(((0, 0.42, 0), (0.035, 0.52, 0), (0, 0.64, 0)), 4),
           "cyan_core", bright=bud_glow, name="bud_core")
    # Thorns around the bud base
    for t_i in range(4):
        with k.at((0, 0, 0.40), (0, 0, t_i * 90 + 45)):
            thorn = ((0.05, 0, 0, 0.012, 0.010), (0.11, 0, 0.08, 0.002, 0.002))
            iron(k, lib.sweep(thorn, 4, up=(0, 1, 0), shape="blade"), colour="obsidian", name="thorn")


# --- wall_segment ---------------------------------------------------------------

def wall_segment(k, i, n):
    y = 0.5
    k.card(lib.halo_card(((-0.48, y - 0.06), (0.48, y - 0.06), (0.48, y + 0.04),
                          (-0.48, y + 0.04)), 4 * PX), "void", 0.45, (0, 0, 0.002), name="shadow")

    # Plinth to z 0.18 with molten cracks
    k.crack(lib.box(0.98, 0.10, 0.17, 0.007, 1), "obsidian", "cyan", "cyan_core", 0.72,
            (0, y, 0.085), scale=6.5, width=0.045, metallic=0.35, roughness=0.35, name="plinth")
    bronze(k, lib.box(0.90, 0.108, 0.018, 0.005, 1), (0, y, 0.176), name="plinth_trim")

    # Dark cyan_deep energy panel behind the bars, 25% opaque, stops at posts (x -0.45..0.45)
    k.holo(lib.flat(((-0.45, 0.18), (0.45, 0.18), (0.45, 0.85), (-0.45, 0.85))),
           "cyan_deep", 0.25, (0, y + 0.012, 0), (90, 0, 0), name="panel")

    # Three crossed iron bars between posts, up to z 0.86, forming sharp diamonds
    # Top iron bar with bronze trim
    iron(k, lib.box(0.90, 0.044, 0.036, 0.006, 1), (0, y, 0.855), colour="obsidian", name="top_bar")
    bronze(k, lib.box(0.88, 0.048, 0.012, 0.004, 1), (0, y, 0.872), name="top_trim")

    # Diagonal X lattice (3 diamonds across x -0.45..0.45, z 0.18..0.85)
    bar_w = 0.022
    for seg in range(3):
        x0 = -0.45 + seg * 0.30
        x1 = x0 + 0.30
        for (ax, az, bx, bz) in ((x0, 0.19, x1, 0.84), (x0, 0.84, x1, 0.19)):
            bar = ((ax, y - 0.010, az, bar_w, 0.016), (bx, y - 0.010, bz, bar_w, 0.016))
            iron(k, lib.sweep(bar, 2, up=(0, 1, 0), shape="blade"), colour="navy", name="cross_bar")
        # Small crimson diamond stud at each crossing centre
        xm = (x0 + x1) * 0.5
        k.glow(lib.flat(((0, -0.026), (0.018, 0), (0, 0.026), (-0.018, 0))), "cyan",
               (xm, y - 0.022, 0.515), (90, 0, 0), name="diamond_stud")
        k.glow(lib.flat(((0, -0.013), (0.009, 0), (0, 0.013), (-0.009, 0))), "cyan_core",
               (xm, y - 0.026, 0.515), (90, 0, 0), name="diamond_core")

    # Square posts, 0.05 half-width, centred at x=-0.5 and 0.5, spike to z=1.05
    # Symmetric section so neighbours and mirrored wall share the corner post cleanly
    for x in (-0.5, 0.5):
        iron(k, lib.box(0.10, 0.10, 0.86, 0.007, 1), (x, y, 0.43), colour="obsidian", name="post")
        bronze(k, lib.box(0.114, 0.114, 0.028, 0.005, 1), (x, y, 0.19), name="post_band_low")
        bronze(k, lib.box(0.114, 0.114, 0.028, 0.005, 1), (x, y, 0.855), name="post_band_hi")
        iron(k, lib.gem(((0.068, 0.865, 0), (0.048, 0.94, 0), (0.0, 1.05, 0)), 4),
             (x, y, 0), (0, 0, 45), colour="navy", name="post_spike")
        # Thin crimson slit on visible faces of post
        k.glow(lib.box(0.018, 0.010, 0.50, 0), "cyan", (x, y - 0.050, 0.52), name="post_slit")
        k.glow(lib.box(0.010, 0.018, 0.50, 0), "cyan_deep", (x + 0.050, y, 0.52), name="post_slit")
        k.glow(lib.box(0.010, 0.018, 0.50, 0), "cyan_deep", (x - 0.050, y, 0.52), name="post_slit")


# --- fx_ambient -----------------------------------------------------------------

def fx_ambient(k, i, n):
    """One ember (5 px) with a short tail (12 px) rising; flares at p=0.3, dies at p=0.9."""
    p = i / n
    # Rise from y=-10 px to y=+14 px on camera plane, with slight horizontal drift
    rise_px = -10.0 + 24.0 * p
    drift_px = 3.0 * math.sin(TAU * p)
    # Flare sharply at p=0.3, decay toward p=0.9, keep halo >= 0.16 so alpha>24 covers >=3%
    flare = math.exp(-((p - 0.30) / 0.18) ** 2)
    alive = 1.0 - max(0.0, (p - 0.72) / 0.28) ** 1.6
    bright = 0.32 + 0.68 * flare * alive
    halo_a = 0.22 + 0.23 * flare * alive

    centre = lib.RIGHT * (drift_px * PX) + lib.UP * (rise_px * PX)
    with k.at(centre, lib.CAM_DEG):
        # Soft crimson halo around ember (radius ~10 px, well inside 64x64 border)
        k.card(lib.halo_card(circle(2.5 * PX, 12), 10.5 * PX), "cyan", halo_a,
               (0, -1.5 * PX, -0.02), name="ember_halo")
        # Short 12 px tapering tail below the ember
        tail_h = (9.0 + 4.5 * flare) * PX
        tail_w = (2.2 + 0.8 * flare) * PX
        tail = ((0.0, 0.0), (tail_w, -tail_h * 0.28), (0.0, -tail_h), (-tail_w, -tail_h * 0.28))
        k.holo(lib.flat(tail), "cyan", 0.40 + 0.45 * bright, (0, 0, -0.01), name="ember_tail")
        # 5 px sharp diamond ember
        s = (2.4 + 0.7 * flare) * PX
        k.glow(lib.flat(((0, s), (s * 0.75, 0), (0, -s), (-s * 0.75, 0))),
               "cyan", (0, 0, 0.0), bright=bright, name="ember_outer")
        k.glow(lib.flat(((0, s * 0.55), (s * 0.42, 0), (0, -s * 0.55), (-s * 0.42, 0))),
               "cyan_core", (0, 0, 0.01), bright=bright, name="ember_core")


BUILDERS = {
    f.__name__: f
    for f in (
        tile_floor_a,
        tile_floor_b,
        tile_floor_glow,
        desk,
        desk_screen_on,
        nexus_core,
        pylon,
        plant,
        wall_segment,
        fx_ambient,
    )
}
