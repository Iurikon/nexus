"""The office constructs: shared body, six roles, five states (Blender).

build(kit, i, n) reads role and state from the sprite name. Coordinates are the
agent's own: origin on the ground, facing -Y, +X towards screen right. Sides are
-1 (screen left) and 1 (screen right).
"""
import math
from types import SimpleNamespace

from mathutils import Vector

import lib
from lib import PX, TAU, circle, crescent, rounded, wave

FACING = 25             # degrees about Z, towards the camera
HEAD = (0, 0, 1.10)
HEAD_BACK = -7          # the head looks up a little, so hats do not cover the eyes

CLOTH = {"designer": "slate_light", "tester": "teal", "implementer": "slate",
         "reviewer": "ivory_shade", "artist": "violet_cloth", "lead": "navy"}

# where the hands rest, screen left and screen right
REST = {
    "designer": ((-0.30, -0.30, 0.78), (0.27, -0.27, 0.68)),
    "tester": ((-0.27, -0.28, 0.70), (0.36, -0.30, 0.76)),
    "implementer": ((-0.29, -0.28, 0.73), (0.25, -0.32, 0.72)),
    "reviewer": ((-0.29, -0.29, 0.72), (0.44, -0.28, 0.85)),
    "artist": ((-0.29, -0.28, 0.70), (0.34, -0.29, 0.80)),
    "lead": ((-0.25, -0.31, 0.72), (0.25, -0.31, 0.72)),
}
RAISED = {"lead": ((-0.42, -0.18, 1.06), (0.44, -0.20, 1.06)),
          "reviewer": ((-0.40, -0.16, 1.20), (0.46, -0.20, 1.02))}
RAISED_DEFAULT = ((-0.40, -0.16, 1.20), (0.40, -0.18, 1.12))


def lerp(a, b, t):
    return tuple(x + (y - x) * t for x, y in zip(a, b))


# --- poses ----------------------------------------------------------------------

def make_pose(role, state, i, n):
    p = SimpleNamespace(role=role, state=state, i=i, n=n, t=i / n, body_z=0.0, head_z=0.0,
                        hand_z=0.0, shift=0.0, lean=0.0, yaw=0.0, nod=0.0, roll=0.0,
                        eyes="calm", dim=1.0, lift=0.0, droop=0.0)
    left, right = REST[role]

    def bob(size, cycles):
        p.body_z = size * wave(i, n, 0, cycles)
        p.head_z = size * wave(i, n, 1, cycles)
        p.hand_z = size * wave(i, n, 2, cycles)

    if state == "idle":
        bob(0.02, 1)
        p.eyes = "blink" if i == 5 else "calm"
    elif state == "work":
        bob(0.01, 2)
        p.lean = 6
        p.eyes = "narrow"
        left, right = work_hands(role, i, n, left, right)
    elif state == "talk":
        bob(0.008, 2)
        p.yaw = 8 * wave(i, n)
        p.nod = 5 * wave(i, n, 0, 2)
        p.eyes = "tall"
        holds = 0.35 if role != "implementer" else 0.8
        a, b = 0.5 + 0.5 * wave(i, n, -1), 0.5 + 0.5 * wave(i, n, 3)
        ka = 0.6 if role in ("reviewer", "artist", "lead") else 1.0
        left = (left[0] - 0.08 * a * ka, left[1] - 0.02 * a, left[2] + 0.22 * a * ka)
        right = (right[0] + 0.05 * b * holds, right[1], right[2] + 0.22 * b * holds)
    elif state == "done":
        p.body_z = p.head_z = p.hand_z = (0.03, 0.07, 0.10, 0.09, 0.06, 0.03, 0.01, 0.0)[i]
        u = (0.35, 0.75, 1.0, 0.95, 0.65, 0.35, 0.10, 0.0)[i]
        hi = RAISED.get(role, RAISED_DEFAULT)
        left, right = lerp(left, hi[0], u), lerp(right, hi[1], u)
        p.lift = 0.14 * u
        p.nod = -5 * u
        p.eyes = "happy" if i >= 2 else "tall"
    elif state == "error":
        p.shift = 0.01 * (1, -1, 0.4, -1, 1, -0.4)[i]
        p.body_z = -0.05 + 0.004 * wave(i, n)
        p.head_z = p.body_z - 0.015
        p.hand_z = 0.003 * wave(i, n, 2)
        p.lean = 5
        p.nod = 5
        p.roll = -14
        p.eyes = "error"
        p.dim = 0.42
        p.droop = 16
        left = (left[0] * 0.92, -0.33, 0.645)
        right = (right[0] * 0.95, -0.33, 0.655 if role != "reviewer" else 0.74)
    p.hands = {-1: left, 1: right}
    return p


def stylus_curve(u):
    """The line on the designer's blueprint, in panel units -1..1."""
    return -0.72 + 1.44 * u, -0.55 + 1.05 * math.sin(u * 2.5) ** 2 * (0.55 + 0.45 * u)


def work_hands(role, i, n, left, right):
    if role == "designer":
        a = math.radians(200 - 140 * min(i / 6, 1) + (140 * (i - 6) / 2 if i > 6 else 0))
        left = (-0.28 + 0.11 * math.cos(a), -0.34, 0.78 + 0.11 * math.sin(a))
    elif role == "tester":
        left = (-0.22, -0.34, 0.68 + 0.02 * wave(i, n, 0, 2))
        right = (right[0] + 0.035 * wave(i, n, 0, 2), right[1] + 0.02 * wave(i, n, 2, 2),
                 0.80)
    elif role == "implementer":
        rise = (0.10, 0.19, 0.0, 0.05, 0.10, 0.19, 0.0, 0.05)[i]
        right = (0.28 - 0.05 * rise, -0.36, 0.74 + rise)
        left = (-0.24, -0.34, 0.69)
    elif role == "reviewer":
        x = 0.21 + 0.21 * math.cos(TAU * i / n)
        right = (x, -0.40, 0.82 + 0.015 * (1 - x / 0.44))
    elif role == "artist":
        tip = brush_tip(i / n)
        d = brush_dir(i / n)
        right = (tip[0] - 0.42 * d[0], -0.33, tip[2] - 0.42 * d[2])
    elif role == "lead":
        s = 0.02 * wave(i, n)
        left, right = (left[0] - s, left[1], 0.74), (right[0] + s, right[1], 0.74)
    return left, right


def brush_tip(t):
    return (0.53 + 0.12 * math.sin(TAU * t), -0.33, 1.17 + 0.10 * math.sin(3 * TAU * t))


def brush_dir(t):
    a = math.radians(60 - 10 * math.sin(TAU * t))
    return math.cos(a), 0, math.sin(a)


# --- shared body ----------------------------------------------------------------

TORSO = ((0, 0.43), (0.15, 0.44), (0.205, 0.475), (0.212, 0.54), (0.190, 0.66), (0.168, 0.77),
         (0.150, 0.85), (0.11, 0.885), (0, 0.89))


@lib._cached
def shoulder(rise, band):
    """Domed crescent plate, drawn out to a point along +X."""
    around, up = 36, 10
    top = math.radians(13 if band else 90)
    verts, faces = [], []
    for v in range(up + 1):
        b = top * v / up
        for u in range(around):
            a = TAU * u / around
            x, y, z = math.cos(b) * math.cos(a), math.cos(b) * math.sin(a), math.sin(b)
            pull = max(0.0, x) ** 4
            verts.append((x + 0.60 * pull, y * (1 - 0.35 * max(0, x) ** 3),
                          z + rise * pull * (1 + 0.6 * pull)))
    for v in range(up):
        for u in range(around):
            w = (u + 1) % around
            faces.append((v * around + u, v * around + w, (v + 1) * around + w,
                          (v + 1) * around + u))
    if not band:
        faces.append(tuple(range(around))[::-1])
    return lib._from(verts, faces, 50)


def body(k, p):
    role = p.role
    cloth = CLOTH[role]
    k.crystal(lib.gem(((0.0, 0.10, 0), (0.055, 0.19, 0), (0.075, 0.235, 0)), 8), "cyan",
              bright=p.dim ** 0.5, name="tail_tip")
    k.matte(lib.lathe(((0.080, 0.225), (0.120, 0.31), (0.185, 0.44), (0.195, 0.49)), 8, None),
            (cloth, "obsidian", 0.35), name="tail")
    k.gold(lib.torus(0.084, 0.012, 24, 6), (0, 0, 0.23), name="tail_ring")
    k.matte(lib.lathe(TORSO, 40), cloth, name="torso")
    k.gold(lib.torus(0.203, 0.018, 40, 8), (0, 0, 0.492), name="belt")
    line = ((0, -0.170, 0.80, 0.020, 0.012), (0, -0.196, 0.68, 0.030, 0.012),
            (0, -0.216, 0.56, 0.018, 0.012), (0, -0.220, 0.50, 0.004, 0.008))
    k.gold(lib.sweep(line, 14, 8, up=(0, -1, 0)), name="chest_line")
    k.crystal(lib.gem(((0.034, 0, 0), (0.020, 0.022, 1)), 6), "cyan", (0, -0.185, 0.765),
              (80, 0, 0), bright=p.dim ** 0.5, name="chest_gem")
    k.gold(lib.lathe(((0.125, 0.835), (0.165, 0.855), (0.185, 0.895), (0.170, 0.895),
                      (0.135, 0.87)), 36), name="collar")

    wide = 1.4 if role == "lead" else 1.0
    rise = 1.05 if role == "lead" else 0.45
    drop = 8 if role == "lead" else 25
    for s in (-1, 1):
        size = (0.150 * wide, 0.150 * (1.1 if role == "lead" else 1), 0.105 * (wide ** 0.5))
        with k.at((s * (0.255 if wide == 1 else 0.285), 0, 0.815), (0, s * drop, 0)):
            turn = (0, 0, 0 if s > 0 else 180)
            k.gold(shoulder(rise, False), scale=size, rot=turn, name="pauldron")
            # the lead's long tips need a trim that closes on the plate, not beyond it
            grow = (1.015, 1.09, 1.0) if role == "lead" else (1.09, 1.09, 1.09)
            k.gold(shoulder(rise, True), (0, 0, -0.012), turn,
                   tuple(c * g for c, g in zip(size, grow)),
                   colour="gold_light", name="pauldron_edge")
            k.crystal(lib.gem(((0.038, 0, 0), (0.022, 0.022, 1)), 6), "cyan",
                      (s * 0.02, -0.055 * wide, 0.090 * wide ** 0.5), (32, 0, 0),
                      bright=p.dim ** 0.5, name="pauldron_gem")


VISOR_AT = (0, -0.062, -0.004)
VISOR = (0.188, 0.180, 0.152)


def visor_y(x, z):
    q = 1 - (x / VISOR[0]) ** 2 - ((z - VISOR_AT[2]) / VISOR[2]) ** 2
    return VISOR_AT[1] - VISOR[1] * math.sqrt(max(q, 0.02))


def eye(k, p, s, where=None, size=1.0):
    """One eye on the visor; 'where' moves it elsewhere, for the reviewer's lens."""
    x, z = s * 0.080, 0.004
    loc = where or (x, visor_y(x, z), z)
    colour, bright = "cyan_core", 1.0
    halo = "cyan"
    w, h, tilt = 0.036, 0.052, 0
    if p.eyes == "blink":
        w, h = 0.040, 0.011
    elif p.eyes == "narrow":
        w, h = 0.038, 0.036
    elif p.eyes == "tall":
        w, h = 0.038, 0.061
    elif p.eyes == "error":
        w, h, tilt = 0.045, 0.028, s * 24
        colour = halo = "error"
        if s > 0:
            bright = (1, 0.35, 0.9, 1, 0.45, 1)[p.i]
    turn = 0 if where else s * 22
    if p.eyes == "happy":
        arc = tuple((q * 0.046, 0, 0.026 - 0.050 * q * q, 0.0145, 0.0145)
                    for q in (-1, -0.6, -0.25, 0.25, 0.6, 1))
        k.glow(lib.sweep(arc, 14, 8, up=(0, 1, 0)), colour, (loc[0], loc[1] - 0.004, loc[2]),
               (0, 0, turn), size, name="eye")
    else:
        k.glow(lib.ball(20, 12), colour, loc, (0, tilt, turn),
               (w * size, 0.016 * size, h * size), bright=bright, name="eye")
    k.halo((loc[0], loc[1] + 0.004, loc[2]), circle(0.034, 16, max(h, 0.02) * 0.8), 4, halo,
           0.22 * bright, name="eye_halo")


def behind_lens(p):
    """The side of the eye that the reviewer's lens enlarges just now, or 0."""
    if p.role != "reviewer" or p.state != "work":
        return 0
    x = p.hands[1][0]
    near = 1 if x > 0.03 else -1
    # a little over 0.13, so that rounding cannot drop frames 2 and 6
    return near if abs(near * 0.080 - x) < 0.1301 else 0


def head(k, p):
    k.matte(lib.ball(36, 22), "ivory", scale=(0.235, 0.225, 0.226), name="head")
    k.matte(lib.ball(36, 22), "obsidian", VISOR_AT, scale=VISOR, name="visor")
    # a soft reflection on the visor
    shine = []
    for q in range(7):
        a = math.radians(112 + 50 * q / 6)
        x, z = 0.150 * math.cos(a), 0.116 * math.sin(a)
        shine.append((x, visor_y(x, z) - 0.004, z, 0.011 * math.sin(math.pi * (q + 0.6) / 7.2),
                      0.003))
    k.holo(lib.sweep(tuple(shine), 12, 6, up=(0, -1, 0)), "slate_light", 0.75, name="shine")
    for s in (-1, 1):
        if s != behind_lens(p):
            eye(k, p, s)
    if p.role in ("tester", "artist", "lead"):
        for s in (-1, 1):
            k.gold(lib.lathe(((0, 0), (0.062, 0), (0.062, 0.018), (0.040, 0.034), (0, 0.034)),
                             24), (s * 0.218, 0.01, -0.01), (0, s * 90, 0), name="ear")


def hand(k, p, s, scale=1.0, turn=(0, 0, 0)):
    x, y, z = p.hands[s]
    with k.at((x, y, z), turn, scale):
        if p.role == "implementer":
            k.gold(lib.box(0.165, 0.165, 0.130, 0.032), name="gauntlet")
            k.gold(lib.box(0.185, 0.075, 0.150, 0.022), (0, 0.075, 0), colour="gold_deep",
                   name="gauntlet_cuff")
            for q in (-1, 0, 1):
                k.gold(lib.box(0.042, 0.040, 0.060, 0.012), (q * 0.050, -0.085, 0.010),
                       colour="gold_light", name="knuckle")
        else:
            k.matte(lib.ball(20, 12), "ivory", scale=(0.066, 0.068, 0.062), name="hand")
            k.matte(lib.ball(14, 10), "ivory", (-s * 0.050, -0.030, 0.034),
                    scale=(0.028, 0.030, 0.036), name="thumb")
            k.gold(lib.torus(0.056, 0.016, 22, 8), (s * 0.012, 0.052, -0.004), (78, 0, s * 14),
                   name="cuff")


# --- roles: headgear, in head space ---------------------------------------------

def hat_designer(k, p):
    with k.at((0, 0.02, 0.135), (-8, 0, 0)):
        k.gold(lib.lathe(((0.10, 0.030), (0.28, 0.006), (0.392, -0.020), (0.402, -0.008),
                          (0.392, 0.006), (0.28, 0.034), (0.17, 0.052), (0.10, 0.055)), 56),
               name="brim")
        k.gold(lib.torus(0.300, 0.010, 56, 6, 0.8), (0, 0, 0.029), colour="gold_deep",
               name="brim_ring")
        k.matte(lib.lathe(((0.175, 0.03), (0.168, 0.085), (0.135, 0.120), (0.07, 0.138),
                           (0, 0.142)), 36), "slate_light", name="crown")
        k.gold(lib.torus(0.176, 0.014, 40, 8), (0, 0, 0.052), colour="gold_light", name="band")
        arc = tuple((0.175 * math.cos(math.radians(a)), 0, 0.085 + 0.175 * math.sin(math.radians(a)),
                     0.018, 0.012) for a in range(0, 181, 15))
        k.gold(lib.sweep(arc, 30, 8, up=(0, 1, 0)), colour="gold_light", name="drafting_arc")
        k.crystal(lib.gem(((0.034, 0, 0), (0.034, 0.03, 1), (0, 0.075, 0)), 6), "cyan",
                  (0, 0, 0.135), name="crown_gem")
        k.crystal(lib.gem(((0, -0.036, 0), (0.028, 0, 0), (0, 0.036, 0)), 6), "violet",
                  (0, 0, 0.270), name="arc_bead")


def hat_tester(k, p):
    for s in (-1, 1):
        x, z = s * 0.080, 0.004
        with k.at((x, visor_y(x, z) + 0.006, z), (90, 0, s * 20)):
            k.gold(lib.torus(0.071, 0.0155, 30, 8), scale=(1, 1.12, 1), name="goggle")
        out = 0.272 if s > 0 else 0.310     # the right one keeps clear of the glyphs
        tip = (s * out, 0.02, 0.575)
        rod = ((s * 0.095, 0.0, 0.195, 0.024, 0.024), (s * (0.055 + out * 0.32), 0.0, 0.32, 0.017, 0.017),
               (s * (0.020 + out * 0.71), 0.01, 0.46, 0.014, 0.014), (*tip, 0.013, 0.013))
        k.gold(lib.sweep(rod, 14, 8, up=(0, 1, 0)), name="antenna")
        k.gold(lib.lathe(((0.052, 0), (0.046, 0.025), (0.026, 0.045), (0, 0.045)), 20),
               (s * 0.088, 0, 0.190), (0, s * 22, 0), name="antenna_foot")
        k.crystal(lib.ball(18, 12), "cyan", tip, scale=0.056, bright=p.dim ** 0.4,
                  name="antenna_ball")
        k.halo(tip, circle(0.045), 4, "cyan", 0.38 * p.dim, behind=0.03, name="ball_halo")
    k.matte(lib.torus(0.222, 0.022, 44, 8, 1.4), "teal", (0, 0.018, 0.012), (4, 0, 0),
            name="strap")


def hat_implementer(k, p):
    k.gold(lib.box(0.50, 0.44, 0.17, 0.035), (0, 0.02, 0.205), name="helmet")
    k.gold(lib.box(0.44, 0.12, 0.34, 0.03), (0, 0.19, 0.02), colour="gold_deep", name="nape")
    k.matte(lib.box(0.10, 0.47, 0.05, 0.016), "slate", (0, 0.02, 0.292), name="helmet_ridge")
    with k.at((0, -0.225, 0.215), (-24, 0, 0)):
        k.gold(lib.box(0.47, 0.050, 0.165, 0.018), (0, 0, 0.035), colour="gold_light", name="brow")
        k.matte(lib.box(0.33, 0.020, 0.075, 0.008), "obsidian", (0, -0.024, 0.040),
                name="brow_window")
        k.glow(lib.box(0.27, 0.010, 0.020, 0), "cyan_deep", (0, -0.034, 0.040), name="brow_light")
    for s in (-1, 1):
        k.gold(lib.box(0.085, 0.27, 0.27, 0.025), (s * 0.247, 0.02, 0.005), name="ear_forge")
        k.matte(lib.box(0.060, 0.17, 0.17, 0.018), "slate", (s * 0.285, 0.0, 0.0), name="ear_block")
        k.glow(lib.box(0.012, 0.10, 0.030, 0), "violet_light", (s * 0.316, 0.0, 0.028),
               name="ear_vent")
        k.glow(lib.box(0.012, 0.10, 0.030, 0), "violet_light", (s * 0.316, 0.0, -0.030),
               name="ear_vent")


def hat_reviewer(k, p):
    hood = ((0, 0.055, -0.215, 0.185, 0.155), (0, 0.050, -0.05, 0.262, 0.225),
            (0, 0.045, 0.10, 0.254, 0.218), (0.005, 0.055, 0.26, 0.180, 0.165),
            (0.015, 0.085, 0.42, 0.108, 0.105), (0.045, 0.145, 0.565, 0.058, 0.058),
            (0.105, 0.235, 0.655, 0.026, 0.026), (0.165, 0.315, 0.670, 0.003, 0.003))
    k.matte(lib.sweep(hood, 30, 32, up=(0, 1, 0), smooth=70), "ivory_shade", name="hood")
    ring = []
    for q in range(25):
        a = TAU * q / 24
        c, s = math.cos(a), math.sin(a)
        ring.append((0.214 * c, -0.150 + 0.066 * c * c, 0.004 + 0.176 * s, 0.017, 0.014))
    k.gold(lib.sweep(tuple(ring), 48, 8, up=(0, 1, 0.01), smooth=80), name="hood_trim")
    inner = tuple((a * 0.93, b - 0.006, 0.004 + (c - 0.004) * 0.92, 0.014, 0.012)
                  for a, b, c, _, _ in ring)
    k.matte(lib.sweep(inner, 48, 8, up=(0, 1, 0.01), smooth=80), "navy", name="hood_lining")
    k.crystal(lib.gem(((0, -0.045, 0), (0.030, 0, 0), (0, 0.045, 0)), 6), "violet",
              (0, -0.172, 0.205), name="hood_gem")


def hat_artist(k, p):
    with k.at((-0.055, 0.02, 0.105), (-6, -17, 0)):
        k.matte(lib.lathe(((0.17, 0.0), (0.255, 0.018), (0.315, 0.065), (0.300, 0.115),
                           (0.215, 0.158), (0.09, 0.178), (0, 0.180)), 44, 60), "violet_cloth",
                name="beret")
        k.gold(lib.torus(0.190, 0.020, 44, 8), (0.02, 0, 0.004), name="beret_band")
        k.gold(lib.ball(12, 8), (0, 0, 0.185), scale=0.026, name="beret_nub")
    plume = ((0.150, -0.10, 0.185, 0.010, 0.010), (0.215, -0.02, 0.34, 0.045, 0.012),
             (0.170, 0.06, 0.50, 0.062, 0.013), (0.020, 0.12, 0.605, 0.066, 0.013),
             (-0.170, 0.15, 0.590, 0.052, 0.012), (-0.320, 0.16, 0.480, 0.004, 0.004))
    k.matte(lib.sweep(plume, 26, 10, up=(0.30, -0.81, 0.50), curl=0.15), "violet_light",
            name="plume")
    quill = tuple((x + 0.004, y - 0.012, z + 0.007, 0.011, 0.011) for x, y, z, _, _ in plume[:-1])
    k.matte(lib.sweep(quill, 22, 6, up=(0.30, -0.81, 0.50)), "ivory", name="plume_quill")
    k.crystal(lib.gem(((0.040, 0, 0), (0.024, 0.026, 1)), 6), "cyan", (0.150, -0.130, 0.180),
              (75, 0, 35), name="plume_pin")


def hat_lead(k, p):
    k.gold(lib.lathe(((0.196, 0), (0.212, 0.005), (0.206, 0.060), (0.188, 0.060)), 40),
           (0, 0.0, 0.098), (-6, 0, 0), name="circlet")
    for s, top, lean, w in ((-1, 0.52, 0.10, 0.050), (0, 0.700, 0.0, 0.060), (1, 0.52, 0.10, 0.050)):
        x, y = s * 0.150, -0.165 + 0.055 * abs(s)
        blade = ((x, y, 0.105, w * 0.72, 0.022),
                 (x + s * lean * 0.55, y + 0.015, 0.105 + (top - 0.105) * 0.40, w, 0.026),
                 (x + s * lean * 0.95, y + 0.055, 0.105 + (top - 0.105) * 0.72, w * 0.62, 0.018),
                 (x + s * lean * 1.0, y + 0.110, top, 0.002, 0.003))
        k.gold(lib.sweep(blade, 16, up=(0, -1, 0.15), shape="blade"),
               colour="gold_light" if s == 0 else "gold", name="crown_blade")
    k.crystal(lib.gem(((0, -0.050, 0), (0.036, 0, 0), (0, 0.050, 0)), 6), "violet",
              (0, -0.206, 0.140), name="crown_gem")


# --- roles: props, in agent space -----------------------------------------------

def prop_designer(k, p):
    x, y, z = p.hands[-1]
    with k.at((x, y - 0.03, z), (28 - p.droop, -38, 0)):       # stylus: point down, inwards
        k.gold(lib.lathe(((0, -0.19), (0.020, -0.13), (0.024, -0.05), (0.020, 0.16),
                          (0, 0.175)), 10, None), colour="gold", name="stylus")
        k.crystal(lib.gem(((0, -0.235, 0), (0.024, -0.165, 0), (0.020, -0.13, 1)), 6), "cyan",
                  bright=p.dim, name="stylus_tip")
    w, h = 0.33, 0.39
    with k.at((0.465, -0.27, 0.905 + p.lift + 0.6 * p.hand_z - 0.004 * p.droop),
              (90 - 10, -p.droop, 12)):
        k.card(lib.halo_card(rounded(w, h, 0.03), 8 * PX), "cyan", 0.24 * p.dim, (0, 0, -0.02),
               name="blueprint_halo")
        k.holo(lib.flat(rounded(w, h, 0.03)), ("cyan_deep", "slate", 0.45), 0.55 * p.dim + 0.12,
               name="blueprint")
        edge = rounded(w - 0.012, h - 0.012, 0.028)
        k.glow(lib.stroke(edge + (edge[0],), 0.017), "cyan", (0, 0, 0.003), bright=p.dim,
               name="blueprint_edge")
        for q in (-1, 0, 1):
            k.holo(lib.stroke(((q * 0.080, -h / 2 + 0.02), (q * 0.080, h / 2 - 0.02)), 0.011),
                   "cyan", 0.45 * p.dim, (0, 0, 0.002), name="blueprint_grid")
            k.holo(lib.stroke(((-w / 2 + 0.02, q * 0.095), (w / 2 - 0.02, q * 0.095)), 0.011),
                   "cyan", 0.45 * p.dim, (0, 0, 0.002), name="blueprint_grid")
        grown = 1.0
        alpha = 1.0
        if p.state == "work":
            grown = min(1.0, (p.i + 1.5) / 7.5)
            alpha = 0.4 if p.i == p.n - 1 else 1.0
        steps = max(2, round(18 * grown))
        pts = tuple((a * w * 0.5, b * h * 0.5) for a, b in
                    (stylus_curve(grown * q / steps) for q in range(steps + 1)))
        k.holo(lib.stroke(pts, 0.026), "cyan_core", alpha, (0, 0, 0.006), bright=p.dim,
               name="blueprint_curve")
        k.holo(lib.flat(circle(0.026, 14)), "violet_light", alpha, (*pts[-1], 0.009),
               bright=p.dim, name="blueprint_node")


def prop_tester(k, p):
    x, y, z = p.hands[1]
    swirl = 0 if p.state != "work" else 13 * wave(p.i, p.n, 1, 2)
    flash = p.state == "work" and p.i == 4
    kind = "cyan" if flash else "violet"
    with k.at((x + 0.035, y - 0.045, z + 0.035), (p.droop * 0.4, swirl + p.droop * 1.5, 0)):
        # origin at the neck, where the hand holds it
        k.halo((0, 0, -0.06), circle(0.10), 10 if flash else 7, kind,
               (0.45 if flash else 0.34) * p.dim, behind=0.12, name="flask_halo")
        k.crystal(lib.lathe(((0, -0.150), (0.112, -0.145), (0.122, -0.125), (0.066, -0.015),
                             (0, -0.012)), 10, None), kind if flash else "wine", bright=p.dim, name="flask_liquid")
        k.holo(lib.lathe(((0.134, -0.150), (0.136, -0.125), (0.052, 0.030), (0.045, 0.130)), 28),
               "ivory", 0.14, name="flask_glass")
        k.matte(lib.torus(0.050, 0.016, 26, 8), "ivory", (0, 0, 0.130), name="flask_lip")
        k.gold(lib.torus(0.056, 0.014, 26, 8), (0, 0, 0.040), name="flask_ring")
        if p.state in ("work", "talk", "idle"):
            for q in range(4):
                u = (p.t * (2 if p.state == "work" else 1) + q * 0.27) % 1
                a = q * 2.4
                r = 0.062 * (1 - u) + 0.012
                k.glow(lib.ball(10, 8), "cyan_core" if q % 2 else "violet_light",
                       (r * math.cos(a), -0.075 + 0.065 * u, -0.11 + 0.25 * u),
                       scale=0.0165 + 0.008 * math.sin(math.pi * u), name="bubble")


def prop_implementer(k, p):
    x, y = 0.485, -0.25
    gap = 0.012 + 0.006 * wave(p.i, p.n)
    drop = 0.0
    turn = 12.0
    if p.state == "work":
        gap = 0.010
        drop = (0.11, 0.07, 0, 0, 0, 0, 0, 0.05)[p.i]
        turn = 12 + (0, 0, 0, 18, 36, 54, 54, 72)[p.i]
    side = 0.138
    for q, kind in enumerate(("cyan", "violet", "cyan")):
        z = 0.655 + p.lift + 0.5 * p.hand_z + q * (side + gap) + (drop if q == 2 else 0)
        slip = p.droop * 0.0035 * (q - 0.5) * (1 if q != 1 else -1)
        a = turn + (0 if p.state == "work" else (0, 14, -8)[q]) + p.droop * (q - 1)
        k.crystal(lib.box(side, side, side, 0.016, 1), kind, (x + slip, y, z),
                  (0, p.droop * (0.9 if q == 2 else 0), a), bright=p.dim, name="cube")
    k.halo((x, y, 0.655 + side + p.lift), ((-0.05, -0.12), (0.05, -0.12), (0.05, 0.12),
                                           (-0.05, 0.12)), 10, "cyan", 0.32 * p.dim, behind=0.15,
           name="cube_halo")
    if p.state == "work" and p.i in (2, 3, 6, 7):
        big = p.i in (2, 6)
        at = (0.375, -0.40, 0.80 if big else 0.86)
        for q in range(4 if big else 3):
            a = math.radians(20 + q * (45 if big else 60))
            r = 0.0 if big else 0.09
            k.glow(lib.stroke(((-0.085, 0), (0.0, 0), (0.085, 0)), 0.030, True) if big
                   else lib.flat(circle(0.018, 8)), "gold_light",
                   (at[0] + r * math.cos(a), at[1] - 0.05, at[2] + r * math.sin(a)),
                   (90, -math.degrees(a), 20), name="spark")
        k.halo(at, circle(0.03), 11 if big else 6, "gold_light", 0.45 if big else 0.25,
               behind=-0.12, name="spark_halo")


def prop_reviewer(k, p):
    x, y, z = p.hands[1]
    with k.at((x, y - 0.02, z), (0, p.droop * 1.3, 12)):
        k.gold(lib.lathe(((0, -0.085), (0.024, -0.075), (0.028, 0.0), (0.020, 0.09),
                          (0.020, 0.125), (0, 0.125)), 14), name="lens_handle")
        with k.at((0, 0, 0.315), (90, 0, 0)):
            k.gold(lib.torus(0.188, 0.027, 52, 10), name="lens_frame")
            k.gold(lib.torus(0.160, 0.010, 48, 6), colour="gold_light", name="lens_bezel")
            k.holo(lib.flat(circle(0.170, 40)), "cyan", 0.20 * p.dim + 0.05, name="lens_glass")
            k.glow(lib.arc_band(0.112, 0.136, 105, 165, n=12), "cyan_core", (0, 0, 0.006),
                   bright=0.55 + 0.45 * p.dim, name="lens_shine")
            k.gold(lib.box(0.05, 0.05, 0.04, 0.012), (0, 0.205, 0), name="lens_knob")
        # the eye behind the glass is drawn larger, on the glass
        near = behind_lens(p)
        if near:
            eye(k, p, near, ((near * 0.080 - x) * 0.55, -0.012, 0.325), 1.6)
    a, b, c = p.hands[-1]
    with k.at((a - 0.02, b - 0.075, c + 0.075), (62, -4 + p.droop, -6)):
        k.matte(lib.prism(rounded(0.205, 0.245, 0.025), -0.012, 0.012, 0.006), "obsidian",
                name="tablet")
        edge = rounded(0.205, 0.245, 0.028)
        k.gold(lib.stroke(edge + (edge[0],), 0.020), (0, 0, 0.0135), name="tablet_edge")
        ticked = 2 if p.state != "work" else p.i // 2 + (1 if p.i % 2 else 0)
        for q in range(4):
            on = q < ticked
            row = 0.075 - 0.050 * q
            k.glow(lib.flat(((-0.026, -0.011), (0.074, -0.011), (0.074, 0.011), (-0.026, 0.011))),
                   "cyan" if on else "slate_light", (0, row, 0.015),
                   bright=p.dim if on else 0.8 * p.dim, name="tablet_row")
            k.glow(lib.flat(circle(0.016 if on else 0.011, 10)), "cyan_core" if on else "slate_light",
                   (-0.058, row, 0.015), bright=p.dim, name="tablet_tick")


def prop_artist(k, p):
    d = Vector(brush_dir(p.t if p.state == "work" else 0))
    if p.droop:
        d = Vector((math.cos(math.radians(24)), 0, math.sin(math.radians(24))))
    grip = Vector(p.hands[1]) + Vector((0, -0.045, 0))
    tail, tip = grip - d * 0.21, grip + d * 0.33

    def along(a, b, *stops):
        return tuple((*(a + (b - a) * u), w, w) for u, w in stops)

    k.gold(lib.sweep(along(tail, tip, (0, 0.006), (0.12, 0.019), (0.5, 0.022), (0.85, 0.017),
                           (1, 0.020)), 16, 8, up=(0, 1, 0)), name="brush")
    k.matte(lib.sweep(along(tip - d * 0.035, tip + d * 0.02, (0, 0.027), (1, 0.029)), 2, 10,
                      up=(0, 1, 0)), "ivory", name="brush_ferrule")
    k.glow(lib.sweep(along(tip + d * 0.015, tip + d * 0.125, (0, 0.028), (0.35, 0.040),
                           (0.7, 0.026), (1, 0.002)), 12, 8, up=(0, 1, 0)), "cyan",
           bright=p.dim, name="brush_tip")
    k.halo(tuple(tip + d * 0.06), circle(0.03), 6, "cyan", 0.36 * p.dim, behind=0.05,
           name="brush_halo")
    if p.state == "work":           # the paint left by the last half of the loop
        rows = []
        violet, cyan = lib.rgb("violet"), lib.rgb("cyan")
        steps = 20
        for q in range(steps + 1):
            u = q / steps
            a, b = brush_tip(p.t - 0.62 * (1 - u)), brush_tip(p.t - 0.62 * (1 - u) + 0.01)
            tx, tz = b[0] - a[0], b[2] - a[2]
            m = math.hypot(tx, tz)
            half = 0.006 + 0.028 * math.sin(math.pi * min(1, u * 0.85 + 0.05))
            c = tuple(e + (f - e) * u for e, f in zip(violet, cyan))
            d = brush_dir(p.t - 0.62 * (1 - u))
            rows.append(tuple((a[0] + 0.035 * d[0] - s * tz / m * half, a[1] - 0.045,
                               a[2] + 0.035 * d[2] + s * tx / m * half, *c, min(1.0, 2.2 * u))
                              for s in (-1, 1)))
        k.card(lib.tint_grid(tuple(rows)), "#FFFFFF", 0.95, name="paint")
    x, y, z = p.hands[-1]
    with k.at((x - 0.045, y - 0.06, z + 0.055), (38, -6 + 1.2 * p.droop, 8)):
        shape = tuple((0.150 * math.cos(a) * (1 + 0.10 * math.cos(2 * a)),
                       0.112 * math.sin(a) - 0.030 * math.exp(-((a - 1.2) / 0.35) ** 2))
                      for a in (TAU * q / 40 for q in range(40)))
        k.matte(lib.prism(shape, -0.012, 0.012, 0.006), "ivory", name="palette")
        edge = shape + (shape[0],)
        k.gold(lib.stroke(edge, 0.014), (0, 0, 0.013), name="palette_edge")
        for (u, v, r), colour in zip(((-0.085, 0.012, 0.034), (-0.030, -0.052, 0.032),
                                      (0.050, -0.050, 0.030), (0.098, 0.010, 0.026)),
                                     ("cyan", "violet", "gold", "cyan_deep")):
            k.glow(lib.ball(14, 8), colour, (u, v, 0.012), scale=(r, r, 0.016), bright=p.dim,
                   name="palette_blob")


def prop_lead(k, p):
    left, right = Vector(p.hands[-1]), Vector(p.hands[1])
    c = (left + right) / 2 + Vector((0, -0.07, 0.035))
    if p.state == "done":           # the hands go up, the orb stays below the face
        c = Vector((0, -0.38, 0.755 + 0.3 * p.lift))
    pulse = 0.5 + 0.5 * wave(p.i, p.n)
    k.halo(c, circle(0.095), 10, "cyan", (0.34 + 0.08 * pulse) * p.dim, behind=0.12,
           name="orb_halo")
    k.crystal(lib.gem(((0, -0.105, 0), (0.075, -0.07, 0), (0.105, 0, 1), (0.075, 0.07, 0),
                       (0, 0.105, 0)), 8), "cyan", c, (0, 0, 10), bright=p.dim, name="orb")
    turn = 0.0
    if p.state != "error":
        turn = 90 * p.t if p.state != "work" else 180 * p.t
    with k.at(c, (24 + p.droop, -16 + p.droop, 0)):
        with k.at(rot=(0, 0, turn)):
            k.gold(lib.torus(0.165, 0.014, 48, 8), name="orb_ring")
            for q in range(4):
                a = TAU * q / 4
                k.gold(lib.box(0.050, 0.034, 0.044, 0.010),
                       (0.165 * math.cos(a), 0.165 * math.sin(a), 0), (0, 0, 90 * q),
                       colour="gold_light", name="orb_ring_bead")
    if p.state == "work":           # orders out, answers back
        for q, (a, far) in enumerate(((166, 0.42), (50, 0.56), (12, 0.62))):
            r = 0.10 + (far - 0.10) * math.sin(math.pi * ((p.t + q / 3) % 1))
            a = math.radians(a)
            at = c + Vector((r * math.cos(a), -0.12, r * math.sin(a)))
            kind = "violet" if q == 1 else "cyan"
            k.crystal(lib.gem(((0, -0.060, 0), (0.042, 0, 0), (0, 0.060, 0)), 6), kind, at,
                      name="order")
            k.halo(at, circle(0.030), 7, kind, 0.45, name="order_halo")


def cape(k, p):
    profile = ((0.165, 0.905), (0.235, 0.86), (0.290, 0.74), (0.335, 0.58), (0.375, 0.42),
               (0.390, 0.34))
    k.matte(lib.lathe(profile, 30, 60, (55, 252)), "ivory", name="cape")
    k.matte(lib.lathe(tuple((r - 0.012, z) for r, z in profile), 30, 60, (55, 252)),
            ("violet_cloth", "navy", 0.4), name="cape_lining")
    a = math.radians(252)
    hem = tuple((r * math.cos(a), r * math.sin(a), z, 0.016, 0.012) for r, z in profile)
    k.gold(lib.sweep(hem, 16, 8, up=(-0.5, -0.8, 0)), name="cape_edge")


HATS = {"designer": hat_designer, "tester": hat_tester, "implementer": hat_implementer,
        "reviewer": hat_reviewer, "artist": hat_artist, "lead": hat_lead}
PROPS = {"designer": prop_designer, "tester": prop_tester, "implementer": prop_implementer,
         "reviewer": prop_reviewer, "artist": prop_artist, "lead": prop_lead}


# --- glyphs, in pixels on the camera plane ---------------------------------------

def _px(points):
    return tuple((x * PX, y * PX) for x, y in points)


def glyph(k, p):
    if p.state not in ("talk", "done", "error"):
        return
    centre = lib.RIGHT * (46 * PX) + lib.UP * (136 * PX) + lib.BACK * 3
    with k.at(centre, lib.CAM_DEG):
        if p.state == "talk":
            for grow, colour, z in ((0, "void", 0), (1.5, "cyan", 0.01), (3, "navy", 0.02)):
                k.glow(lib.flat(_px(rounded(22 - 2 * grow, 15.5 - 2 * grow, 4.8 - grow))),
                       colour, (0, 2 * PX, z), name="bubble_shell")
                k.glow(lib.flat(_px(((-7 + grow, -4), (-7 + grow * 0.75, -10 + grow * 1.9),
                                     (0.5 - grow, -4)))), colour, (0, 0, z), name="bubble_tail")
            lit = int(p.t * 3 + 0.001)
            for q in range(3):
                on = q == lit
                k.glow(lib.flat(_px(circle(2.4 if on else 1.6, 14))),
                       "cyan_core" if on else "slate_light", ((q - 1) * 5.4 * PX, 2 * PX, 0.03),
                       name="bubble_dot")
        elif p.state == "done" and p.i >= 2:
            size = {2: 0.40, 3: 0.75, 4: 1.12}.get(p.i, 1.0)
            with k.at(scale=size):
                k.glow(lib.stroke(_px(((-8.9, 1.7), (-2.6, -5.2), (9.0, 9.4))), 7.6 * PX),
                       "void", name="check_outline")
                k.glow(lib.stroke(_px(((-7.7, 0.4), (-2.6, -5.2), (8.0, 8.1))), 4.4 * PX),
                       "success", (0, 0, 0.01), name="check")
        elif p.state == "error":
            b = 1.0 if p.i < 3 else 0.6
            for size, colour, z, bright in ((10, "void", 0, 1), (8.2, "error", 0.01, b)):
                k.glow(lib.flat(_px(((0, -size), (size, 0), (0, size), (-size, 0)))), colour,
                       (0, 0, z), bright=bright, name="alert")
            k.glow(lib.flat(_px(((-1.0, -0.6), (1.0, -0.6), (1.6, 5.2), (-1.6, 5.2)))), "ivory",
                   (0, 0, 0.02), name="alert_bar")
            k.glow(lib.flat(_px(circle(1.5, 12))), "ivory", (0, -3.4 * PX, 0.02),
                   name="alert_dot")


# --- everything together ----------------------------------------------------------

def build(k, i, n):
    _, role, state = k.sprite.split("_")
    p = make_pose(role, state, i, n)
    k.ground(circle(0.15), 6, 0.40, circle(0.03), 0.22)
    with k.at((p.shift, 0, 0), (0, 0, FACING + p.yaw)):
        with k.at((0, 0, p.body_z), (p.lean, 0, 0), pivot=None):
            body(k, p)
            if role == "lead":
                cape(k, p)
            if role == "reviewer":
                mantle = ((0.160, 0.930), (0.215, 0.885), (0.268, 0.800), (0.285, 0.735),
                          (0.270, 0.735))
                k.matte(lib.lathe(mantle, 40, 50), "ivory_shade", name="mantle")
                k.gold(lib.torus(0.281, 0.013, 44, 6), (0, 0, 0.737), name="mantle_hem")
            with k.at((HEAD[0], HEAD[1], HEAD[2] + p.head_z - p.body_z),
                      (HEAD_BACK - p.lean * 0.6 + p.nod, p.roll, 0)):
                head(k, p)
                HATS[role](k, p)
        with k.at((0, 0, p.hand_z)):
            for s in (-1, 1):
                hand(k, p, s)
            PROPS[role](k, p)
    glyph(k, p)
